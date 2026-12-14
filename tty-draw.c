/* $OpenBSD: tty-draw.c,v 1.28 2026/12/09 08:32:16 nicm Exp $ */

/*
 * Copyright (c) 2026 Nicholas Marriott <nicholas.marriott@gmail.com>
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

/* Current state when drawing line. */
enum tty_draw_line_state {
	TTY_DRAW_LINE_FIRST,
	TTY_DRAW_LINE_FLUSH,
	TTY_DRAW_LINE_NEW1,
	TTY_DRAW_LINE_NEW2,
	TTY_DRAW_LINE_EMPTY,
	TTY_DRAW_LINE_SAME,
	TTY_DRAW_LINE_DONE
};
static const char* tty_draw_line_states[] = {
	"FIRST",
	"FLUSH",
	"NEW1",
	"NEW2",
	"EMPTY",
	"SAME",
	"DONE"
};

/* Is this cell empty? */
static u_int
tty_draw_line_get_empty(const struct grid_cell *gc,
    const struct grid_cell *last, u_int nx)
{
	u_int	empty = 0;

	if (gc->data.width > nx)
		empty = nx;
	else if (gc->flags & GRID_FLAG_PADDING)
		empty = 1;
	else if (gc->data.width == 0)
		empty = 1;
	else if (gc->flags & (GRID_FLAG_SELECTED|GRID_FLAG_NOERASE))
		empty = 0;
	else if (gc->bg == last->bg && gc->attr == 0 && gc->link == 0) {
		if (gc->flags & GRID_FLAG_CLEARED)
			empty = 1;
		else if (gc->flags & GRID_FLAG_TAB)
			empty = gc->data.width;
		else if (gc->data.size == 1 && *gc->data.data == ' ')
			empty = 1;
	}
	return (empty);
}

/*
 * Initiators a segment tmux wraps in an isolate keeps open: they are all closed
 * in its last cell, and kitty keeps only 24 code points in one cell. If the
 * segment is one cell at column 0, that cell holds the region's own initiator
 * (the terminal applies it to the next cell there), its own text (up to 16:
 * an ASCII char and 15 two byte combining marks in its UTF8_SIZE bytes), the
 * segment's closers (the kept initiators and the region's own) and the
 * initiator of an isolated span starting in the next column:
 * 1 + 16 + 6 + 1 = 24.
 */
#define TTY_DRAW_LINE_DEPTH_MAX 5

/* Isolate controls of a segment being balanced. */
struct tty_draw_line_bidi {
	u_int	 depth;		/* initiators open */
	u_int	 seen;		/* initiators so far */
	u_int	*drop;		/* numbers of the initiators to drop */
	u_int	 ndrop;
	u_int	 next;
	u_int	 max;		/* depth kept, deeper initiators are dropped */
	u_int	 skipped;	/* dropped initiators no PDI closes yet */
};

/* Get cell px of line py as drawn at terminal column atx. */
static const struct grid_cell *
tty_draw_line_get_cell(__unused struct tty *tty, struct screen *s, u_int px,
    u_int py, u_int atx, int bits, struct grid_cell *gc)
{
	grid_view_get_cell(s->grid, px, py, gc);
	if (!tty_bidi_keep_lead(bits, gc, atx))
		tty_bidi_unlead(gc);
#ifdef ENABLE_IMAGES
	/* Map an image cell if needed. */
	return (image_map_cell(tty, s->grid, px, s->grid->hsize + py, gc, gc,
	    NULL));
#else
	return (gc);
#endif
}

