/* $OpenBSD$ */

/*
 * Copyright (c) 2026 Noam Stolero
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
#include <string.h>

#include "tmux.h"

/*
 * Scroll layout: the panes of a window form columns on a strip which may be
 * wider than any client. Each column keeps its own width and the window is as
 * wide as the strip. Every client looks at the strip through its own
 * horizontal offset, which follows the active pane.
 *
 * The columns are the tiled children of the layout root if it is a
 * left-right node, otherwise the root itself is the only column. The width
 * the window would have without the scroll layout (from the clients and
 * window-size) is kept as the view width and percentages are of that width.
 */

/* Time between animation frames in milliseconds. */
#define LAYOUT_SCROLL_FRAME 16

/* Most width presets used. */
#define LAYOUT_SCROLL_PRESETS 16

/* Get the layout root, including the saved root while zoomed. */
static struct layout_cell *
layout_scroll_root(struct window *w)
{
	if (w->saved_layout_root != NULL)
		return (w->saved_layout_root);
	return (w->layout_root);
}

/* Is the scroll layout in use for this window? */
int
layout_scroll_active(struct window *w)
{
	struct layout_cell	*root;

	if (!options_get_number(w->options, "scroll-layout"))
		return (0);
	root = layout_scroll_root(w);
	if (root == NULL || (root->flags & LAYOUT_CELL_FLOATING))
		return (0);
	return (1);
}

/* Width of the strip of columns. */
u_int
layout_scroll_width(struct window *w)
{
	return (layout_scroll_root(w)->g.sx);
}

/* Width percentages and new floating panes are relative to. */
u_int
layout_scroll_view_width(struct window *w)
{
	if (layout_scroll_active(w) && w->scroll_vsx != 0)
		return (w->scroll_vsx);
	return (w->sx);
}

/* Offset of a client's view if it is showing this window. */
u_int
layout_scroll_client_offset(struct client *c, struct window *w)
{
	if (c == NULL ||
	    (~c->flags & CLIENT_TERMINAL) ||
	    c->session == NULL ||
	    c->session->curw == NULL ||
	    c->session->curw->window != w)
		return (0);
	return (c->tty.oox);
}

/*
 * Resize the window to the strip once the layout is complete. This is
 * deferred because a new column has no pane until the split is finished.
 */
void
layout_scroll_fit(struct window *w)
{
	if (!layout_scroll_active(w))
		return;
	if (~w->flags & WINDOW_RESIZE) {
		if (layout_scroll_width(w) == w->sx)
			return;
		w->new_sy = w->sy;
		w->new_xpixel = w->xpixel;
		w->new_ypixel = w->ypixel;
		w->flags |= WINDOW_RESIZE;
	}
	w->new_sx = layout_scroll_width(w);
}

/* Is this cell a column of the strip? */
int
layout_scroll_is_column(struct window *w, struct layout_cell *lc)
{
	struct layout_cell	*root = w->layout_root;

	if (!layout_scroll_active(w) || (w->flags & WINDOW_ZOOMED))
		return (0);
	if (lc == root)
		return (root->type != LAYOUT_LEFTRIGHT);
	if (lc->parent != root || root->type != LAYOUT_LEFTRIGHT)
		return (0);
	return (layout_cell_is_tiled(lc) || layout_cell_has_tiled_child(lc));
}

/* Find the column containing a tiled cell. */
struct layout_cell *
layout_scroll_column(struct window *w, struct layout_cell *lc)
{
	struct layout_cell	*root = w->layout_root;

	if (root->type != LAYOUT_LEFTRIGHT)
		return (root);
	while (lc != NULL && lc->parent != root)
		lc = lc->parent;
	return (lc);
}

/* Is this a tiled column (not a node holding only floating panes)? */
static int
layout_scroll_tiled(struct layout_cell *lc)
{
	return (layout_cell_is_tiled(lc) || layout_cell_has_tiled_child(lc));
}

/*
 * Convert a width to cells. A percentage of the view width allows for the
 * borders, so that n columns of 100/n% fill the view exactly.
 */
