/*
 * Copyright (c) 2026
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <sys/types.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"
#include "server-reload.h"

#define RLD_MAGIC		"TMUXRLD"
#define RLD_MAGIC_LEN		8
#define RLD_VERSION		1
#define RLD_MAX_SNAPSHOT	(512UL * 1024 * 1024)
#define RLD_DRAIN_MS		500
#define RLD_GRACE_MS		2000

/* Top-level TLV tags. */
enum {
	RLD_TAG_SERVER = 1,
	RLD_TAG_GLOBAL_ENVIRON,
	RLD_TAG_GLOBAL_OPTIONS,
	RLD_TAG_GLOBAL_S_OPTIONS,
	RLD_TAG_GLOBAL_W_OPTIONS,
	RLD_TAG_PASTE_BUFFER,
	RLD_TAG_WINDOW,
	RLD_TAG_SESSION
};

/* Server metadata sub-tags. */
enum {
	RLD_SRV_SOCKET_PATH = 1,
	RLD_SRV_SOCKET_FD,
	RLD_SRV_SOCKET_DEV,
	RLD_SRV_SOCKET_INO,
	RLD_SRV_CREATED_SOCKET,
	RLD_SRV_CLIENT_FLAGS,
	RLD_SRV_NEXT_SESSION_ID,
	RLD_SRV_NEXT_WINDOW_ID,
	RLD_SRV_NEXT_PANE_ID,
	RLD_SRV_START_TIME,
	RLD_SRV_CFG_QUIET,
	RLD_SRV_CFG_FILE,
	RLD_SRV_BIN_PATH
};

/* Environment sub-tags. */
enum {
	RLD_ENV_ENTRY = 1
};

/* Option sub-tags. */
enum {
	RLD_OPT_SCALAR = 1,
	RLD_OPT_ARRAY
};

/* Paste buffer sub-tags. */
enum {
	RLD_PB_NAME = 1,
	RLD_PB_DATA
};

/* Window sub-tags. */
enum {
	RLD_WIN_ID = 1,
	RLD_WIN_NAME,
	RLD_WIN_GEOM,
	RLD_WIN_FLAGS,
	RLD_WIN_LASTLAYOUT,
	RLD_WIN_CREATION_TIME,
	RLD_WIN_ACTIVITY_TIME,
	RLD_WIN_ACTIVE_PANE,
	RLD_WIN_ZOOMED_PANE,
	RLD_WIN_LAYOUT,
	RLD_WIN_OLD_LAYOUT,
	RLD_WIN_OPTIONS,
	RLD_WIN_PANE
};

/* Pane sub-tags. */
enum {
	RLD_PANE_ID = 1,
	RLD_PANE_FD,
	RLD_PANE_PID,
	RLD_PANE_TTY,
	RLD_PANE_CWD,
	RLD_PANE_SHELL,
	RLD_PANE_ARGV,
	RLD_PANE_GEOM,
	RLD_PANE_FLAGS,
	RLD_PANE_STATUS,
	RLD_PANE_ACTIVE_POINT,
	RLD_PANE_CMD_LINE,
	RLD_PANE_CMD_STATUS,
	RLD_PANE_OPTIONS,
	RLD_PANE_SCREEN,
	RLD_PANE_PROGRAM_STATUS
};

/* Screen sub-tags. */
enum {
	RLD_SCR_TITLE = 1,
	RLD_SCR_PATH,
	RLD_SCR_CURSOR,
	RLD_SCR_MODES,
	RLD_SCR_KITTY_KEYS,
	RLD_SCR_SAVED_KITTY_KEYS,
	RLD_SCR_SAVED_STATE,
	RLD_SCR_TABS,
	RLD_SCR_PROGRESS_BAR,
	RLD_SCR_POINTER_SHAPES,
	RLD_SCR_GRID,
	RLD_SCR_SAVED_GRID
};

/* Grid sub-tags. */
enum {
	RLD_GRID_META = 1,
	RLD_GRID_LINES
};

/* Session sub-tags. */
enum {
	RLD_SESS_ID = 1,
	RLD_SESS_NAME,
	RLD_SESS_CWD,
	RLD_SESS_FLAGS,
	RLD_SESS_CREATION_TIME,
	RLD_SESS_ACTIVITY_TIME,
	RLD_SESS_LAST_ATTACHED_TIME,
	RLD_SESS_CURW_IDX,
	RLD_SESS_LASTW,
	RLD_SESS_WINLINK,
	RLD_SESS_ENVIRON,
	RLD_SESS_OPTIONS
};

/* Compact grid cell wire tags. */
#define RLD_CELL_ASCII	0
#define RLD_CELL_FULL	1

struct rld_buf {
	u_char	*data;
	size_t	 len;
	size_t	 cap;
};

struct rld_rd {
	const u_char	*data;
	size_t		 len;
	size_t		 off;
};

struct rld_pane_saved {
	struct window_pane	*wp;
	int			 fd;
	int			 has_screen;
	struct rld_rd		 screen_rd;
	int			 sigwinch;
};

static char			*rld_self_bin;
static int			 rld_pending;
static int			 rld_in_grace;
static char			*rld_target_bin;
static struct server_reload_meta rld_target_meta;
static struct event		 rld_timer;
static struct event		 rld_grace_timer;

static void	rld_do_exec(void);

static void
rld_buf_init(struct rld_buf *b)
{
	b->data = NULL;
	b->len = 0;
	b->cap = 0;
}

static void
rld_buf_free(struct rld_buf *b)
{
	free(b->data);
	b->data = NULL;
	b->len = 0;
	b->cap = 0;
}

static void
rld_buf_reserve(struct rld_buf *b, size_t need)
{
	size_t	ncap;

	if (need <= b->cap - b->len)
		return;
	ncap = b->cap == 0 ? 4096 : b->cap;
	while (ncap - b->len < need)
		ncap *= 2;
	b->data = xrealloc(b->data, ncap);
	b->cap = ncap;
}

static void
rld_put_bytes(struct rld_buf *b, const void *src, size_t len)
{
	if (len == 0)
		return;
	rld_buf_reserve(b, len);
	memcpy(b->data + b->len, src, len);
	b->len += len;
}

static void
rld_put_u8(struct rld_buf *b, uint8_t v)
{
	rld_put_bytes(b, &v, sizeof v);
}

static void
rld_put_u16(struct rld_buf *b, uint16_t v)
{
	rld_put_bytes(b, &v, sizeof v);
}

static void
rld_put_u32(struct rld_buf *b, uint32_t v)
{
	rld_put_bytes(b, &v, sizeof v);
}

static void
rld_put_i32(struct rld_buf *b, int32_t v)
{
	rld_put_bytes(b, &v, sizeof v);
}

static void
rld_put_u64(struct rld_buf *b, uint64_t v)
{
	rld_put_bytes(b, &v, sizeof v);
}

static void
rld_put_i64(struct rld_buf *b, int64_t v)
{
	rld_put_bytes(b, &v, sizeof v);
}

static void
rld_put_str(struct rld_buf *b, const char *s)
{
	uint32_t	slen;

	if (s == NULL)
		s = "";
	slen = (uint32_t)strlen(s);
	rld_put_u32(b, slen);
	rld_put_bytes(b, s, slen);
}

static void
rld_put_tlv(struct rld_buf *b, uint16_t tag, const void *data, size_t len)
{
	rld_put_u16(b, tag);
	rld_put_u16(b, 0);
	rld_put_u32(b, (uint32_t)len);
	rld_put_bytes(b, data, len);
}

static void
rld_put_tlv_buf(struct rld_buf *b, uint16_t tag, const struct rld_buf *sub)
{
	rld_put_tlv(b, tag, sub->data, sub->len);
}

static void
rld_put_tlv_u32(struct rld_buf *b, uint16_t tag, uint32_t v)
{
	rld_put_tlv(b, tag, &v, sizeof v);
}

static void
rld_put_tlv_i32(struct rld_buf *b, uint16_t tag, int32_t v)
{
	rld_put_tlv(b, tag, &v, sizeof v);
}

static void
rld_put_tlv_u64(struct rld_buf *b, uint16_t tag, uint64_t v)
{
	rld_put_tlv(b, tag, &v, sizeof v);
}

static void
rld_put_tlv_str(struct rld_buf *b, uint16_t tag, const char *s)
{
	if (s == NULL)
		s = "";
	rld_put_tlv(b, tag, s, strlen(s));
}

static void
rld_put_tlv_tv(struct rld_buf *b, uint16_t tag, const struct timeval *tv)
{
	struct rld_buf	sub;

	rld_buf_init(&sub);
	rld_put_i64(&sub, (int64_t)tv->tv_sec);
	rld_put_i64(&sub, (int64_t)tv->tv_usec);
	rld_put_tlv_buf(b, tag, &sub);
	rld_buf_free(&sub);
}

static int
rld_get_bytes(struct rld_rd *r, void *dst, size_t len)
{
	if (len > r->len - r->off)
		return (-1);
	if (len != 0)
		memcpy(dst, r->data + r->off, len);
	r->off += len;
	return (0);
}

static int
rld_get_u8(struct rld_rd *r, uint8_t *v)
{
	return (rld_get_bytes(r, v, sizeof *v));
}

static int
rld_get_u16(struct rld_rd *r, uint16_t *v)
{
	return (rld_get_bytes(r, v, sizeof *v));
}

static int
rld_get_u32(struct rld_rd *r, uint32_t *v)
{
	return (rld_get_bytes(r, v, sizeof *v));
}

static int
rld_get_i32(struct rld_rd *r, int32_t *v)
{
	return (rld_get_bytes(r, v, sizeof *v));
}

static int
rld_get_u64(struct rld_rd *r, uint64_t *v)
{
	return (rld_get_bytes(r, v, sizeof *v));
}

static int
rld_get_i64(struct rld_rd *r, int64_t *v)
{
	return (rld_get_bytes(r, v, sizeof *v));
}

static int
rld_get_str(struct rld_rd *r, char **out)
{
	uint32_t	 slen;
	char		*s;

	if (rld_get_u32(r, &slen) != 0)
		return (-1);
	if (slen > r->len - r->off)
		return (-1);
	s = xmalloc((size_t)slen + 1);
	if (slen != 0)
		memcpy(s, r->data + r->off, slen);
	s[slen] = '\0';
	r->off += slen;
	*out = s;
	return (0);
}

static int
rld_next_tlv(struct rld_rd *r, uint16_t *tag, struct rld_rd *sub)
{
	uint16_t	flags;
	uint32_t	len;

	if (r->off == r->len)
		return (0);
	if (rld_get_u16(r, tag) != 0 ||
	    rld_get_u16(r, &flags) != 0 ||
	    rld_get_u32(r, &len) != 0)
		return (-1);
	if (len > r->len - r->off)
		return (-1);
	sub->data = r->data + r->off;
	sub->len = len;
	sub->off = 0;
	r->off += len;
	return (1);
}

static char *
rld_rd_strdup(const struct rld_rd *sub)
{
	char	*s;

	s = xmalloc(sub->len + 1);
	if (sub->len != 0)
		memcpy(s, sub->data, sub->len);
	s[sub->len] = '\0';
	return (s);
}

static int
rld_get_tv(struct rld_rd *sub, struct timeval *tv)
{
	int64_t	sec, usec;

	if (rld_get_i64(sub, &sec) != 0 || rld_get_i64(sub, &usec) != 0)
		return (-1);
	tv->tv_sec = (time_t)sec;
	tv->tv_usec = (suseconds_t)usec;
	return (0);
}

