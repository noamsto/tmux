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

#ifdef HAVE_FRIBIDI
#include <fribidi.h>
#endif

#include "tmux.h"

/*
 * Lay out a line of a pane screen whose application asked for implicit bidi
 * (BDSM set), for a terminal in explicit mode: the cells are reordered into
 * visual order with FriBidi, characters at RTL levels are mirrored and Arabic
 * is shaped into presentation forms. Each pane row is one paragraph, except
 * that box-drawing borders stay at their columns and the text between them is
 * a paragraph of its own, so an RTL table row keeps its columns in place.
 */

#ifdef HAVE_FRIBIDI
/* Return how screen s of a pane is laid out (BIDI_* flags), or 0. */
int
window_pane_bidi(struct window_pane *wp, struct screen *s)
{
	struct window_mode_entry	*wme;
	int				 mode = wp->base.mode, layout, flags;

	if (s != &wp->base) {
		wme = TAILQ_FIRST(&wp->modes);
		if (s != wp->screen ||
		    wme == NULL ||
		    wme->mode != &window_copy_mode)
			return (0);
	}

	layout = options_get_number(wp->options, "bidi-layout");
	if (layout == 0 || (layout == 2 && (~mode & MODE_BIDI)))
		return (0);

	/*
	 * An application that set the bidi mode chooses the direction; for
	 * any other it comes from the text, with the direction set by SCP (LTR
	 * by default) for a line without a strong character.
	 */
	flags = BIDI_LAYOUT;
	if (mode & MODE_BIDI_RTL)
		flags |= BIDI_RTL;
	if ((mode & MODE_BIDI_AUTO) || (~mode & MODE_BIDI))
		flags |= BIDI_AUTO;
	return (flags);
}

/* A line laid out. */
struct bidi_line {
	u_int		 sx;
	u_int		*v2l;	/* logical column shown at each visual column */
	int		*wc;	/* new first character of each column, or 0 */
};

/* Characters of a line as fed to FriBidi. */
struct bidi_text {
	FriBidiChar	*str;
	u_int		*col;	/* column the character starts, or UINT_MAX */
	u_int		 n;
	u_int		 size;
};

/* Add a character. */
static void
bidi_add(struct bidi_text *bt, int wc, u_int x)
{
	if (bt->n == bt->size) {
		bt->size = (bt->size == 0) ? 64 : bt->size * 2;
		bt->str = xreallocarray(bt->str, bt->size, sizeof *bt->str);
		bt->col = xreallocarray(bt->col, bt->size, sizeof *bt->col);
	}
	bt->str[bt->n] = wc;
	bt->col[bt->n++] = x;
}

/* Is this a control fed to FriBidi on its own? */
static int
bidi_is_control(int wc)
{
	return ((wc >= 0x2066 && wc <= 0x2069) ||	/* isolates */
	    wc == 0x200e || wc == 0x200f ||		/* LRM, RLM */
	    wc == 0x061c);				/* ALM */
}

/* Is this a box-drawing character with a vertical stroke (a table border)? */
static int
bidi_is_border(int wc)
{
	if (wc < 0x2500 || wc > 0x257f)
		return (0);
	switch (wc) {
	case 0x2500:	/* horizontal lines */
	case 0x2501:
	case 0x2504:
	case 0x2505:
	case 0x2508:
	case 0x2509:
	case 0x254c:
	case 0x254d:
	case 0x2550:
	case 0x2574:	/* horizontal half lines */
	case 0x2576:
	case 0x2578:
	case 0x257a:
	case 0x257c:
	case 0x257e:
	case 0x2571:	/* diagonals */
	case 0x2572:
	case 0x2573:
		return (0);
	}
	return (1);
}

/*
 * Lay out n characters of a line as one paragraph and place them in visual
 * order from visual column *v.
 */