static int
layout_scroll_parse_width(const char *s, u_int vsx, u_int *width)
{
	char	*end;
	double	 value, cells;

	/* Written so that NaN fails both checks. */
	value = strtod(s, &end);
	if (end == s || !(value > 0))
		return (-1);
	if (*end == '%') {
		end++;
		cells = (vsx + 1) * value / 100 + 1e-6;
		if (cells < 2)
			cells = 2;
		cells -= 1;
	} else
		cells = value;
	while (*end == ' ')
		end++;
	if (*end != '\0' || !(cells <= WINDOW_MAXIMUM))
		return (-1);
	*width = cells;
	return (0);
}

/* Parse the width presets option. */
static u_int
layout_scroll_presets(struct window *w, u_int *widths)
{
	char		*copy, *next, *s;
	u_int		 n = 0, vsx = layout_scroll_view_width(w);

	copy = next = xstrdup(options_get_string(w->options,
	    "scroll-layout-widths"));
	while ((s = strsep(&next, ", ")) != NULL) {
		if (*s == '\0')
			continue;
		if (n == LAYOUT_SCROLL_PRESETS)
			break;
		if (layout_scroll_parse_width(s, vsx, &widths[n]) == 0)
			n++;
	}
	free(copy);
	return (n);
}

/* Width of a new column. */
static u_int
layout_scroll_default_width(struct window *w)
{
	u_int	width;

	if (layout_scroll_parse_width(options_get_string(w->options,
	    "scroll-layout-default-width"), layout_scroll_view_width(w),
	    &width) != 0)
		width = layout_scroll_view_width(w);
	return (width);
}

/*
 * Add a new column next to the pane's column, or at the start or end of the
 * strip with SPAWN_FULLSIZE. The strip grows by the new column. Like
 * layout_split_pane, this must be followed by layout_assign_pane.
 */
struct layout_cell *
layout_scroll_split(struct window_pane *wp, int size, int flags)
{
	struct window		*w = wp->window;
	struct layout_cell	*root = w->layout_root, *col, *lcnew;
	u_int			 width, min;

	if (size < 0)
		width = layout_scroll_default_width(w);
	else
		width = size;
	if (width < PANE_MINIMUM)
		width = PANE_MINIMUM;
	if (root->g.sx + 1 + width > WINDOW_MAXIMUM)
		return (NULL);

	if (flags & SPAWN_FULLSIZE)
		col = NULL;
	else
		col = layout_scroll_column(w, wp->layout_cell);
	if (root->type != LAYOUT_LEFTRIGHT)
		root = layout_replace_with_node(w, root, LAYOUT_LEFTRIGHT);

	lcnew = layout_create_cell(root);
	if (col == NULL) {
		if (flags & SPAWN_BEFORE)
			TAILQ_INSERT_HEAD(&root->cells, lcnew, entry);
		else
			TAILQ_INSERT_TAIL(&root->cells, lcnew, entry);
	} else if (flags & SPAWN_BEFORE)
		TAILQ_INSERT_BEFORE(col, lcnew, entry);
	else
		TAILQ_INSERT_AFTER(&root->cells, col, lcnew, entry);

	min = layout_cell_tree_minimum(w, lcnew, root, LAYOUT_LEFTRIGHT);
	if (width < min)
		width = min;
	layout_set_size(lcnew, width, root->g.sy, 0, 0);
	root->g.sx += width + 1;
	layout_fix_offsets(w);
	layout_scroll_fit(w);

	return (lcnew);
}

/*
 * Put a cell which is becoming tiled again back as a column of the default
 * width, growing the strip. Returns 0 if the cell is not going to be a column.
 */
int
layout_scroll_insert_column(struct window *w, struct layout_cell *lc)
{
	struct layout_cell	*root = w->layout_root;
	u_int			 width, min;

	if (!layout_scroll_active(w) ||
	    (w->flags & WINDOW_ZOOMED) ||
	    lc->parent != root ||
	    root->type != LAYOUT_LEFTRIGHT)
		return (0);

	width = layout_scroll_default_width(w);
	min = layout_cell_tree_minimum(w, lc, root, LAYOUT_LEFTRIGHT);
	if (width < min)
		width = min;
	if (root->g.sx + 1 + width > WINDOW_MAXIMUM)
		width = WINDOW_MAXIMUM - root->g.sx - 1;
	layout_set_size(lc, width, root->g.sy, 0, 0);
	root->g.sx += width + 1;
	layout_scroll_fit(w);
	return (1);
}