void
server_reload_set_binary(const char *argv0)
{
	char		 buf[PATH_MAX], *path, *copy, *dir, *cand;
	const char	*envpath, *suffix = " (deleted)";
	ssize_t		 n;
	size_t		 slen, suflen;

	free(rld_self_bin);
	rld_self_bin = NULL;

#ifdef __linux__
	n = readlink("/proc/self/exe", buf, sizeof buf - 1);
	if (n > 0) {
		buf[n] = '\0';
		slen = (size_t)n;
		suflen = strlen(suffix);
		if (slen > suflen &&
		    strcmp(buf + slen - suflen, suffix) == 0)
			buf[slen - suflen] = '\0';
		rld_self_bin = xstrdup(buf);
		return;
	}
#endif

	if (argv0 == NULL || *argv0 == '\0')
		return;
	if (strchr(argv0, '/') != NULL) {
		if (realpath(argv0, buf) != NULL)
			rld_self_bin = xstrdup(buf);
		else
			rld_self_bin = xstrdup(argv0);
		return;
	}

	envpath = getenv("PATH");
	if (envpath == NULL)
		return;
	copy = path = xstrdup(envpath);
	while ((dir = strsep(&path, ":")) != NULL) {
		if (*dir == '\0')
			dir = ".";
		xasprintf(&cand, "%s/%s", dir, argv0);
		if (access(cand, X_OK) == 0) {
			rld_self_bin = cand;
			free(copy);
			return;
		}
		free(cand);
	}
	free(copy);
}

const char *
server_reload_get_binary(void)
{
	return (rld_self_bin);
}

int
server_reload_pending(void)
{
	return (rld_pending);
}

int
server_reload_inhibit_unattached(void)
{
	return (rld_pending || rld_in_grace);
}

static void
rld_grace_cb(__unused int fd, __unused short events, __unused void *data)
{
	rld_in_grace = 0;
	server_check_unattached();
}

void
server_reload_start_grace(void)
{
	struct timeval	tv = { .tv_sec = RLD_GRACE_MS / 1000,
		.tv_usec = (RLD_GRACE_MS % 1000) * 1000 };

	rld_in_grace = 1;
	evtimer_set(&rld_grace_timer, rld_grace_cb, NULL);
	evtimer_add(&rld_grace_timer, &tv);
}

static void
rld_write_environ(struct rld_buf *dst, uint16_t tag, struct environ *env)
{
	struct rld_buf		 sub;
	struct environ_entry	*envent;

	if (env == NULL)
		return;
	rld_buf_init(&sub);
	for (envent = environ_first(env); envent != NULL;
	    envent = environ_next(envent)) {
		struct rld_buf	ent;

		rld_buf_init(&ent);
		rld_put_i32(&ent, envent->flags);
		rld_put_str(&ent, envent->name);
		if (envent->value != NULL) {
			rld_put_u8(&ent, 1);
			rld_put_str(&ent, envent->value);
		} else
			rld_put_u8(&ent, 0);
		rld_put_tlv_buf(&sub, RLD_ENV_ENTRY, &ent);
		rld_buf_free(&ent);
	}
	rld_put_tlv_buf(dst, tag, &sub);
	rld_buf_free(&sub);
}

static int
rld_read_environ(struct rld_rd *rd, struct environ *env)
{
	struct rld_rd	 sub;
	uint16_t	 tag;
	int		 rc;
	int32_t		 flags;
	uint8_t		 has_val;
	char		*name, *val;

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		if (tag != RLD_ENV_ENTRY)
			continue;
		name = val = NULL;
		if (rld_get_i32(&sub, &flags) != 0 ||
		    rld_get_str(&sub, &name) != 0 ||
		    rld_get_u8(&sub, &has_val) != 0) {
			free(name);
			return (-1);
		}
		if (has_val) {
			if (rld_get_str(&sub, &val) != 0) {
				free(name);
				return (-1);
			}
			if (env != NULL)
				environ_set(env, name, flags, "%s", val);
			free(val);
		} else if (env != NULL)
			environ_clear(env, name);
		free(name);
	}
	return (rc < 0 ? -1 : 0);
}

static void
rld_write_options(struct rld_buf *dst, uint16_t tag, struct options *oo)
{
	struct rld_buf			 sub, item;
	struct options_entry		*o;
	struct options_array_item	*a;
	const char			*name, *key;
	char				*val;
	uint32_t			 count;

	if (oo == NULL)
		return;
	rld_buf_init(&sub);
	for (o = options_first(oo); o != NULL; o = options_next(o)) {
		name = options_name(o);
		rld_buf_init(&item);
		if (options_is_array(o)) {
			count = 0;
			for (a = options_array_first(o); a != NULL;
			    a = options_array_next(a))
				count++;
			rld_put_str(&item, name);
			rld_put_u32(&item, count);
			for (a = options_array_first(o); a != NULL;
			    a = options_array_next(a)) {
				key = options_array_item_key(a);
				val = options_to_string(o, key, 0);
				rld_put_str(&item, key);
				rld_put_str(&item, val);
				free(val);
			}
			rld_put_tlv_buf(&sub, RLD_OPT_ARRAY, &item);
		} else {
			val = options_to_string(o, NULL, 0);
			rld_put_str(&item, name);
			rld_put_str(&item, val);
			free(val);
			rld_put_tlv_buf(&sub, RLD_OPT_SCALAR, &item);
		}
		rld_buf_free(&item);
	}
	rld_put_tlv_buf(dst, tag, &sub);
	rld_buf_free(&sub);
}

static int
rld_read_options(struct rld_rd *rd, struct options *oo)
{
	struct rld_rd				 sub;
	uint16_t				 tag;
	int					 rc;
	char					*name, *key, *val, *cause;
	uint32_t				 count, i;
	const struct options_table_entry	*oe;
	struct options_entry			*o;

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		if (tag == RLD_OPT_SCALAR) {
			name = val = NULL;
			if (rld_get_str(&sub, &name) != 0 ||
			    rld_get_str(&sub, &val) != 0) {
				free(name);
				free(val);
				return (-1);
			}
			if (oo != NULL) {
				if (*name == '@') {
					options_set_string(oo, name, 0, "%s",
					    val);
				} else if ((oe = options_search(name)) !=
				    NULL) {
					cause = NULL;
					if (options_from_string(oo, oe, name,
					    val, 0, &cause) != 0) {
						log_debug("reload option %s: %s",
						    name, cause != NULL ?
						    cause : "failed");
						free(cause);
					}
				}
			}
			free(name);
			free(val);
		} else if (tag == RLD_OPT_ARRAY) {
			name = NULL;
			if (rld_get_str(&sub, &name) != 0 ||
			    rld_get_u32(&sub, &count) != 0) {
				free(name);
				return (-1);
			}
			o = NULL;
			if (oo != NULL) {
				oe = options_search(name);
				if (oe != NULL &&
				    (oe->flags & OPTIONS_TABLE_IS_ARRAY))
					o = options_empty(oo, oe);
			}
			for (i = 0; i < count; i++) {
				key = val = NULL;
				if (rld_get_str(&sub, &key) != 0 ||
				    rld_get_str(&sub, &val) != 0) {
					free(key);
					free(val);
					free(name);
					return (-1);
				}
				if (o != NULL) {
					cause = NULL;
					if (options_array_set(o, key, val, 0,
					    &cause) != 0) {
						log_debug("reload array %s[%s]: %s",
						    name, key, cause != NULL ?
						    cause : "failed");
						free(cause);
					}
				}
				free(key);
				free(val);
			}
			free(name);
		}
	}
	return (rc < 0 ? -1 : 0);
}

static void
rld_write_cell(struct rld_buf *b, const struct grid_cell *gc)
{
	if (gc->attr == 0 && gc->flags == 0 && gc->fg == 8 && gc->bg == 8 &&
	    gc->us == 8 && gc->data.size == 1 && gc->data.width == 1 &&
	    gc->data.data[0] < 0x80) {
		rld_put_u8(b, RLD_CELL_ASCII);
		rld_put_u8(b, gc->data.data[0]);
		return;
	}
	rld_put_u8(b, RLD_CELL_FULL);
	rld_put_u16(b, gc->attr);
	rld_put_u8(b, gc->flags & ~GRID_FLAG_EXTENDED);
	rld_put_i32(b, gc->fg);
	rld_put_i32(b, gc->bg);
	rld_put_i32(b, gc->us);
	rld_put_u8(b, gc->data.size);
	rld_put_u8(b, gc->data.width);
	if (gc->data.size > 0)
		rld_put_bytes(b, gc->data.data, gc->data.size);
}

static int
rld_read_cell(struct rld_rd *r, struct grid_cell *gc)
{
	uint8_t		kind, ch, flags, dsize, dwidth;
	uint16_t	attr;
	int32_t		fg, bg, us;

	memset(gc, 0, sizeof *gc);
	if (rld_get_u8(r, &kind) != 0)
		return (-1);
	if (kind == RLD_CELL_ASCII) {
		if (rld_get_u8(r, &ch) != 0)
			return (-1);
		gc->fg = 8;
		gc->bg = 8;
		gc->us = 8;
		utf8_set(&gc->data, ch);
		return (0);
	}
	if (kind != RLD_CELL_FULL)
		return (-1);
	if (rld_get_u16(r, &attr) != 0 ||
	    rld_get_u8(r, &flags) != 0 ||
	    rld_get_i32(r, &fg) != 0 ||
	    rld_get_i32(r, &bg) != 0 ||
	    rld_get_i32(r, &us) != 0 ||
	    rld_get_u8(r, &dsize) != 0 ||
	    rld_get_u8(r, &dwidth) != 0)
		return (-1);
	if (dsize > UTF8_SIZE)
		return (-1);
	if (dsize > 0 && rld_get_bytes(r, gc->data.data, dsize) != 0)
		return (-1);
	gc->attr = attr;
	gc->flags = flags;
	gc->fg = fg;
	gc->bg = bg;
	gc->us = us;
	gc->data.size = dsize;
	gc->data.have = dsize;
	gc->data.width = dwidth;
	gc->link = 0;
	gc->range = 0;
	return (0);
}

static void
rld_write_grid(struct rld_buf *dst, uint16_t tag, struct grid *gd)
{
	struct rld_buf		 sub, meta, lines;
	const struct grid_line	*gl;
	struct grid_cell	 gc;
	u_int			 total, py, px;
	uint16_t		 lflags;

	if (gd == NULL)
		return;
	rld_buf_init(&sub);
	rld_buf_init(&meta);
	rld_put_i32(&meta, gd->flags);
	rld_put_u32(&meta, gd->sx);
	rld_put_u32(&meta, gd->sy);
	rld_put_u32(&meta, gd->hsize);
	rld_put_u32(&meta, gd->hlimit);
	rld_put_u32(&meta, gd->hscrolled);
	rld_put_tlv_buf(&sub, RLD_GRID_META, &meta);
	rld_buf_free(&meta);

	rld_buf_init(&lines);
	total = gd->hsize + gd->sy;
	for (py = 0; py < total; py++) {
		gl = &gd->linedata[py];
		lflags = gl->flags & ~(GRID_LINE_EXTENDED|GRID_LINE_HYPERLINK|
		    GRID_LINE_PLACEHOLDER|GRID_LINE_NEEDS_COMPACT);
		rld_put_u16(&lines, lflags);
		rld_put_u32(&lines, gl->time);
		rld_put_u16(&lines, gl->osc133_data.prompt_col);
		rld_put_u16(&lines, gl->osc133_data.cmd_col);
		rld_put_u16(&lines, gl->osc133_data.out_start_col);
		rld_put_u16(&lines, gl->osc133_data.out_end_col);
		rld_put_u8(&lines, gl->osc133_data.exit_status);
		rld_put_u8(&lines, gl->osc133_data.status_known);
		rld_put_u16(&lines, gl->cellused);
		for (px = 0; px < gl->cellused; px++) {
			grid_get_cell(gd, px, py, &gc);
			rld_write_cell(&lines, &gc);
		}
	}
	rld_put_tlv_buf(&sub, RLD_GRID_LINES, &lines);
	rld_buf_free(&lines);

	rld_put_tlv_buf(dst, tag, &sub);
	rld_buf_free(&sub);
}

