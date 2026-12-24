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
 * With bidi-fields, text between quotes is also laid out as a paragraph of
 * its own, in its own direction.
 * With BIDI_STATUS the base direction is left to right and the given columns
 * start a paragraph of their own, so a status field stays in its columns.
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
	if (options_get_number(wp->options, "bidi-direction") == 1)
		flags |= BIDI_DOMINANT;
	if (options_get_number(wp->options, "bidi-fields") == 1)
		flags |= BIDI_FIELDS;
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
	char		*rtl;	/* whether each column's paragraph is RTL */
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

/* Is column x the start of a status field? */
static int
bidi_is_split(const u_int *split, u_int nsplit, u_int x)
{
	u_int	i;

	for (i = 0; i < nsplit; i++) {
		if (split[i] == x)
			return (1);
	}
	return (0);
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

/* Return which quote (1 to BIDI_QUOTES) this can start or end a field, or 0. */
#define BIDI_QUOTES 3
static u_int
bidi_quote(int wc)
{
	switch (wc) {
	case '\'':
		return (1);
	case '"':
		return (2);
	case 0x05f4:	/* gershayim */
		return (3);
	}
	return (0);
}

/*
 * Return the direction of most of the strong words outside isolates: a word
 * runs between spaces and has the direction of its first strong character
 * (so a word quoted with gershayim, which are R, votes RTL). A tie goes to
 * the first strong word and no strong word gives FRIBIDI_PAR_ON.
 */
static FriBidiParType
bidi_dominant(const FriBidiCharType *types, u_int n)
{
	FriBidiParType	first = FRIBIDI_PAR_ON, dir;
	u_int		i, depth = 0, rtl = 0, ltr = 0;
	int		counted = 0;

	for (i = 0; i < n; i++) {
		if (types[i] == FRIBIDI_TYPE_PDI) {
			if (depth != 0)
				depth--;
			continue;
		}
		if (FRIBIDI_IS_ISOLATE(types[i])) {
			depth++;
			continue;
		}
		if (depth != 0)
			continue;
		if (FRIBIDI_IS_SPACE(types[i])) {
			counted = 0;
			continue;
		}
		if (counted || !FRIBIDI_IS_STRONG(types[i]))
			continue;
		counted = 1;
		if (FRIBIDI_IS_RTL(types[i])) {
			dir = FRIBIDI_PAR_RTL;
			rtl++;
		} else {
			dir = FRIBIDI_PAR_LTR;
			ltr++;
		}
		if (first == FRIBIDI_PAR_ON)
			first = dir;
	}
	if (rtl > ltr)
		return (FRIBIDI_PAR_RTL);
	if (ltr > rtl)
		return (FRIBIDI_PAR_LTR);
	return (first);
}

/* Is character i, which may be outside the line, a letter or a number? */
static int
bidi_is_word(struct bidi_text *bt, FriBidiCharType *types, u_int i)
{
	return (i < bt->n &&
	    (FRIBIDI_IS_LETTER(types[i]) || FRIBIDI_IS_NUMBER(types[i])));
}

/*
 * If character i opens a quoted field, return the index of its closing quote
 * and set *dir to the field's direction, or to FRIBIDI_PAR_ON if the quotes
 * hold no strong character or unbalanced isolates. Return 0 if there is no
 * field. A quote opens a field after a character that is not a letter or
 * number (so not an apostrophe or a geresh) and is closed by the next same
 * quote before one, with no border between them.
 *
 * Whether a quote closes does not depend on where the field opened, so once
 * a quote finds no closer, stop[] records where its search ended and later
 * quotes of the same kind before there are not searched again.
 */
static u_int
bidi_field(struct bidi_text *bt, FriBidiCharType *types, u_int i, int flags,
    u_int *stop, FriBidiParType *dir)
{
	u_int	q, j, k, depth = 0;

	if (bt->col[i] == UINT_MAX)
		return (0);
	q = bidi_quote(bt->str[i]);
	if (q == 0 || i < stop[q])
		return (0);
	for (k = i; k != 0 && bt->col[k - 1] == UINT_MAX; k--)
		/* nothing */;
	if (k != 0 && bidi_is_word(bt, types, k - 1))
		return (0);

	for (j = i + 1; j < bt->n; j++) {
		if (bt->col[j] == UINT_MAX)
			continue;
		if (bidi_is_border(bt->str[j]))
			break;
		if (bt->str[j] != bt->str[i])
			continue;
		for (k = j + 1; k < bt->n && bt->col[k] == UINT_MAX; k++)
			/* nothing */;
		if (!bidi_is_word(bt, types, k))
			break;
	}
	if (j == bt->n || bt->str[j] != bt->str[i]) {
		stop[q] = j;
		return (0);
	}

	*dir = FRIBIDI_PAR_ON;
	for (k = i + 1; k < j; k++) {
		if (types[k] == FRIBIDI_TYPE_PDI) {
			if (depth == 0)
				return (j);
			depth--;
		} else if (FRIBIDI_IS_ISOLATE(types[k]))
			depth++;
	}
	if (depth != 0)
		return (j);
	if (flags & BIDI_DOMINANT)
		*dir = bidi_dominant(types + i + 1, j - i - 1);
	else
		*dir = fribidi_get_par_direction(types + i + 1, j - i - 1);
	return (j);
}

/*
 * Make each quoted field of a line an isolate in its own direction, so it is
 * laid out as a paragraph of its own; the quotes stay outside it, at its
 * edges.
 */
static void
bidi_fields(struct bidi_text *bt, int flags)
{
	struct bidi_text	 out = { 0 };
	FriBidiCharType		*types;
	FriBidiParType		 dir;
	u_int			 i, j, stop[BIDI_QUOTES + 1] = { 0 };

	types = xcalloc(bt->n, sizeof *types);
	fribidi_get_bidi_types(bt->str, bt->n, types);
	for (i = 0; i < bt->n; i++) {
		j = bidi_field(bt, types, i, flags, stop, &dir);
		bidi_add(&out, bt->str[i], bt->col[i]);
		if (j == 0)
			continue;
		if (dir != FRIBIDI_PAR_ON) {
			bidi_add(&out, (dir == FRIBIDI_PAR_RTL) ?
			    0x2067 : 0x2066, UINT_MAX);	/* RLI, LRI */
		}
		for (i++; i < j; i++)
			bidi_add(&out, bt->str[i], bt->col[i]);
		if (dir != FRIBIDI_PAR_ON)
			bidi_add(&out, 0x2069, UINT_MAX);	/* PDI */
		bidi_add(&out, bt->str[j], bt->col[j]);
	}
	free(types);
	free(bt->str);
	free(bt->col);
	*bt = out;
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
	i = fribidi_get_par_embedding_levels_ex(types, btypes, n, &base,
	    levels);
	/* FriBidi has now replaced base with the direction it resolved. */
	for (j = 0; j < n; j++) {
		x = col[j];
		if (x != UINT_MAX)
			memset(bl->rtl + x, !!FRIBIDI_IS_RTL(base), width[x]);
	}
	if (i == 0)
		goto place;
	fribidi_get_joining_types(str, n, props);
	fribidi_join_arabic(types, n, levels, props);
	fribidi_shape(FRIBIDI_FLAG_SHAPE_MIRRORING|FRIBIDI_FLAG_SHAPE_ARAB_PRES,
	    levels, n, props, str);
	if (fribidi_reorder_line(0, types, n, 0, base, levels, NULL,
	    map) == 0) {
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

/* Lay out line py of a screen. */
static void
bidi_layout(struct screen *s, u_int py, int flags, const u_int *split,
    u_int nsplit, struct bidi_line *bl)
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
	bl->rtl = xcalloc(sx, sizeof *bl->rtl);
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
	if (flags & BIDI_STATUS) {
		flags &= BIDI_LAYOUT|BIDI_STATUS;
	} else {
		split = NULL;
		nsplit = 0;
	}
	if (flags & BIDI_FIELDS)
		bidi_fields(&bt, flags);
	str = bt.str;
	col = bt.col;
	n = bt.n;

	/*
	 * The direction is the application's, or with autodetection that of
	 * the first strong character of the line (or of most of its words with
	 * BIDI_DOMINANT); each cell then takes its own the same way, or the
	 * line's if it has no strong character.
	 */
	base = (flags & BIDI_RTL) ? FRIBIDI_PAR_RTL : FRIBIDI_PAR_LTR;
	types = NULL;
	if (flags & BIDI_AUTO) {
		types = xcalloc(n, sizeof *types);
		fribidi_get_bidi_types(str, n, types);
		if (flags & BIDI_DOMINANT)
			dir = bidi_dominant(types, n);
		else
			dir = fribidi_get_par_direction(types, n);
		if (dir != FRIBIDI_PAR_ON)
			base = dir;
		if (~flags & BIDI_DOMINANT) {
			if (base == FRIBIDI_PAR_RTL)
				base = FRIBIDI_PAR_WRTL;
			else
				base = FRIBIDI_PAR_WLTR;
		}
	}

	/*
	 * Borders stay at their columns; each run between them is laid out.
	 * A status field also starts a run of its own, and its characters are
	 * laid out with that run.
	 */
	v = 0;
	a = 0;
	i = 0;
	while (i <= n) {
		if (i < n && col[i] == UINT_MAX) {
			i++;
			continue;
		}
		if (i < n &&
		    !bidi_is_border(str[i]) &&
		    (i == a || !bidi_is_split(split, nsplit, col[i]))) {
			i++;
			continue;
		}
		if (i > a) {
			dir = base;
			if ((flags & BIDI_AUTO) && (flags & BIDI_DOMINANT)) {
				dir = bidi_dominant(types + a, i - a);
				if (dir == FRIBIDI_PAR_ON)
					dir = base;
			}
			bidi_layout_run(str + a, col + a, i - a, dir, width,
			    bl, &v);
		}
		if (i < n && bidi_is_border(str[i])) {
			memset(bl->rtl + col[i], !!FRIBIDI_IS_RTL(base),
			    width[col[i]]);
			for (w = 0; w < width[col[i]]; w++)
				bl->v2l[v++] = col[i] + w;
			a = ++i;
		} else
			a = i;
		if (i == n)
			break;
	}

	free(types);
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
	free(bl->rtl);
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
bidi_get_line(struct screen *s, u_int py, int flags, const u_int *split,
    u_int nsplit)
{
	struct bidi_line	 bl;
	struct grid		*gd;
	struct grid_cell	 gc;
	u_int			 v, x;

	bidi_layout(s, py, flags, split, nsplit, &bl);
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
	bidi_layout(s, py, flags, NULL, 0, &bl);
	for (v = 0; v < bl.sx; v++) {
		if (bl.v2l[v] == x)
			break;
	}
	bidi_free(&bl);
	return (v);
}

/*
 * Is logical column x of line py in a right-to-left paragraph? A column after
 * the line counts as the last one.
 */
static int
bidi_is_rtl(struct screen *s, u_int py, int flags, u_int x)
{
	struct bidi_line	bl;
	u_int			sx = screen_size_x(s);
	int			rtl;

	if (sx == 0)
		return (0);
	if (x >= sx)
		x = sx - 1;
	bidi_layout(s, py, flags, NULL, 0, &bl);
	rtl = bl.rtl[x];
	bidi_free(&bl);
	return (rtl);
}

/* Return the logical column shown at visual column v of line py. */
u_int
bidi_to_logical(struct screen *s, u_int py, int flags, u_int v)
{
	struct bidi_line	bl;
	u_int			x;

	if (v >= screen_size_x(s))
		return (v);
	bidi_layout(s, py, flags, NULL, 0, &bl);
	x = bl.v2l[v];
	bidi_free(&bl);
	return (x);
}
#else
static int
bidi_is_rtl(__unused struct screen *s, __unused u_int py, __unused int flags,
    __unused u_int x)
{
	return (0);
}

int
window_pane_bidi(__unused struct window_pane *wp, __unused struct screen *s)
{
	return (0);
}

struct grid *
bidi_get_line(__unused struct screen *s, __unused u_int py,
    __unused int flags, __unused const u_int *split, __unused u_int nsplit)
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

/*
 * Return the key to send to a pane for one pressed on client c (NULL if it was
 * not pressed). With bidi-swap-arrows, Left and Right are swapped while the
 * cursor is in right-to-left text that the client shows laid out.
 */
key_code
window_pane_bidi_key(struct window_pane *wp, struct client *c, key_code key)
{
	struct screen	*s = wp->screen;
	key_code	 onlykey = key & KEYC_MASK_KEY;
	int		 flags;

	if (c == NULL || (onlykey != KEYC_LEFT && onlykey != KEYC_RIGHT))
		return (key);
	if (!options_get_number(wp->options, "bidi-swap-arrows") ||
	    !tty_has_bidi(&c->tty))
		return (key);
	flags = window_pane_bidi(wp, s);
	if (flags == 0 || !bidi_is_rtl(s, s->cy, flags, s->cx))
		return (key);
	onlykey = (onlykey == KEYC_LEFT) ? KEYC_RIGHT : KEYC_LEFT;
	return ((key & ~KEYC_MASK_KEY) | onlykey);
}