/*
 * Set the width of a column. Only the column and the strip change, the other
 * columns keep their widths.
 */
int
layout_scroll_set_width(struct window *w, struct layout_cell *col,
    u_int width)
{
	struct layout_cell	*root = w->layout_root;
	u_int			 min, others;
	int			 change;

	min = layout_cell_tree_minimum(w, col, root, LAYOUT_LEFTRIGHT);
	if (width < min)
		width = min;
	others = (col == root) ? 0 : root->g.sx - col->g.sx;
	if (others + width > WINDOW_MAXIMUM)
		width = WINDOW_MAXIMUM - others;

	change = (int)width - (int)col->g.sx;
	if (change == 0)
		return (0);
	layout_resize_adjust(w, col, LAYOUT_LEFTRIGHT, change);
	if (col != root)
		root->g.sx += change;

	layout_fix_offsets(w);
	layout_fix_panes(w, NULL);
	layout_scroll_fit(w);
	return (1);
}

/* Grow or shrink a column. */
void
layout_scroll_resize_column(struct window *w, struct layout_cell *col,
    int change)
{
	if (change < 0 && (u_int)-change >= col->g.sx)
		layout_scroll_set_width(w, col, 0);
	else
		layout_scroll_set_width(w, col, col->g.sx + change);
}

/*
 * Set a column to the next (or previous) width preset: the first one wider
 * (or the last one narrower) than the column, wrapping around.
 */
int
layout_scroll_cycle_width(struct window *w, struct layout_cell *col,
    int next)
{
	u_int	widths[LAYOUT_SCROLL_PRESETS], n, i, width;

	n = layout_scroll_presets(w, widths);
	if (n == 0)
		return (-1);
	if (next) {
		width = widths[0];
		for (i = 0; i < n; i++) {
			if (widths[i] > col->g.sx) {
				width = widths[i];
				break;
			}
		}
	} else {
		width = widths[n - 1];
		for (i = n; i > 0; i--) {
			if (widths[i - 1] < col->g.sx) {
				width = widths[i - 1];
				break;
			}
		}
	}
	return (layout_scroll_set_width(w, col, width));
}

/* Find the next tiled column to the left or right. */
static struct layout_cell *
layout_scroll_next_column(struct layout_cell *col, int right)
{
	do {
		if (right)
			col = TAILQ_NEXT(col, entry);
		else
			col = TAILQ_PREV(col, layout_cells, entry);
	} while (col != NULL && !layout_scroll_tiled(col));
	return (col);
}

/* Swap a column with its neighbour to the left or right. */
int
layout_scroll_move_column(struct window *w, struct layout_cell *col,
    int right)
{
	struct layout_cell	*root = w->layout_root, *other;

	if (col == root)
		return (0);
	other = layout_scroll_next_column(col, right);
	if (other == NULL)
		return (0);

	TAILQ_REMOVE(&root->cells, col, entry);
	if (right)
		TAILQ_INSERT_AFTER(&root->cells, other, col, entry);
	else
		TAILQ_INSERT_BEFORE(other, col, entry);

	layout_fix_offsets(w);
	layout_fix_panes(w, NULL);
	return (1);
}

/*
 * Find the pane to focus in the column to the left or right: the most
 * recently active pane in that column.
 */
struct window_pane *
layout_scroll_neighbour_pane(struct window *w, struct window_pane *wp,
    int right)
{
	struct layout_cell	*col, *other;
	struct window_pane	*loop, *found = NULL;

	if (wp->layout_cell == NULL || !layout_cell_is_tiled(wp->layout_cell))
		return (NULL);
	col = layout_scroll_column(w, wp->layout_cell);
	if (col == NULL || col == w->layout_root)
		return (NULL);
	other = layout_scroll_next_column(col, right);
	if (other == NULL)
		return (NULL);

	TAILQ_FOREACH(loop, &w->panes, entry) {
		if (loop->layout_cell == NULL ||
		    !layout_cell_is_tiled(loop->layout_cell) ||
		    layout_scroll_column(w, loop->layout_cell) != other)
			continue;
		if (found == NULL || loop->active_point > found->active_point)
			found = loop;
	}
	return (found);
}