static int
rld_read_grid(struct rld_rd *rd, struct grid **out)
{
	struct rld_rd		 sub, lines_rd;
	uint16_t		 tag, lflags, cellused, pcol, ccol, oscol,
				 oecol;
	uint8_t			 estatus, sknown;
	int			 rc, have_meta = 0, have_lines = 0;
	int32_t			 flags = 0;
	uint32_t		 sx = 0, sy = 0, hsize = 0, hlimit = 0;
	uint32_t		 hscrolled = 0, ltime, total, py, px;
	struct grid		*gd = NULL;
	struct grid_line	*gl;
	struct grid_cell	 gc;

	memset(&lines_rd, 0, sizeof lines_rd);
	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		if (tag == RLD_GRID_META) {
			if (rld_get_i32(&sub, &flags) != 0 ||
			    rld_get_u32(&sub, &sx) != 0 ||
			    rld_get_u32(&sub, &sy) != 0 ||
			    rld_get_u32(&sub, &hsize) != 0 ||
			    rld_get_u32(&sub, &hlimit) != 0 ||
			    rld_get_u32(&sub, &hscrolled) != 0)
				return (-1);
			have_meta = 1;
		} else if (tag == RLD_GRID_LINES) {
			lines_rd = sub;
			have_lines = 1;
		}
	}
	if (rc < 0 || !have_meta || !have_lines || sx == 0 || sy == 0)
		return (-1);
	if (hsize > UINT_MAX - sy)
		return (-1);
	total = hsize + sy;

	if (out != NULL) {
		gd = grid_create(sx, sy, hlimit);
		gd->flags = flags;
		gd->hsize = hsize;
		gd->hscrolled = hscrolled;
		free(gd->linedata);
		gd->linedata = xcalloc(total, sizeof *gd->linedata);
	}

	for (py = 0; py < total; py++) {
		if (rld_get_u16(&lines_rd, &lflags) != 0 ||
		    rld_get_u32(&lines_rd, &ltime) != 0 ||
		    rld_get_u16(&lines_rd, &pcol) != 0 ||
		    rld_get_u16(&lines_rd, &ccol) != 0 ||
		    rld_get_u16(&lines_rd, &oscol) != 0 ||
		    rld_get_u16(&lines_rd, &oecol) != 0 ||
		    rld_get_u8(&lines_rd, &estatus) != 0 ||
		    rld_get_u8(&lines_rd, &sknown) != 0 ||
		    rld_get_u16(&lines_rd, &cellused) != 0) {
			if (gd != NULL)
				grid_destroy(gd);
			return (-1);
		}
		if (gd != NULL) {
			gl = &gd->linedata[py];
			gl->flags = lflags;
			gl->time = ltime;
			gl->osc133_data.prompt_col = pcol;
			gl->osc133_data.cmd_col = ccol;
			gl->osc133_data.out_start_col = oscol;
			gl->osc133_data.out_end_col = oecol;
			gl->osc133_data.exit_status = estatus;
			gl->osc133_data.status_known = sknown;
		}
		for (px = 0; px < cellused; px++) {
			if (rld_read_cell(&lines_rd, &gc) != 0) {
				if (gd != NULL)
					grid_destroy(gd);
				return (-1);
			}
			if (gd != NULL)
				grid_set_cell(gd, px, py, &gc);
		}
	}
	if (lines_rd.off != lines_rd.len) {
		if (gd != NULL)
			grid_destroy(gd);
		return (-1);
	}
	if (out != NULL)
		*out = gd;
	return (0);
}

static void
rld_write_kitty_keys(struct rld_buf *dst, uint16_t tag,
    const struct kitty_key_state *ks)
{
	struct rld_buf	sub;
	u_int		i;

	rld_buf_init(&sub);
	rld_put_u32(&sub, ks->idx);
	rld_put_u32(&sub, KITTY_KEY_STACK);
	for (i = 0; i < KITTY_KEY_STACK; i++)
		rld_put_u32(&sub, ks->flags[i]);
	rld_put_tlv_buf(dst, tag, &sub);
	rld_buf_free(&sub);
}

static int
rld_read_kitty_keys(struct rld_rd *sub, struct kitty_key_state *ks)
{
	uint32_t	idx, n, i, v;

	if (rld_get_u32(sub, &idx) != 0 || rld_get_u32(sub, &n) != 0)
		return (-1);
	if (ks != NULL) {
		memset(ks, 0, sizeof *ks);
		ks->idx = idx < KITTY_KEY_STACK ? idx : 0;
	}
	for (i = 0; i < n; i++) {
		if (rld_get_u32(sub, &v) != 0)
			return (-1);
		if (ks != NULL && i < KITTY_KEY_STACK)
			ks->flags[i] = v;
	}
	return (0);
}

static void
rld_write_screen(struct rld_buf *dst, uint16_t tag, struct screen *s)
{
	struct rld_buf	sub, part;
	u_int		sx, i;

	rld_buf_init(&sub);
	if (s->title != NULL)
		rld_put_tlv_str(&sub, RLD_SCR_TITLE, s->title);
	if (s->path != NULL)
		rld_put_tlv_str(&sub, RLD_SCR_PATH, s->path);

	rld_buf_init(&part);
	rld_put_u32(&part, s->cx);
	rld_put_u32(&part, s->cy);
	rld_put_u32(&part, s->rupper);
	rld_put_u32(&part, s->rlower);
	rld_put_i32(&part, (int32_t)s->cstyle);
	rld_put_i32(&part, (int32_t)s->default_cstyle);
	rld_put_i32(&part, s->ccolour);
	rld_put_i32(&part, s->default_ccolour);
	rld_put_tlv_buf(&sub, RLD_SCR_CURSOR, &part);
	rld_buf_free(&part);

	rld_buf_init(&part);
	rld_put_i32(&part, s->mode);
	rld_put_i32(&part, s->default_mode);
	rld_put_tlv_buf(&sub, RLD_SCR_MODES, &part);
	rld_buf_free(&part);

	rld_write_kitty_keys(&sub, RLD_SCR_KITTY_KEYS, &s->kitty_keys);
	rld_write_kitty_keys(&sub, RLD_SCR_SAVED_KITTY_KEYS,
	    &s->saved_kitty_keys);

	rld_buf_init(&part);
	rld_put_u32(&part, s->saved_cx);
	rld_put_u32(&part, s->saved_cy);
	rld_put_i32(&part, s->saved_flags);
	rld_write_cell(&part, &s->saved_cell);
	rld_put_tlv_buf(&sub, RLD_SCR_SAVED_STATE, &part);
	rld_buf_free(&part);

	if (s->tabs != NULL && s->grid != NULL) {
		sx = s->grid->sx;
		rld_buf_init(&part);
		rld_put_u32(&part, sx);
		rld_put_bytes(&part, s->tabs, bitstr_size(sx));
		rld_put_tlv_buf(&sub, RLD_SCR_TABS, &part);
		rld_buf_free(&part);
	}

	rld_buf_init(&part);
	rld_put_i32(&part, (int32_t)s->progress_bar.state);
	rld_put_i32(&part, s->progress_bar.progress);
	rld_put_tlv_buf(&sub, RLD_SCR_PROGRESS_BAR, &part);
	rld_buf_free(&part);

	rld_buf_init(&part);
	rld_put_u32(&part, s->main_pointer_shapes.count);
	for (i = 0; i < POINTER_SHAPE_STACK; i++)
		rld_put_u8(&part, s->main_pointer_shapes.stack[i]);
	rld_put_u32(&part, s->alternate_pointer_shapes.count);
	for (i = 0; i < POINTER_SHAPE_STACK; i++)
		rld_put_u8(&part, s->alternate_pointer_shapes.stack[i]);
	rld_put_tlv_buf(&sub, RLD_SCR_POINTER_SHAPES, &part);
	rld_buf_free(&part);

	rld_write_grid(&sub, RLD_SCR_GRID, s->grid);
	if (s->saved_grid != NULL)
		rld_write_grid(&sub, RLD_SCR_SAVED_GRID, s->saved_grid);

	rld_put_tlv_buf(dst, tag, &sub);
	rld_buf_free(&sub);
}

static int
rld_read_screen(struct rld_rd *rd, struct screen *s)
{
	struct rld_rd		 sub;
	uint16_t		 tag;
	int			 rc, have_grid = 0;
	uint32_t		 cx, cy, rupper, rlower, tabsx, cnt, i;
	int32_t			 cstyle, dcstyle, ccolour, dccolour;
	int32_t			 mode, dmode, sflags, pbstate, pbprog;
	struct grid_cell	 scell;
	struct grid		*gd, *sgd;
	char			*str;
	uint8_t			 shape;

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_SCR_TITLE:
			str = rld_rd_strdup(&sub);
			if (s != NULL)
				screen_set_title(s, str, 0);
			free(str);
			break;
		case RLD_SCR_PATH:
			str = rld_rd_strdup(&sub);
			if (s != NULL)
				screen_set_path(s, str, 0);
			free(str);
			break;
		case RLD_SCR_CURSOR:
			if (rld_get_u32(&sub, &cx) != 0 ||
			    rld_get_u32(&sub, &cy) != 0 ||
			    rld_get_u32(&sub, &rupper) != 0 ||
			    rld_get_u32(&sub, &rlower) != 0 ||
			    rld_get_i32(&sub, &cstyle) != 0 ||
			    rld_get_i32(&sub, &dcstyle) != 0 ||
			    rld_get_i32(&sub, &ccolour) != 0 ||
			    rld_get_i32(&sub, &dccolour) != 0)
				return (-1);
			if (s != NULL) {
				s->cx = cx;
				s->cy = cy;
				s->rupper = rupper;
				s->rlower = rlower;
				s->cstyle = (enum screen_cursor_style)cstyle;
				s->default_cstyle =
				    (enum screen_cursor_style)dcstyle;
				s->ccolour = ccolour;
				s->default_ccolour = dccolour;
			}
			break;
		case RLD_SCR_MODES:
			if (rld_get_i32(&sub, &mode) != 0 ||
			    rld_get_i32(&sub, &dmode) != 0)
				return (-1);
			if (s != NULL) {
				s->mode = mode & ~MODE_SYNC;
				s->default_mode = dmode;
			}
			break;
		case RLD_SCR_KITTY_KEYS:
			if (rld_read_kitty_keys(&sub,
			    s != NULL ? &s->kitty_keys : NULL) != 0)
				return (-1);
			break;
		case RLD_SCR_SAVED_KITTY_KEYS:
			if (rld_read_kitty_keys(&sub,
			    s != NULL ? &s->saved_kitty_keys : NULL) != 0)
				return (-1);
			break;
		case RLD_SCR_SAVED_STATE:
			if (rld_get_u32(&sub, &cx) != 0 ||
			    rld_get_u32(&sub, &cy) != 0 ||
			    rld_get_i32(&sub, &sflags) != 0 ||
			    rld_read_cell(&sub, &scell) != 0)
				return (-1);
			if (s != NULL) {
				s->saved_cx = cx;
				s->saved_cy = cy;
				s->saved_flags = sflags;
				s->saved_cell = scell;
			}
			break;
		case RLD_SCR_TABS:
			if (rld_get_u32(&sub, &tabsx) != 0)
				return (-1);
			if (tabsx == 0 ||
			    bitstr_size(tabsx) != sub.len - sub.off)
				return (-1);
			if (s != NULL) {
				free(s->tabs);
				s->tabs = bit_alloc(tabsx);
				memcpy(s->tabs, sub.data + sub.off,
				    bitstr_size(tabsx));
			}
			break;
		case RLD_SCR_PROGRESS_BAR:
			if (rld_get_i32(&sub, &pbstate) != 0 ||
			    rld_get_i32(&sub, &pbprog) != 0)
				return (-1);
			if (s != NULL) {
				s->progress_bar.state =
				    (enum progress_bar_state)pbstate;
				s->progress_bar.progress = pbprog;
			}
			break;
		case RLD_SCR_POINTER_SHAPES:
			if (rld_get_u32(&sub, &cnt) != 0)
				return (-1);
			if (s != NULL) {
				s->main_pointer_shapes.count =
				    cnt <= POINTER_SHAPE_STACK ? cnt : 0;
			}
			for (i = 0; i < POINTER_SHAPE_STACK; i++) {
				if (rld_get_u8(&sub, &shape) != 0)
					return (-1);
				if (s != NULL)
					s->main_pointer_shapes.stack[i] = shape;
			}
			if (rld_get_u32(&sub, &cnt) != 0)
				return (-1);
			if (s != NULL) {
				s->alternate_pointer_shapes.count =
				    cnt <= POINTER_SHAPE_STACK ? cnt : 0;
			}
			for (i = 0; i < POINTER_SHAPE_STACK; i++) {
				if (rld_get_u8(&sub, &shape) != 0)
					return (-1);
				if (s != NULL) {
					s->alternate_pointer_shapes.stack[i] =
					    shape;
				}
			}
			break;
		case RLD_SCR_GRID:
			gd = NULL;
			if (rld_read_grid(&sub, s != NULL ? &gd : NULL) != 0)
				return (-1);
			if (s != NULL) {
				grid_destroy(s->grid);
				s->grid = gd;
			}
			have_grid = 1;
			break;
		case RLD_SCR_SAVED_GRID:
			sgd = NULL;
			if (rld_read_grid(&sub, s != NULL ? &sgd : NULL) != 0)
				return (-1);
			if (s != NULL) {
				if (s->saved_grid != NULL)
					grid_destroy(s->saved_grid);
				s->saved_grid = sgd;
			}
			break;
		}
	}
	if (rc < 0 || !have_grid)
		return (-1);
	if (s != NULL && s->grid != NULL) {
		if (s->cx > s->grid->sx)
			s->cx = s->grid->sx;
		if (s->cy >= s->grid->sy)
			s->cy = s->grid->sy - 1;
		if (s->rlower >= s->grid->sy)
			s->rlower = s->grid->sy - 1;
		if (s->rupper > s->rlower)
			s->rupper = 0;
	}
	return (0);
}

