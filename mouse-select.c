/* $OpenBSD$ */

/*
 * Copyright (c) 2026 zigai <ziga.ivansek@gmail.com>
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

#include <stdlib.h>

#include "tmux.h"

struct mouse_select {
	int			 pending;
	int			 dropped;
	int			 second_click;
	u_int			 pane;
	key_code		 key;
	struct mouse_event	 m;
};

static int
mouse_select_can_hold(struct client *c, struct window_pane *wp,
    struct mouse_event *m)
{
	if (m->ignore || !window_pane_is_visible(wp))
		return (0);
	if (!mouse_select_active(wp))
		return (0);

	/*
	 * If the mouse option is off or the pane takes mouse keys before key
	 * bindings are checked, no binding can act on a held click and it would
	 * be lost.
	 */
	if (c->session == NULL ||
	    !options_get_number(c->session->options, "mouse"))
		return (0);
	if ((wp->flags & PANE_CAPTUREALLKEYS) && wp->wait_item != NULL)
		return (0);
	return (1);
}

static void
mouse_select_hold(struct client *c, struct window_pane *wp, key_code key,
    struct mouse_event *m)
{
	struct mouse_select	*ms = c->mouse_select;

	if (ms == NULL)
		ms = c->mouse_select = xcalloc(1, sizeof *ms);
	ms->pending = 1;
	ms->dropped = 0;
	ms->second_click = KEYC_IS_TYPE(key, KEYC_TYPE_SECONDCLICK);
	ms->pane = wp->id;
	ms->key = key;
	ms->m = *m;
}

static int
mouse_select_replay(struct mouse_select *ms, struct window_pane *wp)
{
	if (ms->pane != wp->id || !window_pane_is_visible(wp))
		return (0);
	if (!TAILQ_EMPTY(&wp->modes))
		return (0);
	if ((wp->screen->mode & ALL_MOUSE_MODES) == 0)
		return (0);
	input_key_pane(wp, ms->key, &ms->m, NULL);
	return (1);
}

int
mouse_select_active(struct window_pane *wp)
{
	if (wp == NULL || wp->window == NULL)
		return (0);
	if (wp == wp->window->modal)
		return (0);
	if (!TAILQ_EMPTY(&wp->modes))
		return (0);
	if ((wp->screen->mode & ALL_MOUSE_MODES) == 0)
		return (0);

	switch (options_get_number(wp->options, "mouse-selection")) {
	case 1: /* alternate */
		return (wp->base.saved_grid != NULL);
	case 2: /* on */
		return (1);
	}
	return (0);
}

/* Returns 1 if the key must not be forwarded to the pane. */
int
mouse_select_handle(struct client *c, struct window_pane *wp, key_code key,
    struct mouse_event *m)
{
	struct mouse_select	*ms;
	u_int			 button;

	if (c == NULL || wp == NULL || m == NULL)
		return (0);
	ms = c->mouse_select;
	if (ms == NULL && !mouse_select_active(wp))
		return (0);

	if ((key == KEYC_MOUSEDOWN1_PANE ||
	    key == KEYC_MOUSEDOWN1_RANGE ||
	    key == KEYC_SECONDCLICK1_PANE ||
	    key == KEYC_SECONDCLICK1_RANGE) &&
	    mouse_select_can_hold(c, wp, m)) {
		mouse_select_hold(c, wp, key, m);
		return (1);
	}
	if (ms == NULL)
		return (0);

	/* Send any held press first so the pane sees presses in order. */
	button = ((key & KEYC_MASK_KEY) >> KEYC_MOUSE_BUTTON_SHIFT) & 0xff;
	if (button != 1) {
		if (ms->pending &&
		    (KEYC_IS_TYPE(key, KEYC_TYPE_MOUSEDOWN) ||
		     KEYC_IS_TYPE(key, KEYC_TYPE_SECONDCLICK) ||
		     KEYC_IS_TYPE(key, KEYC_TYPE_TRIPLECLICK))) {
			ms->pending = 0;
			if (!mouse_select_replay(ms, wp))
				ms->dropped = 1;
		}
		return (0);
	}

	if (KEYC_IS_TYPE(key, KEYC_TYPE_MOUSEDOWN) ||
	    KEYC_IS_TYPE(key, KEYC_TYPE_SECONDCLICK) ||
	    KEYC_IS_TYPE(key, KEYC_TYPE_TRIPLECLICK)) {
		ms->pending = ms->dropped = 0;
		return (0);
	}

	if (KEYC_IS_TYPE(key, KEYC_TYPE_MOUSEDRAG)) {
		if (ms->dropped)
			return (1);
		if (ms->pending) {
			ms->pending = 0;
			mouse_select_replay(ms, wp);
		}
		return (0);
	}

	if (KEYC_IS_TYPE(key, KEYC_TYPE_MOUSEUP)) {
		if (ms->dropped) {
			ms->dropped = 0;
			return (1);
		}
		if (ms->pending) {
			ms->pending = 0;
			if (ms->second_click) {
				/*
				 * A third press goes to a key binding, so its
				 * release must be swallowed too.
				 */
				ms->dropped = 1;
				return (1);
			}
			if (m->wp != (int)wp->id)
				return (1);
			return (!mouse_select_replay(ms, wp));
		}
		return (0);
	}

	/*
	 * If the press is still held when a drag ends, the drag went to a key
	 * binding and the pane has not seen any of it.
	 */
	if (KEYC_IS_TYPE(key, KEYC_TYPE_MOUSEDRAGEND)) {
		if (ms->dropped || ms->pending) {
			ms->pending = ms->dropped = 0;
			return (1);
		}
	}
	return (0);
}

/*
 * Drop any held press. The pane never saw it, so remember to swallow the rest
 * of the drag or the release as well. Returns 1 if a press has been withheld
 * from the pane.
 */
int
mouse_select_clear(struct client *c)
{
	struct mouse_select	*ms;

	if (c == NULL || c->mouse_select == NULL)
		return (0);
	ms = c->mouse_select;

	if (ms->pending) {
		ms->pending = 0;
		ms->dropped = 1;
	}
	return (ms->dropped);
}

void
mouse_select_cancel_pane(struct window_pane *wp)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->mouse_select != NULL && c->mouse_select->pane == wp->id)
			mouse_select_clear(c);
	}
}

void
mouse_select_free(struct client *c)
{
	free(c->mouse_select);
	c->mouse_select = NULL;
}