/*
 * Make a zoomed pane as wide as the view rather than the whole strip. Returns
 * 1 if the pane changed.
 */
int
layout_scroll_zoom(struct window *w)
{
	struct layout_cell	*root = w->layout_root;
	u_int			 sx;

	if (!layout_scroll_active(w) || w->scroll_vsx == 0)
		return (0);
	sx = (w->scroll_vsx < w->sx) ? w->scroll_vsx : w->sx;
	if (root->g.sx == sx)
		return (0);
	layout_set_size(root, sx, root->g.sy, 0, 0);
	layout_fix_panes(w, NULL);
	return (1);
}

/*
 * Get the part of the window which should be visible: the active pane's
 * column, or the pane itself if it is floating.
 */
static void
layout_scroll_active_bounds(struct window *w, u_int *x, u_int *sx)
{
	struct window_pane	*wp = w->active;
	struct layout_cell	*lc;

	*x = *sx = 0;
	if (wp == NULL || wp->layout_cell == NULL)
		return;
	lc = wp->layout_cell;
	if (!layout_cell_is_tiled(lc)) {
		/* A floating pane may hang off the left edge. */
		if (wp->xoff >= 0) {
			*x = wp->xoff;
			*sx = wp->sx;
		} else if ((u_int)-wp->xoff < wp->sx)
			*sx = wp->sx + wp->xoff;
		return;
	}
	lc = layout_scroll_column(w, lc);
	if (lc == NULL)
		lc = w->layout_root;
	*x = lc->g.xoff;
	*sx = lc->g.sx;
}

/*
 * Work out a client's horizontal offset for a window with a view sx wide.
 * The offset stays put until the active pane, its column, the strip or the
 * view changes; then it moves as little as possible to show the whole
 * column, or centres it.
 */
u_int
layout_scroll_offset(struct client *c, struct window *w, u_int sx)
{
	struct client_scroll	*cs = &c->scroll;
	u_int			 x, csx, ox, max, centre, pane;

	max = (w->sx > sx) ? w->sx - sx : 0;
	ox = (cs->window == w) ? cs->ox : 0;
	if (c->pan_window == w)
		ox = c->pan_ox;

	/* Do not move the view under a mouse drag. */
	if (c->tty.mouse_drag_update != NULL && cs->window == w) {
		if (ox > max)
			ox = max;
		return (ox);
	}

	layout_scroll_active_bounds(w, &x, &csx);
	pane = (w->active != NULL) ? w->active->id : 0;
	if (cs->centre ||
	    cs->window != w ||
	    cs->pane != pane ||
	    cs->cx != x ||
	    cs->csx != csx ||
	    cs->sx != sx ||
	    cs->wsx != w->sx) {
		if (cs->centre ||
		    options_get_number(w->options, "scroll-layout-centre")) {
			centre = x + csx / 2;
			ox = (centre > sx / 2) ? centre - sx / 2 : 0;
		} else if (csx >= sx || x < ox)
			ox = x;
		else if (x + csx > ox + sx)
			ox = x + csx - sx;
	}
	if (ox > max)
		ox = max;

	cs->window = w;
	cs->ox = ox;
	cs->pane = pane;
	cs->cx = x;
	cs->csx = csx;
	cs->sx = sx;
	cs->wsx = w->sx;
	cs->centre = 0;
	if (c->pan_window == w)
		c->pan_ox = ox;
	return (ox);
}

/* Stop animating a client's view. */
void
layout_scroll_stop(struct client *c)
{
	if (event_initialized(&c->scroll.timer))
		evtimer_del(&c->scroll.timer);
}