static void
rld_write_program_status(struct rld_buf *dst, struct window_pane *wp)
{
	struct rld_buf			 part;
	struct program_status_record	*psr;
	u_int				 count;
	uint8_t				 flags;

	count = program_status_count(wp);
	if (count == 0)
		return;

	rld_buf_init(&part);
	rld_put_u32(&part, count);
	for (psr = program_status_first(wp); psr != NULL;
	    psr = program_status_next(wp, psr)) {
		flags = 0;
		if (psr->kind != NULL)
			flags |= 0x1;
		if (psr->app != NULL)
			flags |= 0x2;
		if (psr->title != NULL)
			flags |= 0x4;
		if (psr->msg != NULL)
			flags |= 0x8;
		rld_put_str(&part, psr->id);
		rld_put_u8(&part, (uint8_t)psr->state);
		rld_put_i32(&part, (int32_t)psr->progress);
		rld_put_u64(&part, psr->updated);
		rld_put_u8(&part, flags);
		if (psr->kind != NULL)
			rld_put_str(&part, psr->kind);
		if (psr->app != NULL)
			rld_put_str(&part, psr->app);
		if (psr->title != NULL)
			rld_put_str(&part, psr->title);
		if (psr->msg != NULL)
			rld_put_str(&part, psr->msg);
	}
	rld_put_tlv_buf(dst, RLD_PANE_PROGRAM_STATUS, &part);
	rld_buf_free(&part);
}

static int
rld_read_program_status(struct rld_rd *rd, struct window_pane *wp)
{
	uint32_t	 count, i;
	uint8_t		 state, flags;
	int32_t		 progress;
	uint64_t	 updated;
	char		*id = NULL, *kind = NULL, *app = NULL;
	char		*title = NULL, *msg = NULL;

	if (rld_get_u32(rd, &count) != 0 || count > 256)
		return (-1);
	for (i = 0; i < count; i++) {
		id = kind = app = title = msg = NULL;
		if (rld_get_str(rd, &id) != 0 ||
		    rld_get_u8(rd, &state) != 0 ||
		    rld_get_i32(rd, &progress) != 0 ||
		    rld_get_u64(rd, &updated) != 0 ||
		    rld_get_u8(rd, &flags) != 0 ||
		    (flags & ~0xf) != 0)
			goto fail;
		if ((flags & 0x1) && rld_get_str(rd, &kind) != 0)
			goto fail;
		if ((flags & 0x2) && rld_get_str(rd, &app) != 0)
			goto fail;
		if ((flags & 0x4) && rld_get_str(rd, &title) != 0)
			goto fail;
		if ((flags & 0x8) && rld_get_str(rd, &msg) != 0)
			goto fail;
		if (program_status_restore_record(wp, id, state, kind,
		    progress, app, title, msg, updated) != 0)
			goto fail;
		free(id);
		free(kind);
		free(app);
		free(title);
		free(msg);
	}
	return (0);

fail:
	free(id);
	free(kind);
	free(app);
	free(title);
	free(msg);
	return (-1);
}

static void
rld_write_pane(struct rld_buf *dst, struct window_pane *wp)
{
	struct rld_buf	sub, part;
	int		i;
	uint32_t	keep_flags;

	rld_buf_init(&sub);
	rld_put_tlv_u32(&sub, RLD_PANE_ID, wp->id);
	rld_put_tlv_i32(&sub, RLD_PANE_FD, wp->fd);
	rld_put_tlv_i32(&sub, RLD_PANE_PID, (int32_t)wp->pid);
	rld_put_tlv_str(&sub, RLD_PANE_TTY, wp->tty);
	if (wp->cwd != NULL)
		rld_put_tlv_str(&sub, RLD_PANE_CWD, wp->cwd);
	if (wp->shell != NULL)
		rld_put_tlv_str(&sub, RLD_PANE_SHELL, wp->shell);
	if (wp->argc > 0 && wp->argv != NULL) {
		rld_buf_init(&part);
		rld_put_u32(&part, (uint32_t)wp->argc);
		for (i = 0; i < wp->argc; i++)
			rld_put_str(&part, wp->argv[i]);
		rld_put_tlv_buf(&sub, RLD_PANE_ARGV, &part);
		rld_buf_free(&part);
	}

	rld_buf_init(&part);
	rld_put_u32(&part, wp->sx);
	rld_put_u32(&part, wp->sy);
	rld_put_i32(&part, wp->xoff);
	rld_put_i32(&part, wp->yoff);
	rld_put_tlv_buf(&sub, RLD_PANE_GEOM, &part);
	rld_buf_free(&part);

	keep_flags = wp->flags & (PANE_INPUTOFF|PANE_EXITED|PANE_STATUSREADY|
	    PANE_EMPTY|PANE_FLOATOVERZOOM|PANE_CLOSEONCLICK|
	    PANE_CAPTUREALLKEYS|PANE_CLOSEONCANCEL);
	rld_put_tlv_u32(&sub, RLD_PANE_FLAGS, keep_flags);
	rld_put_tlv_i32(&sub, RLD_PANE_STATUS, wp->status);
	rld_put_tlv_u32(&sub, RLD_PANE_ACTIVE_POINT, wp->active_point);
	if (wp->cmd_line != NULL)
		rld_put_tlv_str(&sub, RLD_PANE_CMD_LINE, wp->cmd_line);
	rld_put_tlv_i32(&sub, RLD_PANE_CMD_STATUS, wp->cmd_status);

	rld_write_options(&sub, RLD_PANE_OPTIONS, wp->options);
	rld_write_screen(&sub, RLD_PANE_SCREEN, &wp->base);
	rld_write_program_status(&sub, wp);

	rld_put_tlv_buf(dst, RLD_WIN_PANE, &sub);
	rld_buf_free(&sub);
}

static void
rld_write_window(struct rld_buf *dst, struct window *w)
{
	struct rld_buf		 sub, part;
	struct window_pane	*wp, *zwp;
	struct layout_cell	*lc;
	char			*layout;
	uint32_t		 keep_flags;

	rld_buf_init(&sub);
	rld_put_tlv_u32(&sub, RLD_WIN_ID, w->id);
	rld_put_tlv_str(&sub, RLD_WIN_NAME, w->name);

	rld_buf_init(&part);
	rld_put_u32(&part, w->sx);
	rld_put_u32(&part, w->sy);
	rld_put_u32(&part, w->manual_sx);
	rld_put_u32(&part, w->manual_sy);
	rld_put_u32(&part, w->xpixel);
	rld_put_u32(&part, w->ypixel);
	rld_put_tlv_buf(&sub, RLD_WIN_GEOM, &part);
	rld_buf_free(&part);

	keep_flags = w->flags & WINDOW_ALERTFLAGS;
	rld_put_tlv_u32(&sub, RLD_WIN_FLAGS, keep_flags);
	rld_put_tlv_i32(&sub, RLD_WIN_LASTLAYOUT, w->lastlayout);
	rld_put_tlv_tv(&sub, RLD_WIN_CREATION_TIME, &w->creation_time);
	rld_put_tlv_tv(&sub, RLD_WIN_ACTIVITY_TIME, &w->activity_time);

	if (w->active != NULL)
		rld_put_tlv_u32(&sub, RLD_WIN_ACTIVE_PANE, w->active->id);
	if ((w->flags & WINDOW_ZOOMED) &&
	    (zwp = window_zoomed_pane(w)) != NULL) {
		rld_put_tlv_u32(&sub, RLD_WIN_ZOOMED_PANE, zwp->id);
		lc = w->saved_layout_root;
	} else
		lc = w->layout_root;

	layout = layout_dump(w, lc, 0);
	if (layout != NULL) {
		rld_put_tlv_str(&sub, RLD_WIN_LAYOUT, layout);
		free(layout);
	}
	if (w->old_layout != NULL)
		rld_put_tlv_str(&sub, RLD_WIN_OLD_LAYOUT, w->old_layout);

	rld_write_options(&sub, RLD_WIN_OPTIONS, w->options);

	TAILQ_FOREACH(wp, &w->panes, entry)
		rld_write_pane(&sub, wp);

	rld_put_tlv_buf(dst, RLD_TAG_WINDOW, &sub);
	rld_buf_free(&sub);
}

static void
rld_write_session(struct rld_buf *dst, struct session *s)
{
	struct rld_buf	 sub, part;
	struct winlink	*wl;

	rld_buf_init(&sub);
	rld_put_tlv_u32(&sub, RLD_SESS_ID, s->id);
	rld_put_tlv_str(&sub, RLD_SESS_NAME, s->name);
	if (s->cwd != NULL)
		rld_put_tlv_str(&sub, RLD_SESS_CWD, s->cwd);
	rld_put_tlv_i32(&sub, RLD_SESS_FLAGS, s->flags);
	rld_put_tlv_tv(&sub, RLD_SESS_CREATION_TIME, &s->creation_time);
	rld_put_tlv_tv(&sub, RLD_SESS_ACTIVITY_TIME, &s->activity_time);
	rld_put_tlv_tv(&sub, RLD_SESS_LAST_ATTACHED_TIME,
	    &s->last_attached_time);
	if (s->curw != NULL)
		rld_put_tlv_i32(&sub, RLD_SESS_CURW_IDX, s->curw->idx);

	rld_buf_init(&part);
	TAILQ_FOREACH(wl, &s->lastw, sentry)
		rld_put_i32(&part, wl->idx);
	if (part.len > 0)
		rld_put_tlv_buf(&sub, RLD_SESS_LASTW, &part);
	rld_buf_free(&part);

	RB_FOREACH(wl, winlinks, &s->windows) {
		rld_buf_init(&part);
		rld_put_i32(&part, wl->idx);
		rld_put_u32(&part, wl->window->id);
		rld_put_i32(&part, wl->flags);
		rld_put_tlv_buf(&sub, RLD_SESS_WINLINK, &part);
		rld_buf_free(&part);
	}

	rld_write_environ(&sub, RLD_SESS_ENVIRON, s->environ);
	rld_write_options(&sub, RLD_SESS_OPTIONS, s->options);

	rld_put_tlv_buf(dst, RLD_TAG_SESSION, &sub);
	rld_buf_free(&sub);
}