/*
 * Walk cells px to px + nx - 1 of line py, drawn from terminal column atx, as
 * tty_draw_line does: it writes no text for padding, zero width cells or a
 * wide character cut off at the end, and no isolate control of a line drawing
 * cell. The other cells it skips as empty (spaces, tabs and cleared cells)
 * never hold controls. Count the controls written and the initiators no PDI
 * closes, and find the cell after the last control and the non-blank cells:
 * padding, or a cell holding anything but a space (a control included),
 * whatever its background. If b is not NULL, also number those initiators in
 * order from 0, counting every initiator tty_draw_line_balance sees. In a
 * segment tmux wraps in an isolate, an initiator deeper than
 * TTY_DRAW_LINE_DEPTH_MAX is dropped with the PDI closing it; they still count
 * as controls, because a write that removes one changes the controls after it.
 */
static void
tty_draw_line_scan(__unused struct tty *tty, struct screen *s, u_int px,
    u_int py, u_int nx, u_int atx, int bits, struct tty_bidi_scan *sc,
    struct tty_draw_line_bidi *b)
{
	struct grid_cell	 gc, ngc;
	const struct grid_cell	*gcp;
	const u_char		*cp;
	u_int			 i, j, next = 0, seen = 0, size = 0;
	u_int			 max = UINT_MAX, skipped = 0;

	if (bits & TTY_STYLE_BIDI_ISOLATE)
		max = TTY_DRAW_LINE_DEPTH_MAX;
	sc->controls = 0;
	sc->open = 0;
	sc->first = nx;
	sc->last = 0;
	sc->lastctl = 0;
	for (i = 0; i < nx; i++) {
		grid_view_get_cell(s->grid, px + i, py, &gc);
		if (tty_bidi_lead_size(&gc) != 0 &&
		    !tty_bidi_keep_lead(bits, &gc, atx + i))
			tty_bidi_unlead(&gc);
		if ((gc.flags & GRID_FLAG_PADDING) ||
		    gc.data.size != 1 ||
		    gc.data.data[0] != ' ') {
			if (sc->first == nx)
				sc->first = i;
			sc->last = i + 1;
		}

		/* The rest of a wide character, or one cut off. */
		if (i < next)
			continue;
#ifdef ENABLE_IMAGES
		gcp = image_map_cell(tty, s->grid, px + i, s->grid->hsize + py,
		    &gc, &gc, NULL);
#else
		gcp = &gc;
#endif
		next = i + 1;
		if ((gcp->flags & GRID_FLAG_PADDING) || gcp->data.width == 0)
			continue;
		if (gcp->data.width > nx - i) {
			next = nx;
			continue;
		}
		next = i + gcp->data.width;
		if ((gcp->flags & GRID_FLAG_SELECTED) &&
		    screen_select_cell(s, &ngc, gcp))
			gcp = &ngc;
		if (gcp->attr & GRID_ATTR_CHARSET)
			continue;
		cp = gcp->data.data;
		for (j = 0; j + 2 < gcp->data.size; j++) {
			if (cp[j] != 0xe2 || cp[j + 1] != 0x81)
				continue;
			if (cp[j + 2] >= 0xa6 && cp[j + 2] <= 0xa8) {
				sc->controls++;
				sc->lastctl = next;
				if (sc->open >= max) {
					skipped++;
					continue;
				}
				sc->open++;
				if (b == NULL)
					continue;
				if (b->ndrop == size) {
					size += 8;
					b->drop = xreallocarray(b->drop, size,
					    sizeof *b->drop);
				}
				b->drop[b->ndrop++] = seen++;
			} else if (cp[j + 2] == 0xa9) {
				sc->controls++;
				sc->lastctl = next;
				if (skipped != 0) {
					skipped--;
					continue;
				}
				if (sc->open == 0)
					continue;
				sc->open--;
				if (b != NULL)
					b->ndrop--;
			}
		}
	}
}

/*
 * Scan the isolate controls tty_draw_line writes for cells px to px + nx - 1
 * of line py, drawn from terminal column atx, and its non-blank cells.
 */
void
tty_draw_line_bidi_scan(struct tty *tty, struct screen *s, u_int px, u_int py,
    u_int nx, u_int atx, int bits, struct tty_bidi_scan *sc)
{
	tty_draw_line_scan(tty, s, px, py, nx, atx, bits, sc, NULL);
}

