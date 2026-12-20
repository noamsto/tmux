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

#include "tmux.h"

/*
 * Focus, move, centre or change the width of a column of a scroll layout.
 */

static enum cmd_retval	cmd_scroll_column_exec(struct cmd *,
			    struct cmdq_item *);

const struct cmd_entry cmd_scroll_column_entry = {
	.name = "scroll-column",
	.description = "Focus, move, centre or resize a scroll layout column.",
	.alias = NULL,

	.args = { "cLlRrt:Ww", 0, 0, NULL },
	.usage = "[-cLlRrWw] " CMD_TARGET_PANE_USAGE,

	.target = { 't', CMD_FIND_PANE, 0 },

	.flags = CMD_AFTERHOOK,
	.exec = cmd_scroll_column_exec
};

static enum cmd_retval
cmd_scroll_column_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args		*args = cmd_get_args(self);
	struct cmd_find_state	*current = cmdq_get_current(item);
	struct cmd_find_state	*target = cmdq_get_target(item);
	struct client		*tc = cmdq_get_target_client(item), *c;
	struct winlink		*wl = target->wl;
	struct window		*w = wl->window;
	struct window_pane	*wp = target->wp, *new_wp;
	struct layout_cell	*col;
	int			 changed = 0;

	if (!layout_scroll_active(w)) {
		cmdq_error(item, "scroll-layout is not on");
		return (CMD_RETURN_ERROR);
	}
	server_unzoom_window(w);
	if (wp->layout_cell == NULL || !layout_cell_is_tiled(wp->layout_cell)) {
		cmdq_error(item, "pane is not in a column");
		return (CMD_RETURN_ERROR);
	}
	col = layout_scroll_column(w, wp->layout_cell);

	if (args_has(args, 'l'))
		changed |= layout_scroll_move_column(w, col, 0);
	else if (args_has(args, 'r'))
		changed |= layout_scroll_move_column(w, col, 1);

	if (args_has(args, 'w') || args_has(args, 'W')) {
		switch (layout_scroll_cycle_width(w, col, args_has(args, 'w'))) {
		case -1:
			cmdq_error(item, "no valid scroll-layout-widths");
			return (CMD_RETURN_ERROR);
		case 1:
			changed = 1;
			break;
		}
	}

	if (changed) {
		tty_update_window_offset(w);
		events_fire_window("window-layout-changed", w);
		server_redraw_window(w);
	}

	if (args_has(args, 'L') || args_has(args, 'R')) {
		new_wp = layout_scroll_neighbour_pane(w, wp, args_has(args, 'R'));
		if (new_wp != NULL && new_wp != w->active) {
			window_redraw_active_switch(w, new_wp);
			if (window_set_active_pane(w, new_wp, 1))
				cmd_find_from_winlink_pane(current, wl, new_wp, 0);
		}
	}

	if (args_has(args, 'c')) {
		if (tc != NULL &&
		    tc->session != NULL &&
		    tc->session->curw == wl)
			layout_scroll_centre(tc);
		else {
			TAILQ_FOREACH(c, &clients, entry) {
				if (c->session != NULL &&
				    c->session->curw != NULL &&
				    c->session->curw->window == w)
					layout_scroll_centre(c);
			}
		}
	}

	return (CMD_RETURN_NORMAL);
}