static void
rld_write_paste_buffers(struct rld_buf *dst)
{
	struct paste_buffer	**list = NULL, *pb;
	u_int			  count = 0, i;
	struct rld_buf		  sub;
	const char		 *data;
	size_t			  size;

	pb = NULL;
	while ((pb = paste_walk(pb)) != NULL) {
		list = xreallocarray(list, count + 1, sizeof *list);
		list[count++] = pb;
	}
	/* Serialize oldest first so paste_set restores newest on top. */
	for (i = count; i > 0; i--) {
		pb = list[i - 1];
		data = paste_buffer_data(pb, &size);
		rld_buf_init(&sub);
		rld_put_tlv_str(&sub, RLD_PB_NAME, paste_buffer_name(pb));
		rld_put_tlv(&sub, RLD_PB_DATA, data, size);
		rld_put_tlv_buf(dst, RLD_TAG_PASTE_BUFFER, &sub);
		rld_buf_free(&sub);
	}
	free(list);
}

static void
rld_serialize_all(const struct server_reload_meta *meta, struct rld_buf *out)
{
	struct rld_buf	 srv;
	struct window	*w;
	struct session	*s;
	u_int		 next_wid, next_pid, i;

	rld_buf_init(out);
	rld_put_bytes(out, RLD_MAGIC, RLD_MAGIC_LEN);
	rld_put_u32(out, RLD_VERSION);
	rld_put_u32(out, 0);

	window_get_next_ids(&next_wid, &next_pid);

	rld_buf_init(&srv);
	rld_put_tlv_str(&srv, RLD_SRV_SOCKET_PATH, socket_path);
	rld_put_tlv_i32(&srv, RLD_SRV_SOCKET_FD, meta->server_fd);
	rld_put_tlv_u64(&srv, RLD_SRV_SOCKET_DEV, (uint64_t)meta->socket_dev);
	rld_put_tlv_u64(&srv, RLD_SRV_SOCKET_INO, (uint64_t)meta->socket_ino);
	rld_put_tlv_i32(&srv, RLD_SRV_CREATED_SOCKET, meta->created_socket);
	rld_put_tlv_u64(&srv, RLD_SRV_CLIENT_FLAGS, meta->client_flags);
	rld_put_tlv_u32(&srv, RLD_SRV_NEXT_SESSION_ID, next_session_id);
	rld_put_tlv_u32(&srv, RLD_SRV_NEXT_WINDOW_ID, next_wid);
	rld_put_tlv_u32(&srv, RLD_SRV_NEXT_PANE_ID, next_pid);
	rld_put_tlv_tv(&srv, RLD_SRV_START_TIME, &start_time);
	rld_put_tlv_i32(&srv, RLD_SRV_CFG_QUIET, cfg_quiet);
	for (i = 0; i < cfg_nfiles; i++)
		rld_put_tlv_str(&srv, RLD_SRV_CFG_FILE, cfg_files[i]);
	if (rld_self_bin != NULL)
		rld_put_tlv_str(&srv, RLD_SRV_BIN_PATH, rld_self_bin);
	rld_put_tlv_buf(out, RLD_TAG_SERVER, &srv);
	rld_buf_free(&srv);

	rld_write_environ(out, RLD_TAG_GLOBAL_ENVIRON, global_environ);
	rld_write_options(out, RLD_TAG_GLOBAL_OPTIONS, global_options);
	rld_write_options(out, RLD_TAG_GLOBAL_S_OPTIONS, global_s_options);
	rld_write_options(out, RLD_TAG_GLOBAL_W_OPTIONS, global_w_options);
	rld_write_paste_buffers(out);

	RB_FOREACH(w, windows, &windows)
		rld_write_window(out, w);
	RB_FOREACH(s, sessions, &sessions)
		rld_write_session(out, s);
}

static int
rld_create_memfd(const u_char *data, size_t len, char **cause)
{
	int		 fd = -1;
	size_t		 off;
	ssize_t		 n;
	char		 tmpl[PATH_MAX];
	const char	*tmpdir;

#ifdef __linux__
	fd = memfd_create("tmux-reload", 0);
	if (fd == -1 && errno != ENOSYS) {
		xasprintf(cause, "memfd_create failed: %s", strerror(errno));
		return (-1);
	}
#endif
	if (fd == -1) {
		tmpdir = getenv("TMPDIR");
		if (tmpdir == NULL || *tmpdir == '\0')
			tmpdir = _PATH_TMP;
		xsnprintf(tmpl, sizeof tmpl, "%s/tmux-reload.XXXXXX", tmpdir);
		fd = mkstemp(tmpl);
		if (fd == -1) {
			xasprintf(cause, "mkstemp failed: %s", strerror(errno));
			return (-1);
		}
		unlink(tmpl);
	}

	off = 0;
	while (off < len) {
		n = write(fd, data + off, len - off);
		if (n == -1) {
			if (errno == EINTR)
				continue;
			xasprintf(cause, "snapshot write failed: %s",
			    strerror(errno));
			close(fd);
			return (-1);
		}
		off += (size_t)n;
	}
	if (lseek(fd, 0, SEEK_SET) == -1) {
		xasprintf(cause, "snapshot lseek failed: %s", strerror(errno));
		close(fd);
		return (-1);
	}
	return (fd);
}

static int
rld_read_all_fd(int fd, u_char **out, size_t *outlen, char **cause)
{
	u_char	*buf = NULL;
	size_t	 len = 0, cap = 0;
	ssize_t	 n;

	if (lseek(fd, 0, SEEK_SET) == -1) {
		xasprintf(cause, "snapshot lseek failed: %s", strerror(errno));
		return (-1);
	}
	cap = 65536;
	buf = xmalloc(cap);
	for (;;) {
		if (cap - len < 16384) {
			if (cap >= RLD_MAX_SNAPSHOT) {
				xasprintf(cause, "snapshot exceeds size limit");
				free(buf);
				return (-1);
			}
			cap *= 2;
			if (cap > RLD_MAX_SNAPSHOT)
				cap = RLD_MAX_SNAPSHOT;
			buf = xrealloc(buf, cap);
		}
		n = read(fd, buf + len, cap - len);
		if (n == -1) {
			if (errno == EINTR)
				continue;
			xasprintf(cause, "snapshot read failed: %s",
			    strerror(errno));
			free(buf);
			return (-1);
		}
		if (n == 0)
			break;
		len += (size_t)n;
	}
	*out = buf;
	*outlen = len;
	return (0);
}

static int
rld_fd_in_list(int fd, const int *keep, size_t nkeep)
{
	size_t	i;

	for (i = 0; i < nkeep; i++) {
		if (keep[i] == fd)
			return (1);
	}
	return (0);
}

static void
rld_prepare_cloexec(const int *keep, size_t nkeep)
{
	DIR		*dir;
	struct dirent	*de;
	int		 fd, dirfd_num, flags;
	long		 maxfd;
	size_t		 i;
	const char	*errstr;

	dir = opendir("/proc/self/fd");
	if (dir != NULL) {
		dirfd_num = dirfd(dir);
		while ((de = readdir(dir)) != NULL) {
			if (de->d_name[0] == '.')
				continue;
			fd = strtonum(de->d_name, 0, INT_MAX, &errstr);
			if (errstr != NULL || fd == dirfd_num)
				continue;
			flags = fcntl(fd, F_GETFD);
			if (flags == -1)
				continue;
			if (rld_fd_in_list(fd, keep, nkeep))
				fcntl(fd, F_SETFD, flags & ~FD_CLOEXEC);
			else
				fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
		}
		closedir(dir);
	} else {
		maxfd = sysconf(_SC_OPEN_MAX);
		if (maxfd < 0 || maxfd > 65536)
			maxfd = 65536;
		for (fd = 0; fd < (int)maxfd; fd++) {
			flags = fcntl(fd, F_GETFD);
			if (flags == -1)
				continue;
			if (rld_fd_in_list(fd, keep, nkeep))
				fcntl(fd, F_SETFD, flags & ~FD_CLOEXEC);
			else
				fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
		}
	}

	for (i = 0; i < nkeep; i++) {
		if (keep[i] < 0)
			continue;
		flags = fcntl(keep[i], F_GETFD);
		if (flags != -1)
			fcntl(keep[i], F_SETFD, flags & ~FD_CLOEXEC);
	}
}

static int
rld_check_header(struct rld_rd *rd, char **cause)
{
	char		magic[RLD_MAGIC_LEN];
	uint32_t	ver, hflags;

	if (rld_get_bytes(rd, magic, sizeof magic) != 0 ||
	    memcmp(magic, RLD_MAGIC, RLD_MAGIC_LEN) != 0) {
		xasprintf(cause, "invalid reload snapshot magic");
		return (-1);
	}
	if (rld_get_u32(rd, &ver) != 0 || rld_get_u32(rd, &hflags) != 0) {
		xasprintf(cause, "truncated reload snapshot header");
		return (-1);
	}
	if (ver != RLD_VERSION) {
		xasprintf(cause, "unsupported reload snapshot version %u", ver);
		return (-1);
	}
	return (0);
}

static int
rld_check_pane(struct rld_rd *rd)
{
	struct rld_rd	 sub;
	uint16_t	 tag;
	int		 rc, have_id = 0, have_screen = 0;
	uint32_t	 u32, argc, i;
	int32_t		 i32;
	char		*s;

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_PANE_ID:
			if (rld_get_u32(&sub, &u32) != 0)
				return (-1);
			have_id = 1;
			break;
		case RLD_PANE_FD:
		case RLD_PANE_PID:
		case RLD_PANE_STATUS:
		case RLD_PANE_CMD_STATUS:
			if (rld_get_i32(&sub, &i32) != 0)
				return (-1);
			break;
		case RLD_PANE_FLAGS:
		case RLD_PANE_ACTIVE_POINT:
			if (rld_get_u32(&sub, &u32) != 0)
				return (-1);
			break;
		case RLD_PANE_GEOM:
			if (rld_get_u32(&sub, &u32) != 0 ||
			    rld_get_u32(&sub, &u32) != 0 ||
			    rld_get_i32(&sub, &i32) != 0 ||
			    rld_get_i32(&sub, &i32) != 0)
				return (-1);
			break;
		case RLD_PANE_ARGV:
			if (rld_get_u32(&sub, &argc) != 0)
				return (-1);
			for (i = 0; i < argc; i++) {
				if (rld_get_str(&sub, &s) != 0)
					return (-1);
				free(s);
			}
			break;
		case RLD_PANE_OPTIONS:
			if (rld_read_options(&sub, NULL) != 0)
				return (-1);
			break;
		case RLD_PANE_SCREEN:
			if (rld_read_screen(&sub, NULL) != 0)
				return (-1);
			have_screen = 1;
			break;
		case RLD_PANE_PROGRAM_STATUS:
			if (rld_read_program_status(&sub, NULL) != 0)
				return (-1);
			break;
		}
	}
	return (rc < 0 || !have_id || !have_screen ? -1 : 0);
}

static int
rld_check_window(struct rld_rd *rd)
{
	struct rld_rd	 sub;
	uint16_t	 tag;
	int		 rc, have_id = 0, npanes = 0;
	uint32_t	 u32;
	int32_t		 i32;
	struct timeval	 tv;

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_WIN_ID:
			if (rld_get_u32(&sub, &u32) != 0)
				return (-1);
			have_id = 1;
			break;
		case RLD_WIN_GEOM:
			if (rld_get_u32(&sub, &u32) != 0 ||
			    rld_get_u32(&sub, &u32) != 0 ||
			    rld_get_u32(&sub, &u32) != 0 ||
			    rld_get_u32(&sub, &u32) != 0 ||
			    rld_get_u32(&sub, &u32) != 0 ||
			    rld_get_u32(&sub, &u32) != 0)
				return (-1);
			break;
		case RLD_WIN_FLAGS:
		case RLD_WIN_ACTIVE_PANE:
		case RLD_WIN_ZOOMED_PANE:
			if (rld_get_u32(&sub, &u32) != 0)
				return (-1);
			break;
		case RLD_WIN_LASTLAYOUT:
			if (rld_get_i32(&sub, &i32) != 0)
				return (-1);
			break;
		case RLD_WIN_CREATION_TIME:
		case RLD_WIN_ACTIVITY_TIME:
			if (rld_get_tv(&sub, &tv) != 0)
				return (-1);
			break;
		case RLD_WIN_OPTIONS:
			if (rld_read_options(&sub, NULL) != 0)
				return (-1);
			break;
		case RLD_WIN_PANE:
			if (rld_check_pane(&sub) != 0)
				return (-1);
			npanes++;
			break;
		}
	}
	return (rc < 0 || !have_id || npanes == 0 ? -1 : 0);
}