static void
bidi_layout_run(FriBidiChar *str, u_int *col, u_int n, FriBidiParType base,
    u_int *width, struct bidi_line *bl, u_int *v)
{
	FriBidiCharType		*types;
	FriBidiBracketType	*btypes;
	FriBidiLevel		*levels;
	FriBidiArabicProp	*props;
	FriBidiStrIndex		*map;
	u_int			 i, j, w, x;
	int			 shaped = 0;

	types = xcalloc(n, sizeof *types);
	btypes = xcalloc(n, sizeof *btypes);
	levels = xcalloc(n, sizeof *levels);
	props = xcalloc(n, sizeof *props);
	map = xcalloc(n, sizeof *map);

	for (i = 0; i < n; i++)
		map[i] = i;
	fribidi_get_bidi_types(str, n, types);
	fribidi_get_bracket_types(str, n, types, btypes);
	if (fribidi_get_par_embedding_levels_ex(types, btypes, n, &base,
	    levels) == 0)
		goto place;
	fribidi_get_joining_types(str, n, props);
	fribidi_join_arabic(types, n, levels, props);
	fribidi_shape(FRIBIDI_FLAG_SHAPE_MIRRORING|FRIBIDI_FLAG_SHAPE_ARAB_PRES,
	    levels, n, props, str);
	if (fribidi_reorder_line(0, types, n, 0, base, levels, NULL, map) == 0) {
		for (i = 0; i < n; i++)
			map[i] = i;
		goto place;
	}
	shaped = 1;

place:
	for (i = 0; i < n; i++) {
		j = map[i];
		x = col[j];
		if (x == UINT_MAX)
			continue;
		if (shaped)
			bl->wc[x] = str[j];
		for (w = 0; w < width[x]; w++)
			bl->v2l[(*v)++] = x + w;
	}

	free(types);
	free(btypes);
	free(levels);
	free(props);
	free(map);
}

/*
 * Lay out line py of a screen. Box-drawing borders keep their columns and the
 * text between two borders (a table cell) is laid out on its own, so it stays
 * between them.
 */
static void
bidi_layout(struct screen *s, u_int py, int flags, struct bidi_line *bl)
{
	struct grid_cell	  gc;
	struct bidi_text	  bt = { 0 };
	FriBidiChar		 *str;
	FriBidiCharType		 *types;
	FriBidiParType		  base, dir;
	u_int			  sx = screen_size_x(s), *col, *width;
	u_int			  n, x, v, i, a, w, offset;
	int			  wc;

	bl->sx = sx;
	bl->v2l = xcalloc(sx, sizeof *bl->v2l);
	bl->wc = xcalloc(sx, sizeof *bl->wc);
	width = xcalloc(sx, sizeof *width);

	/*
	 * One entry per character, with the column it starts at, and one for
	 * each directional control stored with a character (no column).
	 */
	for (x = 0; x < sx; x += w) {
		grid_view_get_cell(s->grid, x, py, &gc);
		w = gc.data.width;
		if (w == 0 || (gc.flags & GRID_FLAG_PADDING))
			w = 1;
		if (x + w > sx)
			w = sx - x;
		width[x] = w;

		if (gc.flags & GRID_FLAG_PADDING) {
			bidi_add(&bt, ' ', x);
			continue;
		}
		offset = 0;
		if (utf8_next_codepoint(&gc.data, &offset, &wc) != UTF8_DONE)
			wc = ' ';
		bidi_add(&bt, wc, x);
		while (utf8_next_codepoint(&gc.data, &offset, &wc) == UTF8_DONE) {
			if (bidi_is_control(wc))
				bidi_add(&bt, wc, UINT_MAX);
		}
	}
	str = bt.str;
	col = bt.col;
	n = bt.n;

	/*
	 * The direction is the application's, or with autodetection that of
	 * the first strong character of the line; each cell then takes that of
	 * its own first strong character, or the line's if it has none.
	 */
	base = (flags & BIDI_RTL) ? FRIBIDI_PAR_RTL : FRIBIDI_PAR_LTR;
	if (flags & BIDI_AUTO) {
		types = xcalloc(n, sizeof *types);
		fribidi_get_bidi_types(str, n, types);
		dir = fribidi_get_par_direction(types, n);
		free(types);
		if (dir != FRIBIDI_PAR_ON)
			base = dir;
		if (base == FRIBIDI_PAR_RTL)
			base = FRIBIDI_PAR_WRTL;
		else
			base = FRIBIDI_PAR_WLTR;
	}

	/*
	 * Each border stays at its column; the runs between borders are laid
	 * out left to right in visual order.
	 */
	v = 0;
	for (a = 0, i = 0; i <= n; i++) {
		if (i < n && (col[i] == UINT_MAX || !bidi_is_border(str[i])))
			continue;
		if (i > a)
			bidi_layout_run(str + a, col + a, i - a, base, width, bl, &v);
		if (i < n) {
			for (w = 0; w < width[col[i]]; w++)
				bl->v2l[v++] = col[i] + w;
		}
		a = i + 1;
	}

	free(width);
	free(col);
	free(str);
}

