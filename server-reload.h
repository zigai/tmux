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

#ifndef SERVER_RELOAD_H
#define SERVER_RELOAD_H

struct server_reload_meta {
	int		 server_fd;
	dev_t		 socket_dev;
	ino_t		 socket_ino;
	int		 created_socket;
	uint64_t	 client_flags;
};

void		 server_reload_set_binary(const char *);
const char	*server_reload_get_binary(void);
int		 server_reload_pending(void);
int		 server_reload_inhibit_unattached(void);
void		 server_reload_start_grace(void);
int		 server_reload_schedule(const char *,
    const struct server_reload_meta *, char **);
void		 server_reload_check_ready(void);
int		 server_reload_check(int);
int		 server_reload_restore(int, struct server_reload_meta *,
    char **);

#endif /* SERVER_RELOAD_H */