static int
rld_check_session(struct rld_rd *rd)
{
	struct rld_rd	 sub;
	uint16_t	 tag;
	int		 rc, have_id = 0, have_name = 0;
	uint32_t	 u32;
	int32_t		 i32;
	struct timeval	 tv;

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_SESS_ID:
			if (rld_get_u32(&sub, &u32) != 0)
				return (-1);
			have_id = 1;
			break;
		case RLD_SESS_NAME:
			have_name = 1;
			break;
		case RLD_SESS_FLAGS:
		case RLD_SESS_CURW_IDX:
			if (rld_get_i32(&sub, &i32) != 0)
				return (-1);
			break;
		case RLD_SESS_CREATION_TIME:
		case RLD_SESS_ACTIVITY_TIME:
		case RLD_SESS_LAST_ATTACHED_TIME:
			if (rld_get_tv(&sub, &tv) != 0)
				return (-1);
			break;
		case RLD_SESS_LASTW:
			while (sub.off < sub.len) {
				if (rld_get_i32(&sub, &i32) != 0)
					return (-1);
			}
			break;
		case RLD_SESS_WINLINK:
			if (rld_get_i32(&sub, &i32) != 0 ||
			    rld_get_u32(&sub, &u32) != 0 ||
			    rld_get_i32(&sub, &i32) != 0)
				return (-1);
			break;
		case RLD_SESS_ENVIRON:
			if (rld_read_environ(&sub, NULL) != 0)
				return (-1);
			break;
		case RLD_SESS_OPTIONS:
			if (rld_read_options(&sub, NULL) != 0)
				return (-1);
			break;
		}
	}
	return (rc < 0 || !have_id || !have_name ? -1 : 0);
}

int
server_reload_check(int fd)
{
	u_char		*buf = NULL;
	size_t		 len = 0;
	struct rld_rd	 rd, sub;
	uint16_t	 tag;
	int		 rc, have_server = 0;
	char		*cause = NULL;

	if (rld_read_all_fd(fd, &buf, &len, &cause) != 0) {
		fprintf(stderr, "%s\n", cause);
		free(cause);
		close(fd);
		return (1);
	}
	close(fd);

	rd.data = buf;
	rd.len = len;
	rd.off = 0;
	if (rld_check_header(&rd, &cause) != 0) {
		fprintf(stderr, "%s\n", cause);
		free(cause);
		free(buf);
		return (1);
	}

	while ((rc = rld_next_tlv(&rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_TAG_SERVER:
			have_server = 1;
			break;
		case RLD_TAG_GLOBAL_ENVIRON:
			if (rld_read_environ(&sub, NULL) != 0)
				goto bad;
			break;
		case RLD_TAG_GLOBAL_OPTIONS:
		case RLD_TAG_GLOBAL_S_OPTIONS:
		case RLD_TAG_GLOBAL_W_OPTIONS:
			if (rld_read_options(&sub, NULL) != 0)
				goto bad;
			break;
		case RLD_TAG_WINDOW:
			if (rld_check_window(&sub) != 0)
				goto bad;
			break;
		case RLD_TAG_SESSION:
			if (rld_check_session(&sub) != 0)
				goto bad;
			break;
		}
	}
	if (rc < 0 || !have_server)
		goto bad;
	free(buf);
	return (0);

bad:
	fprintf(stderr, "malformed reload snapshot\n");
	free(buf);
	return (1);
}

static int
rld_preflight(const char *bin_path, const struct server_reload_meta *meta,
    char **cause)
{
	struct rld_buf	 snap;
	int		 memfd, errpipe[2], status, keep[4];
	pid_t		 pid;
	char		 fd_str[32], errbuf[512];
	char		*argv[4];
	ssize_t		 n, total = 0;
	sigset_t	 set;

	if (access(bin_path, X_OK) != 0) {
		xasprintf(cause, "cannot execute %s: %s", bin_path,
		    strerror(errno));
		return (-1);
	}

	rld_serialize_all(meta, &snap);
	memfd = rld_create_memfd(snap.data, snap.len, cause);
	rld_buf_free(&snap);
	if (memfd == -1)
		return (-1);

	if (pipe(errpipe) != 0) {
		xasprintf(cause, "pipe failed: %s", strerror(errno));
		close(memfd);
		return (-1);
	}

	pid = fork();
	if (pid == -1) {
		xasprintf(cause, "fork failed: %s", strerror(errno));
		close(errpipe[0]);
		close(errpipe[1]);
		close(memfd);
		return (-1);
	}
	if (pid == 0) {
		close(errpipe[0]);
		if (dup2(errpipe[1], STDERR_FILENO) == -1)
			_exit(126);
		if (errpipe[1] != STDERR_FILENO)
			close(errpipe[1]);
		keep[0] = STDIN_FILENO;
		keep[1] = STDOUT_FILENO;
		keep[2] = STDERR_FILENO;
		keep[3] = memfd;
		rld_prepare_cloexec(keep, nitems(keep));

		sigemptyset(&set);
		sigprocmask(SIG_SETMASK, &set, NULL);

		xsnprintf(fd_str, sizeof fd_str, "%d", memfd);
		argv[0] = (char *)bin_path;
		argv[1] = (char *)"--reload-check";
		argv[2] = fd_str;
		argv[3] = NULL;
		execve(bin_path, argv, environ);
		fprintf(stderr, "execve %s failed: %s\n", bin_path,
		    strerror(errno));
		_exit(127);
	}

	close(errpipe[1]);
	close(memfd);

	while (total < (ssize_t)sizeof errbuf - 1) {
		n = read(errpipe[0], errbuf + total,
		    sizeof errbuf - 1 - (size_t)total);
		if (n == -1) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		total += n;
	}
	close(errpipe[0]);
	while (total > 0 && (errbuf[total - 1] == '\n' ||
	    errbuf[total - 1] == '\r'))
		total--;
	errbuf[total] = '\0';

	while (waitpid(pid, &status, 0) == -1) {
		if (errno != EINTR) {
			xasprintf(cause, "pre-flight waitpid failed: %s",
			    strerror(errno));
			return (-1);
		}
	}

	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		if (total > 0) {
			xasprintf(cause, "reload pre-flight failed: %s",
			    errbuf);
		} else if (WIFSIGNALED(status)) {
			xasprintf(cause,
			    "reload pre-flight killed by signal %d",
			    WTERMSIG(status));
		} else {
			xasprintf(cause,
			    "reload pre-flight exited with status %d",
			    WEXITSTATUS(status));
		}
		return (-1);
	}
	return (0);
}

static void
rld_timeout_cb(__unused int fd, __unused short events, __unused void *data)
{
	if (rld_pending)
		rld_do_exec();
}

int
server_reload_schedule(const char *bin_path,
    const struct server_reload_meta *meta, char **cause)
{
	const char	*path;
	struct client	*c;
	struct timeval	 tv = { .tv_sec = 0, .tv_usec = RLD_DRAIN_MS * 1000 };

	if (rld_pending) {
		*cause = xstrdup("reload already in progress");
		return (-1);
	}
	path = (bin_path != NULL && *bin_path != '\0') ? bin_path :
	    rld_self_bin;
	if (path == NULL || *path == '\0') {
		*cause = xstrdup("cannot determine tmux binary path");
		return (-1);
	}

	if (rld_preflight(path, meta, cause) != 0)
		return (-1);

	rld_pending = 1;
	free(rld_target_bin);
	rld_target_bin = xstrdup(path);
	rld_target_meta = *meta;

	/*
	 * Stop accepting new connections while draining existing clients.
	 * server_fd stays open and listening so reconnecting clients queue
	 * cleanly in the kernel backlog until the new server accepts them.
	 */
	server_stop_accept();

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == NULL || (c->flags & CLIENT_DEAD))
			continue;
		if (c->flags & CLIENT_CONTROL)
			server_client_detach(c, MSG_DETACH);
		else
			server_client_reload(c, rld_target_bin);
	}

	evtimer_set(&rld_timer, rld_timeout_cb, NULL);
	evtimer_add(&rld_timer, &tv);
	return (0);
}

void
server_reload_check_ready(void)
{
	if (rld_pending && TAILQ_EMPTY(&clients))
		rld_do_exec();
}

static void
rld_quiesce(void)
{
	struct window		*w;
	struct window_pane	*wp, *wp1;
	struct client		*c;
	size_t			 len;
	ssize_t			 n;

	job_kill_all();

	/* Return any popup-borrowed panes to their home windows. */
	RB_FOREACH(w, windows, &windows) {
		TAILQ_FOREACH_SAFE(wp, &w->panes, entry, wp1) {
			if (wp->popup_attach != NULL &&
			    popup_attach_is_borrowed(wp))
				popup_attach_park(wp);
		}
	}

	/* Exit transient modes and drain buffered pane input/output. */
	RB_FOREACH(w, windows, &windows) {
		TAILQ_FOREACH(wp, &w->panes, entry) {
			window_pane_reset_mode_all(wp);
			if (wp->event == NULL)
				continue;
			if (EVBUFFER_LENGTH(wp->event->input) > 0)
				input_parse_pane(wp);
			while (wp->fd >= 0 &&
			    (len = EVBUFFER_LENGTH(wp->event->output)) > 0) {
				n = write(wp->fd,
				    EVBUFFER_DATA(wp->event->output), len);
				if (n <= 0)
					break;
				evbuffer_drain(wp->event->output, (size_t)n);
			}
		}
	}

	/* Cleanly stop any client TTYs still attached past the drain deadline. */
	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL)
			tty_close(&c->tty);
	}
}

static void
rld_do_exec(void)
{
	struct rld_buf		 snap;
	struct window		*w;
	struct window_pane	*wp;
	int			 memfd, *keep = NULL;
	size_t			 nkeep = 0, cap = 16;
	char			 fd_str[32], *cause = NULL;
	char			*argv[4];
	sigset_t		 set;

	if (event_initialized(&rld_timer))
		evtimer_del(&rld_timer);

	rld_quiesce();
	rld_serialize_all(&rld_target_meta, &snap);
	memfd = rld_create_memfd(snap.data, snap.len, &cause);
	rld_buf_free(&snap);
	if (memfd == -1) {
		log_debug("server reload failed: %s", cause);
		server_add_message("reload failed: %s", cause);
		free(cause);
		rld_pending = 0;
		server_add_accept(0);
		return;
	}

	keep = xcalloc(cap, sizeof *keep);
	keep[nkeep++] = STDIN_FILENO;
	keep[nkeep++] = STDOUT_FILENO;
	keep[nkeep++] = STDERR_FILENO;
	keep[nkeep++] = rld_target_meta.server_fd;
	keep[nkeep++] = memfd;
	RB_FOREACH(w, windows, &windows) {
		TAILQ_FOREACH(wp, &w->panes, entry) {
			if (wp->fd < 0)
				continue;
			if (nkeep == cap) {
				cap *= 2;
				keep = xreallocarray(keep, cap, sizeof *keep);
			}
			keep[nkeep++] = wp->fd;
		}
	}
	rld_prepare_cloexec(keep, nkeep);
	free(keep);

	sigemptyset(&set);
	sigprocmask(SIG_SETMASK, &set, NULL);

	xsnprintf(fd_str, sizeof fd_str, "%d", memfd);
	argv[0] = rld_target_bin;
	argv[1] = (char *)"--reload-fd";
	argv[2] = fd_str;
	argv[3] = NULL;
	execve(rld_target_bin, argv, environ);

	log_debug("reload execve %s failed: %s", rld_target_bin,
	    strerror(errno));
	server_add_message("reload execve failed: %s", strerror(errno));
	close(memfd);
	rld_pending = 0;
	server_add_accept(0);
}

