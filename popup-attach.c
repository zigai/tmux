#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

/*
 * A borrowed pane is shown as the modal pane of another window while an empty
 * placeholder holds its place, so the home window keeps its layout. Destroying
 * either pane kills the other.
 */

static const char *popup_attach_options[] = {
	"pane-active-border-style",
	"pane-border-format",
	"pane-border-lines",
	"pane-border-status",
	"pane-border-style",
	"window-active-style",
	"window-style"
};

#define POPUP_ATTACH_FLAGS (PANE_CAPTUREALLKEYS|PANE_CLOSEONCANCEL| \
    PANE_CLOSEONCLICK|PANE_FLOATOVERZOOM)

struct popup_attach_option {
	int		 set;
	long long	 number;
	char		*string;
};

struct popup_attach {
	struct window_pane		*wp;
	struct window_pane		*placeholder;

	int				 flags;
	struct popup_attach_option	 options[nitems(popup_attach_options)];
};

static void
popup_attach_save(struct popup_attach *pa)
{
	struct window_pane		*wp = pa->wp;
	struct popup_attach_option	*pao;
	struct options_entry		*o;
	const char			*name;
	u_int				 i;

	pa->flags = wp->flags & POPUP_ATTACH_FLAGS;
	for (i = 0; i < nitems(popup_attach_options); i++) {
		name = popup_attach_options[i];
		if ((o = options_get_only(wp->options, name)) == NULL)
			continue;
		pao = &pa->options[i];
		pao->set = 1;
		if (options_is_string(o))
			pao->string = xstrdup(options_get_string(wp->options,
			    name));
		else
			pao->number = options_get_number(wp->options, name);
	}
}

static void
popup_attach_restore(struct popup_attach *pa)
{
	struct window_pane		*wp = pa->wp;
	struct popup_attach_option	*pao;
	struct options_entry		*o;
	const char			*name;
	u_int				 i;

	wp->flags &= ~POPUP_ATTACH_FLAGS;
	wp->flags |= pa->flags;
	for (i = 0; i < nitems(popup_attach_options); i++) {
		name = popup_attach_options[i];
		pao = &pa->options[i];
		if (pao->string != NULL)
			options_set_string(wp->options, name, 0, "%s",
			    pao->string);
		else if (pao->set)
			options_set_number(wp->options, name, pao->number);
		else if ((o = options_get_only(wp->options, name)) != NULL)
			options_remove_or_default(o, NULL, NULL);
	}
}

static void
popup_attach_free(struct popup_attach *pa)
{
	u_int	i;

	for (i = 0; i < nitems(popup_attach_options); i++)
		free(pa->options[i].string);
	free(pa);
}

static int
popup_attach_has_home(struct popup_attach *pa)
{
	struct window_pane	*ph = pa->placeholder;

	return (ph != NULL && !TAILQ_EMPTY(&ph->window->winlinks));
}

static void
popup_attach_kill_callback(__unused int fd, __unused short events, void *arg)
{
	struct window_pane	*wp = arg;

	if ((~wp->flags & PANE_DESTROYED) &&
	    !TAILQ_EMPTY(&wp->window->winlinks) &&
	    (wp->popup_attach == NULL || wp->popup_attach->placeholder == NULL))
		server_kill_pane(wp);
	window_pane_remove_ref(wp, __func__);
}

/*
 * The pane may be destroyed from inside a loop over panes or windows, so kill
 * its partner from the event loop instead.
 */
static void
popup_attach_kill_later(struct window_pane *wp)
{
	window_pane_add_ref(wp, __func__);
	event_once(-1, EV_TIMEOUT, popup_attach_kill_callback, wp, NULL);
}