/*
 * Copy cell data, dropping a PDI with no initiator open in the segment so it
 * cannot close an isolate around it, the initiators the segment never closes
 * and those deeper than b->max with the PDIs closing them. A line drawing cell
 * is written one byte at a time through the line drawing character set, so
 * every control in it is dropped.
 */
static size_t
tty_draw_line_balance(char *buf, const struct grid_cell *gc,
    struct tty_draw_line_bidi *b)
{
	const struct utf8_data	*ud = &gc->data;
	size_t			 i, len = 0;
	u_int			 n;

	for (i = 0; i < ud->size; i++) {
		if (i + 2 < ud->size &&
		    ud->data[i] == 0xe2 &&
		    ud->data[i + 1] == 0x81 &&
		    ud->data[i + 2] >= 0xa6 &&
		    ud->data[i + 2] <= 0xa9) {
			if (gc->attr & GRID_ATTR_CHARSET) {
				i += 2;
				continue;
			}
			if (ud->data[i + 2] == 0xa9) {
				if (b->skipped != 0) {
					b->skipped--;
					i += 2;
					continue;
				}
				if (b->depth == 0) {
					i += 2;
					continue;
				}
				b->depth--;
			} else {
				n = b->seen++;
				if (b->next != b->ndrop &&
				    b->drop[b->next] == n) {
					b->next++;
					i += 2;
					continue;
				}
				if (b->depth >= b->max) {
					b->skipped++;
					i += 2;
					continue;
				}
				b->depth++;
			}
		}
		buf[len++] = ud->data[i];
	}
	return (len);
}

/* Collect empty cells with the same background without expanding each cell. */
static u_int
tty_draw_line_collect_empty(const struct grid_line *gl, u_int px, u_int end,
    const struct grid_cell *gc)
{
	const struct grid_cell_entry	*gce;
	const struct grid_extd_entry	*gee;
	u_int				 i;
	u_char				 flags;
	int				 bg;

	if (px >= end ||
	    gc->attr != 0 ||
	    gc->link != 0 ||
	    gc->flags & ~(GRID_FLAG_NOPALETTE|GRID_FLAG_CLEARED))
		return (0);
#ifdef ENABLE_IMAGES
	if (gl->images != NULL)
		return (0);
#endif

	flags = (gc->flags & GRID_FLAG_NOPALETTE);
	for (i = px; i < end; i++) {
		gce = &gl->celldata[i];
		if (gce->flags & GRID_FLAG_EXTENDED) {
			if (gce->offset >= gl->extdsize)
				break;
			gee = &gl->extddata[gce->offset];
			if (gee->flags != flags ||
			    gee->attr != 0 ||
			    gee->link != 0 ||
			    gee->bg != gc->bg ||
			    !utf8_is_one(gee->data, ' '))
				break;
		} else {
			if (gce->flags & ~(GRID_FLAG_FG256|GRID_FLAG_BG256|
			    GRID_FLAG_NOPALETTE|GRID_FLAG_CLEARED) ||
			    gce->data.attr != 0 ||
			    (gce->flags & GRID_FLAG_NOPALETTE) != flags)
				break;
			bg = gce->data.bg;
			if (gce->flags & GRID_FLAG_BG256)
				bg |= COLOUR_FLAG_256;
			if (bg != gc->bg ||
			    (!(gce->flags & GRID_FLAG_CLEARED) &&
			    gce->data.data != ' '))
				break;
		}
	}
	return (i - px);
}