static int
rld_restore_server(struct rld_rd *rd, struct server_reload_meta *meta,
    u_int *next_sid, u_int *next_wid, u_int *next_pid)
{
	struct rld_rd	 sub;
	uint16_t	 tag;
	int		 rc, have_cfg = 0;
	uint32_t	 u32;
	int32_t		 i32;
	uint64_t	 u64;
	u_int		 i;
	char		*s;

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_SRV_SOCKET_PATH:
			socket_path = rld_rd_strdup(&sub);
			break;
		case RLD_SRV_SOCKET_FD:
			if (rld_get_i32(&sub, &i32) != 0)
				return (-1);
			meta->server_fd = i32;
			break;
		case RLD_SRV_SOCKET_DEV:
			if (rld_get_u64(&sub, &u64) != 0)
				return (-1);
			meta->socket_dev = (dev_t)u64;
			break;
		case RLD_SRV_SOCKET_INO:
			if (rld_get_u64(&sub, &u64) != 0)
				return (-1);
			meta->socket_ino = (ino_t)u64;
			break;
		case RLD_SRV_CREATED_SOCKET:
			if (rld_get_i32(&sub, &i32) != 0)
				return (-1);
			meta->created_socket = i32;
			break;
		case RLD_SRV_CLIENT_FLAGS:
			if (rld_get_u64(&sub, &u64) != 0)
				return (-1);
			meta->client_flags = u64;
			break;
		case RLD_SRV_NEXT_SESSION_ID:
			if (rld_get_u32(&sub, &u32) != 0)
				return (-1);
			*next_sid = u32;
			break;
		case RLD_SRV_NEXT_WINDOW_ID:
			if (rld_get_u32(&sub, &u32) != 0)
				return (-1);
			*next_wid = u32;
			break;
		case RLD_SRV_NEXT_PANE_ID:
			if (rld_get_u32(&sub, &u32) != 0)
				return (-1);
			*next_pid = u32;
			break;
		case RLD_SRV_START_TIME:
			if (rld_get_tv(&sub, &start_time) != 0)
				return (-1);
			break;
		case RLD_SRV_CFG_QUIET:
			if (rld_get_i32(&sub, &i32) != 0)
				return (-1);
			cfg_quiet = i32;
			break;
		case RLD_SRV_CFG_FILE:
			if (!have_cfg) {
				for (i = 0; i < cfg_nfiles; i++)
					free(cfg_files[i]);
				cfg_nfiles = 0;
				have_cfg = 1;
			}
			cfg_files = xreallocarray(cfg_files, cfg_nfiles + 1,
			    sizeof *cfg_files);
			cfg_files[cfg_nfiles++] = rld_rd_strdup(&sub);
			break;
		case RLD_SRV_BIN_PATH:
			s = rld_rd_strdup(&sub);
			if (rld_self_bin == NULL)
				rld_self_bin = s;
			else
				free(s);
			break;
		}
	}
	return (rc < 0 ? -1 : 0);
}

static int
rld_restore_paste_buffer(struct rld_rd *rd)
{
	struct rld_rd	 sub;
	uint16_t	 tag;
	int		 rc;
	char		*name = NULL, *data = NULL, *cause = NULL;
	size_t		 size = 0;

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		if (tag == RLD_PB_NAME) {
			free(name);
			name = rld_rd_strdup(&sub);
		} else if (tag == RLD_PB_DATA) {
			free(data);
			size = sub.len;
			data = xmalloc(size == 0 ? 1 : size);
			if (size > 0)
				memcpy(data, sub.data, size);
		}
	}
	if (rc < 0 || name == NULL || data == NULL) {
		free(name);
		free(data);
		return (-1);
	}
	if (paste_set(data, size, name, &cause) != 0) {
		log_debug("reload paste buffer %s: %s", name,
		    cause != NULL ? cause : "failed");
		free(cause);
		free(data);
	}
	free(name);
	return (0);
}

static int
rld_restore_pane(struct window *w, struct rld_rd *rd,
    struct rld_pane_saved *ps)
{
	struct rld_rd		 sub, opt_rd, ps_rd;
	uint16_t		 tag;
	int			 rc, have_opt = 0, have_ps = 0, have_id = 0;
	uint32_t		 id = 0, sx = w->sx, sy = w->sy, pflags = 0;
	uint32_t		 active_point = 0, argc = 0, i, hlimit;
	int32_t			 fd = -1, pid = 0, xoff = 0, yoff = 0;
	int32_t			 status = 0, cmd_status = -1;
	char			*tty = NULL, *cwd = NULL, *shell = NULL;
	char			*cmd_line = NULL, **argv = NULL;
	struct window_pane	*wp;

	memset(ps, 0, sizeof *ps);
	ps->fd = -1;
	memset(&opt_rd, 0, sizeof opt_rd);
	memset(&ps_rd, 0, sizeof ps_rd);

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_PANE_ID:
			if (rld_get_u32(&sub, &id) != 0)
				goto fail;
			have_id = 1;
			break;
		case RLD_PANE_FD:
			if (rld_get_i32(&sub, &fd) != 0)
				goto fail;
			break;
		case RLD_PANE_PID:
			if (rld_get_i32(&sub, &pid) != 0)
				goto fail;
			break;
		case RLD_PANE_TTY:
			free(tty);
			tty = rld_rd_strdup(&sub);
			break;
		case RLD_PANE_CWD:
			free(cwd);
			cwd = rld_rd_strdup(&sub);
			break;
		case RLD_PANE_SHELL:
			free(shell);
			shell = rld_rd_strdup(&sub);
			break;
		case RLD_PANE_ARGV:
			cmd_free_argv(argc, argv);
			argv = NULL;
			argc = 0;
			if (rld_get_u32(&sub, &argc) != 0)
				goto fail;
			if (argc > 0) {
				argv = xcalloc(argc, sizeof *argv);
				for (i = 0; i < argc; i++) {
					if (rld_get_str(&sub, &argv[i]) != 0)
						goto fail;
				}
			}
			break;
		case RLD_PANE_GEOM:
			if (rld_get_u32(&sub, &sx) != 0 ||
			    rld_get_u32(&sub, &sy) != 0 ||
			    rld_get_i32(&sub, &xoff) != 0 ||
			    rld_get_i32(&sub, &yoff) != 0)
				goto fail;
			break;
		case RLD_PANE_FLAGS:
			if (rld_get_u32(&sub, &pflags) != 0)
				goto fail;
			break;
		case RLD_PANE_STATUS:
			if (rld_get_i32(&sub, &status) != 0)
				goto fail;
			break;
		case RLD_PANE_ACTIVE_POINT:
			if (rld_get_u32(&sub, &active_point) != 0)
				goto fail;
			break;
		case RLD_PANE_CMD_LINE:
			free(cmd_line);
			cmd_line = rld_rd_strdup(&sub);
			break;
		case RLD_PANE_CMD_STATUS:
			if (rld_get_i32(&sub, &cmd_status) != 0)
				goto fail;
			break;
		case RLD_PANE_OPTIONS:
			opt_rd = sub;
			have_opt = 1;
			break;
		case RLD_PANE_SCREEN:
			ps->screen_rd = sub;
			ps->has_screen = 1;
			break;
		case RLD_PANE_PROGRAM_STATUS:
			ps_rd = sub;
			have_ps = 1;
			break;
		}
	}
	if (rc < 0 || !have_id)
		goto fail;

	hlimit = options_get_number(global_s_options, "history-limit");
	window_set_next_ids(w->id + 1, id);
	wp = window_add_pane(w, NULL, hlimit, SPAWN_FULLSIZE);
	wp->sx = sx;
	wp->sy = sy;
	wp->xoff = xoff;
	wp->yoff = yoff;
	wp->pid = (pid_t)pid;
	if (tty != NULL)
		strlcpy(wp->tty, tty, sizeof wp->tty);
	wp->cwd = cwd;
	cwd = NULL;
	wp->shell = shell;
	shell = NULL;
	wp->argc = (int)argc;
	wp->argv = argv;
	argv = NULL;
	argc = 0;
	wp->flags |= pflags | PANE_REDRAW | PANE_STYLECHANGED;
	wp->status = status;
	wp->active_point = active_point;
	wp->cmd_line = cmd_line;
	cmd_line = NULL;
	wp->cmd_status = cmd_status;

	if (have_opt && rld_read_options(&opt_rd, wp->options) != 0)
		goto fail;
	if (have_ps && rld_read_program_status(&ps_rd, wp) != 0)
		goto fail;
	colour_palette_from_option(&wp->palette, wp->options);
	style_set_scrollbar_style_from_option(&wp->scrollbar_style,
	    wp->options);

	ps->wp = wp;
	ps->fd = fd;

	free(tty);
	return (0);

fail:
	free(tty);
	free(cwd);
	free(shell);
	free(cmd_line);
	cmd_free_argv(argc, argv);
	return (-1);
}

static int
rld_restore_window(struct rld_rd *rd, struct window **out_w, char **cause)
{
	struct rld_rd		 sub, opt_rd, *pane_rds = NULL;
	uint16_t		 tag;
	int			 rc, have_id = 0, have_opt = 0;
	int			 have_active = 0, have_zoom = 0;
	uint32_t		 id = 0, sx = 80, sy = 24, msx = 80, msy = 24;
	uint32_t		 xpixel = 0, ypixel = 0, wflags = 0;
	uint32_t		 active_id = 0, zoomed_id = 0;
	int32_t			 lastlayout = -1;
	struct timeval		 ctime_tv = { 0 }, atime_tv = { 0 };
	int			 have_ctime = 0, have_atime = 0;
	char			*name = NULL, *layout = NULL;
	char			*old_layout = NULL, *lcause = NULL;
	size_t			 npanes = 0, i;
	struct window		*w;
	struct window_pane	*wp, *awp, *zwp;
	struct rld_pane_saved	*saved = NULL;

	memset(&opt_rd, 0, sizeof opt_rd);
	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_WIN_ID:
			if (rld_get_u32(&sub, &id) != 0)
				goto fail;
			have_id = 1;
			break;
		case RLD_WIN_NAME:
			free(name);
			name = rld_rd_strdup(&sub);
			break;
		case RLD_WIN_GEOM:
			if (rld_get_u32(&sub, &sx) != 0 ||
			    rld_get_u32(&sub, &sy) != 0 ||
			    rld_get_u32(&sub, &msx) != 0 ||
			    rld_get_u32(&sub, &msy) != 0 ||
			    rld_get_u32(&sub, &xpixel) != 0 ||
			    rld_get_u32(&sub, &ypixel) != 0)
				goto fail;
			break;
		case RLD_WIN_FLAGS:
			if (rld_get_u32(&sub, &wflags) != 0)
				goto fail;
			break;
		case RLD_WIN_LASTLAYOUT:
			if (rld_get_i32(&sub, &lastlayout) != 0)
				goto fail;
			break;
		case RLD_WIN_CREATION_TIME:
			if (rld_get_tv(&sub, &ctime_tv) != 0)
				goto fail;
			have_ctime = 1;
			break;
		case RLD_WIN_ACTIVITY_TIME:
			if (rld_get_tv(&sub, &atime_tv) != 0)
				goto fail;
			have_atime = 1;
			break;
		case RLD_WIN_ACTIVE_PANE:
			if (rld_get_u32(&sub, &active_id) != 0)
				goto fail;
			have_active = 1;
			break;
		case RLD_WIN_ZOOMED_PANE:
			if (rld_get_u32(&sub, &zoomed_id) != 0)
				goto fail;
			have_zoom = 1;
			break;
		case RLD_WIN_LAYOUT:
			free(layout);
			layout = rld_rd_strdup(&sub);
			break;
		case RLD_WIN_OLD_LAYOUT:
			free(old_layout);
			old_layout = rld_rd_strdup(&sub);
			break;
		case RLD_WIN_OPTIONS:
			opt_rd = sub;
			have_opt = 1;
			break;
		case RLD_WIN_PANE:
			pane_rds = xreallocarray(pane_rds, npanes + 1,
			    sizeof *pane_rds);
			pane_rds[npanes++] = sub;
			break;
		}
	}
	if (rc < 0 || !have_id || npanes == 0)
		goto fail;

	window_set_next_ids(id, 0);
	w = window_create(sx, sy, xpixel, ypixel);
	/* Pin window until sessions attach winlinks during restore. */
	window_add_ref(w, __func__);
	w->manual_sx = msx;
	w->manual_sy = msy;
	w->flags |= wflags;
	w->lastlayout = lastlayout;
	if (name != NULL) {
		free(w->name);
		w->name = xstrdup(name);
	}
	if (have_ctime)
		w->creation_time = ctime_tv;
	if (have_atime)
		w->activity_time = atime_tv;
	w->old_layout = old_layout;
	old_layout = NULL;
	if (have_opt && rld_read_options(&opt_rd, w->options) != 0)
		goto fail;
	w->sb = options_get_number(w->options, "pane-scrollbars");
	w->sb_pos = options_get_number(w->options, "pane-scrollbars-position");

	saved = xcalloc(npanes, sizeof *saved);
	for (i = 0; i < npanes; i++) {
		if (rld_restore_pane(w, &pane_rds[i], &saved[i]) != 0)
			goto fail;
	}

	/* Initialize layout before restoring grids so layout_parse doesn't reflow them. */
	layout_init(w, TAILQ_FIRST(&w->panes));
	if (layout != NULL) {
		if (layout_parse(w, layout, &lcause) != 0) {
			log_debug("reload layout_parse @%u failed: %s", w->id,
			    lcause != NULL ? lcause : "unknown");
			free(lcause);
		}
	}
	if (have_zoom) {
		zwp = window_pane_find_by_id(zoomed_id);
		if (zwp != NULL && zwp->window == w)
			window_zoom(zwp);
	}
	if (have_active) {
		awp = window_pane_find_by_id(active_id);
		if (awp != NULL && awp->window == w)
			window_set_active_pane(w, awp, 0);
	}
	if (w->active == NULL)
		window_set_active_pane(w, TAILQ_FIRST(&w->panes), 0);

	/* Now restore exact screen/scrollback grids and attach inherited PTY fds. */
	for (i = 0; i < npanes; i++) {
		wp = saved[i].wp;
		if (saved[i].has_screen) {
			if (rld_read_screen(&saved[i].screen_rd,
			    &wp->base) != 0) {
				xasprintf(cause, "failed to restore pane %%%u",
				    wp->id);
				goto fail;
			}
			if (wp->base.grid != NULL &&
			    (wp->base.grid->sx != wp->sx ||
			     wp->base.grid->sy != wp->sy))
				screen_resize(&wp->base, wp->sx, wp->sy, 1);
		}
		wp->screen = &wp->base;
		if (saved[i].fd >= 0 && fcntl(saved[i].fd, F_GETFD) != -1) {
			wp->fd = saved[i].fd;
			window_pane_set_event(wp);
			if (wp->base.saved_grid != NULL && wp->pid > 0) {
				if (killpg(wp->pid, SIGWINCH) != 0)
					kill(wp->pid, SIGWINCH);
			}
		} else if (saved[i].fd >= 0) {
			wp->flags |= PANE_EXITED;
		}
	}

	if (out_w != NULL)
		*out_w = w;

	free(saved);
	free(pane_rds);
	free(name);
	free(layout);
	free(old_layout);
	return (0);