/* Free a laid out line. */
static void
bidi_free(struct bidi_line *bl)
{
	free(bl->v2l);
	free(bl->wc);
}

/* Replace the first character of a cell. */
static void
bidi_set_first(struct grid_cell *gc, int wc)
{
	struct utf8_data	ud;
	u_int			offset = 0;
	int			old;

	if (utf8_next_codepoint(&gc->data, &offset, &old) != UTF8_DONE ||
	    old == wc ||
	    utf8_fromwc(wc, &ud) != UTF8_DONE ||
	    ud.size + gc->data.size - offset > UTF8_SIZE)
		return;
	memcpy(ud.data + ud.size, gc->data.data + offset,
	    gc->data.size - offset);
	ud.size += gc->data.size - offset;
	ud.have = ud.size;
	ud.width = gc->data.width;
	utf8_copy(&gc->data, &ud);
}

/* Return a one-line grid holding line py of a screen in visual order. */
struct grid *
bidi_get_line(struct screen *s, u_int py, int flags)
{
	struct bidi_line	 bl;
	struct grid		*gd;
	struct grid_cell	 gc;
	u_int			 v, x;

	bidi_layout(s, py, flags, &bl);
	gd = grid_create(bl.sx, 1, 0);
	for (v = 0; v < bl.sx; v++) {
		x = bl.v2l[v];
		grid_view_get_cell(s->grid, x, py, &gc);
		if (bl.wc[x] != 0 && (~gc.flags & GRID_FLAG_PADDING))
			bidi_set_first(&gc, bl.wc[x]);
		grid_set_cell(gd, v, 0, &gc);
	}
	bidi_free(&bl);
	return (gd);
}

/*
 * Return the visual column of logical column x of line py. The column after
 * the line maps to the last column's position.
 */
u_int
bidi_to_visual(struct screen *s, u_int py, int flags, u_int x)
{
	struct bidi_line	bl;
	u_int			v, sx = screen_size_x(s);

	if (sx == 0)
		return (x);
	if (x >= sx)
		x = sx - 1;
	bidi_layout(s, py, flags, &bl);
	for (v = 0; v < bl.sx; v++) {
		if (bl.v2l[v] == x)
			break;
	}
	bidi_free(&bl);
	return (v);
}

/* Return the logical column shown at visual column v of line py. */
u_int
bidi_to_logical(struct screen *s, u_int py, int flags, u_int v)
{
	struct bidi_line	bl;
	u_int			x;

	if (v >= screen_size_x(s))
		return (v);
	bidi_layout(s, py, flags, &bl);
	x = bl.v2l[v];
	bidi_free(&bl);
	return (x);
}
#else
int
window_pane_bidi(__unused struct window_pane *wp, __unused struct screen *s)
{
	return (0);
}

struct grid *
bidi_get_line(__unused struct screen *s, __unused u_int py,
    __unused int flags)
{
	return (NULL);
}

u_int
bidi_to_visual(__unused struct screen *s, __unused u_int py,
    __unused int flags, u_int x)
{
	return (x);
}

u_int
bidi_to_logical(__unused struct screen *s, __unused u_int py,
    __unused int flags, u_int v)
{
	return (v);
}
#endif