/* Collect more ASCII extended cells with the same style. */
static u_int
tty_draw_line_collect_extended(const struct grid_line *gl,
    const struct grid_cell_entry *gce, u_int nx, char *buf)
{
	const struct grid_extd_entry	*gee, *next;
	u_int				 n;
	int				 ch;

	if (gce->offset >= gl->extdsize)
		return (0);

	gee = &gl->extddata[gce->offset];
	if (gee->flags & ~GRID_FLAG_NOPALETTE)
		return (0);
	if (gee->attr & GRID_ATTR_CHARSET)
		return (0);

	ch = utf8_get_one(gee->data);
	if (ch < 0x20 || ch > 0x7e)
		return (0);

	for (n = 0, gce++; n < nx; n++, gce++) {
		if (~gce->flags & GRID_FLAG_EXTENDED ||
		    gce->offset >= gl->extdsize)
			break;
		next = &gl->extddata[gce->offset];
		if (next->flags != gee->flags ||
		    next->attr != gee->attr ||
		    next->fg != gee->fg ||
		    next->bg != gee->bg ||
		    next->us != gee->us ||
		    next->link != gee->link)
			break;
		ch = utf8_get_one(next->data);
		if (ch < 0x20 ||
		    ch > 0x7e ||
		    (ch == ' ' && gee->attr == 0 && gee->link == 0))
			break;
		buf[n] = ch;
	}
	return (n);
}

/* Collect more ASCII cells with the same style. */
static u_int
tty_draw_line_collect(const struct grid_line *gl, u_int px, u_int end,
    char *buf, size_t len)
{
	const struct grid_cell_entry	*gce, *next;
	u_int				 n, nx;
	u_char				 ch;

	if (px >= end || end - px <= 1 || len == 0)
		return (0);
#ifdef ENABLE_IMAGES
	if (gl->images != NULL)
		return (0);
#endif

	nx = end - px - 1;
	if (nx > len)
		nx = len;

	gce = &gl->celldata[px];
	if (gce->flags & GRID_FLAG_EXTENDED)
		return (tty_draw_line_collect_extended(gl, gce, nx, buf));

	if (gce->flags & ~(GRID_FLAG_FG256|GRID_FLAG_BG256|GRID_FLAG_NOPALETTE))
		return (0);
	if (gce->data.attr & GRID_ATTR_CHARSET)
		return (0);
	if (gce->data.data < 0x20 || gce->data.data > 0x7e)
		return (0);

	for (n = 0, next = gce + 1; n < nx; n++, next++) {
		if (next->flags != gce->flags ||
		    next->data.attr != gce->data.attr ||
		    next->data.fg != gce->data.fg ||
		    next->data.bg != gce->data.bg)
			break;
		ch = next->data.data;
		if (ch < 0x20 ||
		    ch > 0x7e ||
		    (ch == ' ' && gce->data.attr == 0))
			break;
		buf[n] = ch;
	}
	return (n);
}