fail:
	free(saved);
	free(pane_rds);
	free(name);
	free(layout);
	free(old_layout);
	return (-1);
}

struct rld_wl_item {
	int32_t		idx;
	uint32_t	wid;
	int32_t		flags;
};

static int
rld_restore_session(struct rld_rd *rd)
{
	struct rld_rd		 sub, env_rd, opt_rd, lastw_rd;
	uint16_t		 tag;
	int			 rc, have_id = 0, have_name = 0;
	int			 have_env = 0, have_opt = 0, have_curw = 0;
	int			 have_lastw = 0, have_ctime = 0;
	int			 have_atime = 0, have_latime = 0;
	uint32_t		 id = 0;
	int32_t			 sflags = 0, curw_idx = 0, lidx;
	struct timeval		 ctime_tv = { 0 }, atime_tv = { 0 };
	struct timeval		 latime_tv = { 0 };
	char			*name = NULL, *cwd = NULL, *cause = NULL;
	struct rld_wl_item	*wls = NULL;
	size_t			 nwls = 0, i;
	struct environ		*env;
	struct options		*oo;
	struct session		*s;
	struct window		*w;
	struct winlink		*wl;

	memset(&env_rd, 0, sizeof env_rd);
	memset(&opt_rd, 0, sizeof opt_rd);
	memset(&lastw_rd, 0, sizeof lastw_rd);

	while ((rc = rld_next_tlv(rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_SESS_ID:
			if (rld_get_u32(&sub, &id) != 0)
				goto fail;
			have_id = 1;
			break;
		case RLD_SESS_NAME:
			free(name);
			name = rld_rd_strdup(&sub);
			have_name = 1;
			break;
		case RLD_SESS_CWD:
			free(cwd);
			cwd = rld_rd_strdup(&sub);
			break;
		case RLD_SESS_FLAGS:
			if (rld_get_i32(&sub, &sflags) != 0)
				goto fail;
			break;
		case RLD_SESS_CREATION_TIME:
			if (rld_get_tv(&sub, &ctime_tv) != 0)
				goto fail;
			have_ctime = 1;
			break;
		case RLD_SESS_ACTIVITY_TIME:
			if (rld_get_tv(&sub, &atime_tv) != 0)
				goto fail;
			have_atime = 1;
			break;
		case RLD_SESS_LAST_ATTACHED_TIME:
			if (rld_get_tv(&sub, &latime_tv) != 0)
				goto fail;
			have_latime = 1;
			break;
		case RLD_SESS_CURW_IDX:
			if (rld_get_i32(&sub, &curw_idx) != 0)
				goto fail;
			have_curw = 1;
			break;
		case RLD_SESS_LASTW:
			lastw_rd = sub;
			have_lastw = 1;
			break;
		case RLD_SESS_WINLINK:
			wls = xreallocarray(wls, nwls + 1, sizeof *wls);
			if (rld_get_i32(&sub, &wls[nwls].idx) != 0 ||
			    rld_get_u32(&sub, &wls[nwls].wid) != 0 ||
			    rld_get_i32(&sub, &wls[nwls].flags) != 0)
				goto fail;
			nwls++;
			break;
		case RLD_SESS_ENVIRON:
			env_rd = sub;
			have_env = 1;
			break;
		case RLD_SESS_OPTIONS:
			opt_rd = sub;
			have_opt = 1;
			break;
		}
	}
	if (rc < 0 || !have_id || !have_name || nwls == 0)
		goto fail;

	env = environ_create();
	if (have_env && rld_read_environ(&env_rd, env) != 0) {
		environ_free(env);
		goto fail;
	}
	oo = options_create(global_s_options);
	if (have_opt && rld_read_options(&opt_rd, oo) != 0) {
		environ_free(env);
		options_free(oo);
		goto fail;
	}

	next_session_id = id;
	s = session_create(NULL, name, cwd != NULL ? cwd : "/", env, oo, NULL);
	s->flags = sflags;
	if (have_ctime)
		s->creation_time = ctime_tv;
	if (have_atime)
		s->activity_time = atime_tv;
	if (have_latime)
		s->last_attached_time = latime_tv;

	for (i = 0; i < nwls; i++) {
		w = window_find_by_id(wls[i].wid);
		if (w == NULL)
			continue;
		cause = NULL;
		wl = session_attach(s, w, wls[i].idx, &cause);
		free(cause);
		if (wl != NULL)
			wl->flags = wls[i].flags & WINLINK_ALERTFLAGS;
	}
	if (have_curw && (wl = winlink_find_by_index(&s->windows,
	    curw_idx)) != NULL)
		s->curw = wl;
	else
		s->curw = RB_MIN(winlinks, &s->windows);

	if (have_lastw) {
		int32_t	*lidxs = NULL;
		size_t	 nlidxs = 0;

		while (lastw_rd.off < lastw_rd.len) {
			if (rld_get_i32(&lastw_rd, &lidx) != 0)
				break;
			lidxs = xreallocarray(lidxs, nlidxs + 1, sizeof *lidxs);
			lidxs[nlidxs++] = lidx;
		}
		for (i = nlidxs; i > 0; i--) {
			wl = winlink_find_by_index(&s->windows, lidxs[i - 1]);
			if (wl != NULL)
				winlink_stack_push(&s->lastw, wl);
		}
		free(lidxs);
	}
	status_update_cache(s);

	free(wls);
	free(name);
	free(cwd);
	return (0);

fail:
	free(wls);
	free(name);
	free(cwd);
	return (-1);
}

int
server_reload_restore(int fd, struct server_reload_meta *meta, char **cause)
{
	u_char		 *buf = NULL;
	size_t		  len = 0, nwins = 0, i;
	struct rld_rd	  rd, sub;
	uint16_t	  tag;
	int		  rc, have_server = 0;
	u_int		  next_sid = 0, next_wid = 0, next_pid = 0;
	struct window	**wins = NULL, *w;

	memset(meta, 0, sizeof *meta);
	meta->server_fd = -1;

	if (rld_read_all_fd(fd, &buf, &len, cause) != 0) {
		close(fd);
		return (-1);
	}
	close(fd);

	rd.data = buf;
	rd.len = len;
	rd.off = 0;
	if (rld_check_header(&rd, cause) != 0) {
		free(buf);
		return (-1);
	}

	while ((rc = rld_next_tlv(&rd, &tag, &sub)) > 0) {
		switch (tag) {
		case RLD_TAG_SERVER:
			if (rld_restore_server(&sub, meta, &next_sid,
			    &next_wid, &next_pid) != 0) {
				*cause = xstrdup("restore server failed");
				goto fail;
			}
			have_server = 1;
			break;
		case RLD_TAG_GLOBAL_ENVIRON:
			if (rld_read_environ(&sub, global_environ) != 0) {
				*cause = xstrdup(
				    "restore global environ failed");
				goto fail;
			}
			break;
		case RLD_TAG_GLOBAL_OPTIONS:
			if (rld_read_options(&sub, global_options) != 0) {
				*cause = xstrdup(
				    "restore global options failed");
				goto fail;
			}
			break;
		case RLD_TAG_GLOBAL_S_OPTIONS:
			if (rld_read_options(&sub, global_s_options) != 0) {
				*cause = xstrdup(
				    "restore global s options failed");
				goto fail;
			}
			break;
		case RLD_TAG_GLOBAL_W_OPTIONS:
			if (rld_read_options(&sub, global_w_options) != 0) {
				*cause = xstrdup(
				    "restore global w options failed");
				goto fail;
			}
			break;
		case RLD_TAG_PASTE_BUFFER:
			if (rld_restore_paste_buffer(&sub) != 0) {
				*cause = xstrdup("restore paste buffer failed");
				goto fail;
			}
			break;
		case RLD_TAG_WINDOW:
			w = NULL;
			if (rld_restore_window(&sub, &w, cause) != 0) {
				if (*cause == NULL)
					*cause = xstrdup(
					    "restore window failed");
				goto fail;
			}
			if (w != NULL) {
				wins = xreallocarray(wins, nwins + 1,
				    sizeof *wins);
				wins[nwins++] = w;
			}
			break;
		case RLD_TAG_SESSION:
			if (rld_restore_session(&sub) != 0) {
				*cause = xstrdup("restore session failed");
				goto fail;
			}
			break;
		}
	}
	if (rc < 0 || !have_server || meta->server_fd < 0) {
		if (*cause == NULL)
			*cause = xstrdup("incomplete reload snapshot");
		goto fail;
	}

	for (i = 0; i < nwins; i++)
		window_remove_ref(wins[i], __func__);
	free(wins);

	next_session_id = next_sid;
	window_set_next_ids(next_wid, next_pid);
	setblocking(meta->server_fd, 0);

	free(buf);
	return (0);

fail:
	for (i = 0; i < nwins; i++)
		window_remove_ref(wins[i], __func__);
	free(wins);
	if (*cause == NULL)
		*cause = xstrdup("failed to parse reload snapshot");
	free(buf);
	return (-1);
}