/* Put wp, which is in no window, in the place of old. */
static void
popup_attach_swap(struct window_pane *old, struct window_pane *wp)
{
	struct window		*w = old->window;
	struct layout_cell	*lc = old->layout_cell;

	wp->window = w;
	options_set_parent(wp->options, w->options);
	wp->flags |= (PANE_REDRAW|PANE_STYLECHANGED|PANE_THEMECHANGED);
	wp->active_point = old->active_point;

	TAILQ_INSERT_AFTER(&w->panes, old, wp, entry);
	TAILQ_INSERT_AFTER(&w->z_index, old, wp, zentry);
	if (old->flags & PANE_VISITED) {
		TAILQ_INSERT_AFTER(&w->last_panes, old, wp, sentry);
		wp->flags |= PANE_VISITED;
	}
	if (w->active == old)
		w->active = wp;

	server_client_remove_pane(old);
	old->layout_cell = NULL;
	layout_assign_pane(lc, wp, 0);
	colour_palette_from_option(&wp->palette, wp->options);
	redraw_invalidate_scene(w);
}

/* Take a pane out of a window, leaving the window untouched otherwise. */
static void
popup_attach_unlink(struct window *w, struct window_pane *wp)
{
	window_lost_pane(w, wp);
	TAILQ_REMOVE(&w->panes, wp, entry);
	TAILQ_REMOVE(&w->z_index, wp, zentry);
}

static void
popup_attach_redraw(struct window *w)
{
	server_redraw_window(w);
	server_status_window(w);
}

static void
popup_attach_park1(struct window_pane *wp, int closing)
{
	struct popup_attach	*pa = wp->popup_attach;
	struct window_pane	*ph = pa->placeholder;
	struct window		*w = wp->window, *home_w = ph->window;
	int			 over_zoom, unzoomed = 0;
	int			 active = (wp == w->active);

	over_zoom = window_pane_is_over_zoom(wp) &&
	    window_count_panes(w, 1) > 2;
	if (!over_zoom) {
		unzoomed = window_push_zoom(w, 0,
		    wp->flags & PANE_FLOATOVERZOOM);
	}
	if (!closing && !unzoomed)
		window_redraw_removed_floating_pane(wp);
	server_client_remove_pane(wp);
	layout_close_pane(wp);
	popup_attach_unlink(w, wp);
	if (!TAILQ_EMPTY(&w->panes)) {
		if (over_zoom) {
			if (!window_pane_is_visible(w->active)) {
				window_unzoom(w, 1);
				window_zoom(w->active);
				unzoomed = 1;
			}
		} else
			window_pop_zoom(w);
	}

	popup_attach_restore(pa);
	wp->popup_attach = ph->popup_attach = NULL;
	popup_attach_free(pa);

	window_push_zoom(home_w, 0, 1);
	popup_attach_swap(ph, wp);
	window_remove_pane(home_w, ph);
	window_pop_zoom(home_w);
	window_pane_update_focus(wp);
	events_fire_window("window-layout-changed", home_w);
	popup_attach_redraw(home_w);

	if (closing)
		return;
	if (TAILQ_EMPTY(&w->panes)) {
		server_kill_window(w, 1);
		recalculate_sizes();
	} else if (unzoomed)
		popup_attach_redraw(w);
	else if (active && w->active != NULL)
		window_redraw_active_style(w->active);
}

/* Return the borrowed pane if wp is a placeholder, otherwise wp. */
struct window_pane *
popup_attach_resolve(struct window_pane *wp)
{
	if (wp->popup_attach != NULL)
		return (wp->popup_attach->wp);
	return (wp);
}

/* Is this pane borrowed from another window? */
int
popup_attach_is_borrowed(struct window_pane *wp)
{
	return (wp->popup_attach != NULL && wp->popup_attach->wp == wp);
}