/* Draw a line from screen to tty. */
void
tty_draw_line(struct tty *tty, struct screen *s, u_int px, u_int py, u_int nx,
    u_int atx, u_int aty, const struct tty_style_ctx *style_ctx)
{
	struct grid		*gd = s->grid;
	const struct grid_cell	*gcp;
	struct grid_cell	 gc, ngc, last;
	struct grid_line	*gl;
	u_int			 i, j, last_i, cx, ex, width;
	u_int			 cellsize, end, n;
	int			 flags, empty, wrapped = 0, bits, lead = 0;
	int			 after = 0;
	struct tty_draw_line_bidi bidi = { 0 };
	struct tty_bidi_scan	 sc;
	char			 buf[1000];
	size_t			 len;
	enum tty_draw_line_state current_state, next_state;
	struct tty_style_ctx	 default_style_ctx = { 0 };
	const struct grid_cell	*defaults;
#ifdef ENABLE_IMAGES
	struct image		*im;
	u_int			 x, y;
#endif

	if (style_ctx == NULL) {
		default_style_ctx.defaults = &grid_default_cell;
		default_style_ctx.hyperlinks = s->hyperlinks;
		style_ctx = &default_style_ctx;
	}
	defaults = style_ctx->defaults;
	bits = style_ctx->bidi;

	/*
	 * py is the line in the screen to draw. px is the start x and nx is
	 * the width to draw. atx,aty is the line on the terminal to draw it.
	 */
	log_debug("%s: px=%u py=%u nx=%u atx=%u aty=%u", __func__, px, py, nx,
	    atx, aty);

	/* There is no point in drawing more than the end of the terminal. */
	if (atx >= tty->sx)
		return;
	if (atx + nx >= tty->sx)
		nx = tty->sx - atx;
	if (nx == 0)
		return;

	/*
	 * Clamp the width to cellsize - note this is not cellused, because
	 * there may be empty background cells after it (from BCE).
	 */
	gl = grid_get_line(gd, gd->hsize + py);
	cellsize = gl->cellsize;
	if (screen_size_x(s) > cellsize)
		ex = cellsize;
	else
		ex = screen_size_x(s);
	log_debug("%s: drawing %u-%u,%u (end %u) at %u,%u; defaults: fg=%d, "
	    "bg=%d", __func__, px, px + nx, py, ex, atx, aty, defaults->fg,
	    defaults->bg);

	/*
	 * A segment tmux does not wrap in an isolate is laid out alone, where
	 * an initiator left open makes no isolate, so drop those. One it wraps
	 * keeps only a few of its own initiators open.
	 */
	bidi.max = UINT_MAX;
	if (bits & TTY_STYLE_BIDI_ISOLATE)
		bidi.max = TTY_DRAW_LINE_DEPTH_MAX;
	else if (bits & TTY_STYLE_BIDI_BALANCE)
		tty_draw_line_scan(tty, s, px, py, nx, atx, bits, &sc, &bidi);

	/*
	 * Turn off cursor while redrawing and reset region and margins. With
	 * a bidi pane visible a known region is kept on a region row, so a
	 * pane that scrolls with it does not set it again after every line:
	 * the cursor moves within it and the line is not continued by autowrap
	 * from its bottom (see below), so nothing drawn here scrolls it.
	 */
	flags = (tty->flags & TTY_NOCURSOR);
	tty->flags |= TTY_NOCURSOR;
	tty_update_mode(tty, tty->mode, s);
	if ((~bits & TTY_STYLE_BIDI_BALANCE) ||
	    (bits & TTY_STYLE_BIDI_OUTER) ||
	    (~tty->flags & TTY_BIDI) ||
	    tty->rupper == UINT_MAX)
		tty_region_off(tty);
	tty_margin_off(tty);

	/* Start with the default cell as the last cell. */
	memcpy(&last, &grid_default_cell, sizeof last);
	last.bg = defaults->bg;

	/*
	 * If there is padding at the start, we must have truncated a wide
	 * character. Clear it.
	 */
	cx = 0;
	for (i = px; i < px + nx; i++) {
		grid_view_get_cell(gd, i, py, &gc);
		if (~gc.flags & GRID_FLAG_PADDING)
			break;
#ifdef ENABLE_IMAGES
		if (image_grid_get_at(gd, i, gd->hsize + py, &im, &x, &y) == 1)
			break;
#endif
		cx++;
	}

	/*
	 * The terminal keeps a control written at column 0 for the next cell
	 * written there, whatever its width, but with the outer bidi mode on
	 * it drops it before a cell whose width it may see differently, so
	 * then the control goes after that cell. A blank segment gets no
	 * isolate.
	 */
	if ((bits & TTY_STYLE_BIDI_ISOLATE) && atx == 0) {
		tty_bidi_balance(tty, s, px, py, nx, 1, bits, &sc);
		if (sc.last != 0 &&
		    (bits & TTY_STYLE_BIDI_OUTER) &&
		    cx == 0 &&
		    !tty_bidi_agree(&gc))
			after = 1;
		else if (sc.last != 0) {
			tty_bidi_isolate(tty, bits, 0, aty);
			lead = 1;
		}
	}
	if (cx != 0) {
		/* Use the style of the cell that starts this character. */
		gcp = defaults;
		for (i = px + 1; i > 0; i--) {
			grid_view_get_cell(gd, i - 1, py, &gc);
			if (~gc.flags & GRID_FLAG_PADDING) {
				gcp = &gc;
				break;
			}
		}
		if ((gcp->flags & GRID_FLAG_SELECTED) &&
		    screen_select_cell(s, &ngc, gcp))
			gcp = &ngc;
		tty_attributes(tty, gcp, style_ctx);
		log_debug("%s: clearing %u padding cells", __func__, cx);
		tty_clear_line(tty, defaults, aty, atx, cx, gcp->bg, 0);
		if (cx == ex)
			goto out;
		atx += cx;
		px += cx;
		nx -= cx;
	} else if (lead) {
		/*
		 * Erasing cell 0 would drop the initiator, so a blank first
		 * cell is written as a space and the clear starts after it.
		 */
		grid_view_get_cell(gd, px, py, &gc);
		if (!tty_bidi_keep_lead(bits, &gc, 0))
			tty_bidi_unlead(&gc);
		if (tty_draw_line_get_empty(&gc, &last, nx) != 0) {
			tty_attributes(tty, &last, style_ctx);
			tty_clear_line(tty, defaults, aty, atx, 1, last.bg, 0);
			atx++;
			px++;
			nx--;
		}
	}

	/*
	 * Did the previous line wrap on to this one? Not for an isolate
	 * initiator, which must be stored with this row, nor from the bottom
	 * of the scroll region, where wrapping would scroll it.
	 */
	if (py != 0 &&
	    !lead &&
	    atx == 0 &&
	    tty->cx >= tty->sx &&
	    tty->cy != UINT_MAX &&
	    tty->cy != tty->rlower &&
	    tty->cy + 1 == aty &&
	    nx == tty->sx) {
		if (grid_get_line(gd, gd->hsize + py - 1)->flags & GRID_LINE_WRAPPED)
			wrapped = 1;
	}

	/*
	 * On a row the terminal wrapped onto, it stores controls written at
	 * column 0 with the row above, so position the cursor explicitly.
	 */
	if (wrapped && (~bits & TTY_STYLE_BIDI_ISOLATE)) {
		grid_view_get_cell(gd, px, py, &gc);
		if (tty_bidi_lead_size(&gc) != 0 &&
		    tty_bidi_keep_lead(bits, &gc, 0))
			wrapped = 0;
	}

	/* Loop over each character in the range. */
	end = px + nx;
	if (end > ex)
		end = ex;
	last_i = i = 0;
	len = 0;
	width = 0;
	current_state = TTY_DRAW_LINE_FIRST;
	for (;;) {
		/* Work out the next state. */
		if (i == nx) {
			/*
			 * If this is the last cell, we are done. But we need to
			 * go through the loop again to flush anything in
			 * the buffer.
			 */
			empty = 0;
			next_state = TTY_DRAW_LINE_DONE;
			gcp = &grid_default_cell;
		} else {
			if (i > nx)
				fatalx("position %u > width %u", i, nx);

			if (px >= ex || i >= ex - px) {
				/* Outside the area being drawn. */
				empty = nx - i;
				gcp = &grid_default_cell;

#ifdef ENABLE_IMAGES
				/* Map an image cell if needed. */
				gcp = image_map_cell(tty, gd, px + i,
				    gd->hsize + py, gcp, &gc, &empty);
#endif

				/* Flush the background before clearing. */
				if (empty != 0 && gcp->bg != last.bg)
					empty = 0;
			} else {
				/* Get the current cell. */
				gcp = tty_draw_line_get_cell(tty, s, px + i, py,
				    atx + i, bits, &gc);

				/* Work out empty cells. */
				empty = tty_draw_line_get_empty(gcp, &last,
				    nx - i);
				if (empty == 0)
					gcp = tty_check_codeset(tty, gcp);

				/* Keep the selection style on clipped cells. */
				if ((gcp->flags & GRID_FLAG_SELECTED) &&
				    screen_select_cell(s, &ngc, gcp))
					gcp = &ngc;
			}

			/* Work out the next state. */
			if (empty != 0)
				next_state = TTY_DRAW_LINE_EMPTY;
			else if (current_state == TTY_DRAW_LINE_FIRST)
				next_state = TTY_DRAW_LINE_SAME;
			else if (grid_cells_look_equal(gcp, &last)) {
				if (gcp->data.size > (sizeof buf) - len)
					next_state = TTY_DRAW_LINE_FLUSH;
				else
					next_state = TTY_DRAW_LINE_SAME;
			} else if (current_state == TTY_DRAW_LINE_NEW1)
				next_state = TTY_DRAW_LINE_NEW2;
			else
				next_state = TTY_DRAW_LINE_NEW1;
		}
		log_debug("%s: cell %u empty %u, bg %u; state: "
		    "current %s, next %s", __func__, px + i, empty, gcp->bg,
		    tty_draw_line_states[current_state],
		    tty_draw_line_states[next_state]);

		/* A clipped character also ends the preceding run of spaces. */
		if (next_state != current_state ||
		    (empty != 0 && gcp->data.width > nx - i)) {
			if (current_state == TTY_DRAW_LINE_EMPTY) {
				tty_attributes(tty, &last, style_ctx);
				tty_clear_line(tty, defaults, aty, atx + last_i,
				    i - last_i, last.bg, wrapped);
				wrapped = 0;
			} else if (next_state != TTY_DRAW_LINE_SAME &&
			    len != 0) {
				tty_attributes(tty, &last, style_ctx);
				if (atx + i - width != 0 || !wrapped)
					tty_cursor(tty, atx + i - width, aty);
				if (~last.attr & GRID_ATTR_CHARSET)
					tty_putn(tty, buf, len, width);
				else {
					for (j = 0; j < len; j++)
						tty_putc(tty, buf[j]);
				}
				len = 0;
				width = 0;
				wrapped = 0;
			}
			last_i = i;
		}

		/* Append the cell if it is not empty and not padding. */
		if (next_state != TTY_DRAW_LINE_EMPTY) {
			if (bits & TTY_STYLE_BIDI_BALANCE) {
				len += tty_draw_line_balance(buf + len, gcp,
				    &bidi);
			} else {
				memcpy(buf + len, gcp->data.data,
				    gcp->data.size);
				len += gcp->data.size;
			}
			width += gcp->data.width;
		}

		/* If this is the last cell, we are done. */
		if (next_state == TTY_DRAW_LINE_DONE)
			break;

		/* Otherwise move to the next. */
		current_state = next_state;
		memcpy(&last, gcp, sizeof last);
		if (empty != 0) {
			i += empty;
			n = tty_draw_line_collect_empty(gl, px + i, end, gcp);
			if (n != 0) {
				i += n;
				grid_view_get_cell(gd, px + i - 1, py, &last);
			}
		} else {
			i += gcp->data.width;
			if (gcp->data.size == 1 && gcp->data.width == 1) {
				n = tty_draw_line_collect(gl, px + i - 1, end,
				    buf + len, (sizeof buf) - len);
				if (n != 0) {
					len += n;
					width += n;
					i += n;
					last.data.data[0] = buf[len - 1];
					current_state = TTY_DRAW_LINE_SAME;
				}
			}
		}
	}

	if (after)
		tty_bidi_isolate(tty, bits, 1, aty);

out:
	free(bidi.drop);
	tty->flags = (tty->flags & ~TTY_NOCURSOR)|flags;
	tty_update_mode(tty, tty->mode, s);
}