/* Move the view one animation frame. */
static void
layout_scroll_timer(__unused int fd, __unused short events, void *data)
{
	struct client		*c = data;
	struct client_scroll	*cs = &c->scroll;
	struct window		*w;
	struct timeval		 tv = { .tv_usec = LAYOUT_SCROLL_FRAME * 1000 };
	uint64_t		 elapsed;
	u_int			 ms, ox, distance, step;
	double			 t;

	if ((~c->flags & CLIENT_TERMINAL) ||
	    c->session == NULL ||
	    c->session->curw == NULL)
		return;
	w = c->session->curw->window;
	if (w != cs->anim_window)
		return;

	ms = options_get_number(w->options, "scroll-layout-animate");
	elapsed = get_timer() - cs->start;
	if (ms == 0 || elapsed >= ms)
		ox = cs->to;
	else {
		/* Ease out: fast at first, slowing into the target. */
		t = (double)elapsed / ms;
		t = 1 - (1 - t) * (1 - t);
		distance = (cs->from < cs->to) ? cs->to - cs->from :
		    cs->from - cs->to;
		step = distance * t;
		if (cs->from < cs->to)
			ox = cs->from + step;
		else
			ox = cs->from - step;
	}

	if (ox != c->tty.oox) {
		log_debug("%s: %s offset %u (%u -> %u) at %llu ms", __func__,
		    c->name, ox, cs->from, cs->to, (unsigned long long)elapsed);
		c->tty.oox = ox;
		c->flags |= CLIENT_REDRAWWINDOW;
	}
	if (ox == cs->to) {
		c->flags |= CLIENT_REDRAWSTATUS;
		return;
	}
	evtimer_add(&cs->timer, &tv);
}

/*
 * Return the offset to draw at now for a new target offset, starting an
 * animation towards the target if the option is set.
 */
u_int
layout_scroll_animate(struct client *c, u_int target, u_int sx)
{
	struct client_scroll	*cs = &c->scroll;
	struct window		*w = c->session->curw->window;
	struct timeval		 tv = { .tv_usec = LAYOUT_SCROLL_FRAME * 1000 };
	u_int			 ms = 0;
	int			 running;

	running = event_initialized(&cs->timer) &&
	    evtimer_pending(&cs->timer, NULL);
	if (layout_scroll_active(w))
		ms = options_get_number(w->options, "scroll-layout-animate");
	if (ms == 0 || cs->anim_window != w || sx != c->tty.osx) {
		layout_scroll_stop(c);
		cs->anim_window = w;
		return (target);
	}
	if (running && cs->to == target)
		return (c->tty.oox);
	if (c->tty.oox == target) {
		layout_scroll_stop(c);
		return (target);
	}

	cs->from = c->tty.oox;
	cs->to = target;
	cs->start = get_timer();
	if (!event_initialized(&cs->timer))
		evtimer_set(&cs->timer, layout_scroll_timer, c);
	evtimer_del(&cs->timer);
	evtimer_add(&cs->timer, &tv);
	log_debug("%s: %s from %u to %u over %u ms", __func__, c->name,
	    cs->from, cs->to, ms);
	return (c->tty.oox);
}

/* Centre the active column in a client's view once. */
void
layout_scroll_centre(struct client *c)
{
	c->scroll.centre = 1;
	tty_update_client_offset(c);
}

/* Count the columns not fully visible to the left and right of a client. */
void
layout_scroll_hidden(struct client *c, u_int *left, u_int *right)
{
	struct window		*w;
	struct layout_cell	*root, *lc;
	u_int			 ox, oy, sx, sy;

	*left = *right = 0;
	if ((~c->flags & CLIENT_TERMINAL) ||
	    c->session == NULL ||
	    c->session->curw == NULL)
		return;
	w = c->session->curw->window;
	if (!layout_scroll_active(w))
		return;
	tty_window_offset(&c->tty, &ox, &oy, &sx, &sy);

	root = w->layout_root;
	if (root->type != LAYOUT_LEFTRIGHT) {
		if (root->g.xoff < (int)ox)
			(*left)++;
		else if (root->g.xoff + root->g.sx > ox + sx)
			(*right)++;
		return;
	}
	TAILQ_FOREACH(lc, &root->cells, entry) {
		if (!layout_scroll_tiled(lc))
			continue;
		if (lc->g.xoff < (int)ox)
			(*left)++;
		else if (lc->g.xoff + lc->g.sx > ox + sx)
			(*right)++;
	}
}