/* Borrow a pane from its home window and make it the modal pane of w. */
int
popup_attach_pane(struct window_pane *wp, struct window *w,
    struct window_pane *over, struct layout_geometry *lg, int flags,
    char **cause)
{
	struct popup_attach	*pa = wp->popup_attach;
	struct window		*home_w;
	struct window_pane	*ph;
	struct layout_cell	*lc;

	if (w->modal != NULL) {
		*cause = xstrdup("window already has a modal pane");
		return (-1);
	}
	if (pa != NULL) {
		if (!popup_attach_has_home(pa)) {
			*cause = xstrdup("pane is closing");
			return (-1);
		}
		home_w = pa->placeholder->window;
	} else {
		if (wp == wp->window->modal) {
			*cause = xstrdup("pane is modal");
			return (-1);
		}
		home_w = wp->window;
	}
	if (home_w == w) {
		*cause = xstrdup("pane is in the target window");
		return (-1);
	}
	if (pa != NULL)
		popup_attach_park1(wp, 0);

	pa = xcalloc(1, sizeof *pa);
	pa->wp = wp;
	popup_attach_save(pa);

	window_push_zoom(home_w, 0, 1);
	ph = window_add_pane(home_w, wp, 0, 0);
	TAILQ_REMOVE(&home_w->panes, ph, entry);
	TAILQ_REMOVE(&home_w->z_index, ph, zentry);
	ph->flags |= PANE_EMPTY;
	ph->base.mode &= ~MODE_CURSOR;
	ph->shell = xstrdup(wp->shell);
	if (wp->cwd != NULL)
		ph->cwd = xstrdup(wp->cwd);
	popup_attach_swap(wp, ph);
	popup_attach_unlink(home_w, wp);
	window_pop_zoom(home_w);
	ph->popup_attach = wp->popup_attach = pa;
	pa->placeholder = ph;

	lc = layout_floating_pane(w, over, lg);
	wp->window = w;
	options_set_parent(wp->options, w->options);
	wp->flags &= ~POPUP_ATTACH_FLAGS;
	wp->flags |= (PANE_FLOATOVERZOOM|flags);
	wp->flags |= (PANE_STYLECHANGED|PANE_THEMECHANGED);
	TAILQ_INSERT_TAIL(&w->panes, wp, entry);
	TAILQ_INSERT_HEAD(&w->z_index, wp, zentry);
	layout_assign_pane(lc, wp, 0);
	if (w->flags & WINDOW_ZOOMED)
		layout_save_floating_pane(wp, over);
	colour_palette_from_option(&wp->palette, wp->options);
	w->modal_last = w->active;
	w->modal = wp;
	window_redraw_active_switch(w, wp);
	window_set_active_pane(w, wp, 1);
	redraw_invalidate_scene(w);

	events_fire_window("window-layout-changed", home_w);
	events_fire_window("window-layout-changed", w);
	popup_attach_redraw(home_w);
	window_redraw_new_floating_pane(wp);
	return (0);
}

/* Put a borrowed pane back in its home window, or kill it if that is gone. */
void
popup_attach_park(struct window_pane *wp)
{
	if (popup_attach_has_home(wp->popup_attach))
		popup_attach_park1(wp, 0);
	else
		server_kill_pane(wp);
}

/* Close a modal pane: park it if borrowed, otherwise kill it. */
void
popup_attach_close(struct window_pane *wp)
{
	if (popup_attach_is_borrowed(wp))
		popup_attach_park(wp);
	else
		server_kill_pane(wp);
}

/* A window is about to be destroyed, so send a borrowed pane home first. */
void
popup_attach_window_closed(struct window *w)
{
	struct window_pane	*wp = w->modal;

	if (wp == NULL || !popup_attach_is_borrowed(wp))
		return;
	if (popup_attach_has_home(wp->popup_attach) &&
	    wp->popup_attach->placeholder->window != w)
		popup_attach_park1(wp, 1);
}

/* A borrowed pane or placeholder is being destroyed, so kill its partner. */
void
popup_attach_pane_destroyed(struct window_pane *wp)
{
	struct popup_attach	*pa = wp->popup_attach;

	if (pa == NULL)
		return;
	wp->popup_attach = NULL;

	if (wp == pa->placeholder) {
		pa->placeholder = NULL;
		popup_attach_kill_later(pa->wp);
		return;
	}
	if (pa->placeholder != NULL) {
		pa->placeholder->popup_attach = NULL;
		popup_attach_kill_later(pa->placeholder);
	}
	popup_attach_free(pa);
}
