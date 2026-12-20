#!/bin/sh

# Verify inline images (SIXEL, Kitty graphics, and text fallback) in panes
# laid out by bidi (BDSM on vs off, LTR and RTL) on a client with the bidi
# terminal feature.

PATH=/bin:/usr/bin
TERM=screen
export TERM
[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)

python3 -B - "$TEST_TMUX" <<'PY'
import sys
from image_test import image_test, sixel, kitty, check_image
from image_terminal import Terminal
from image_kitty import KittyTerminal

tmux = sys.argv[1]

palette = [(100, 0, 0), (0, 100, 0)]
rgb = [(255, 0, 0), (0, 255, 0)]
pixels = [0 if x < 8 else 1 for y in range(16) for x in range(16)]
expected = [rgb[c] for c in pixels]
wire = sixel(16, 16, palette, pixels)


def check_bidi_support(test):
    """Skip if tmux was built without FriBidi."""
    test.run('set-option', '-p', 'bidi-layout', 'on')
    if test.run('display-message', '-p', '#{pane_bidi_layout}') != '1':
        sys.exit(101)
    test.run('set-option', '-pu', 'bidi-layout')


def attach_bidi(test, graphical=True, kitty_graphics=False):
    test.run('set-option', '-as', 'terminal-features', '*:bidi')
    return test.attach(graphical=graphical, kitty_graphics=kitty_graphics)


# 1. SIXEL graphical backend: BDSM off vs on (LTR and RTL), emit and redraw.
with image_test(tmux) as test:
    check_bidi_support(test)
    client = attach_bidi(test, graphical=True)

    # BDSM off (baseline).
    test.emit(wire)
    assert test.run('display-message', '-p', '#{pane_bidi_layout}') == '0'
    assert len(client.images()) == 1
    check_image(client.images()[0], 16, 16, expected)
    test.redraw()
    assert len(client.images()) == 1
    check_image(client.images()[0], 16, 16, expected)

    # BDSM on, LTR.
    test.emit(b'\033[2J\033[H\033[8h' + wire)
    assert test.run('display-message', '-p', '#{pane_bidi_layout}') == '1'
    assert len(client.images()) >= 1
    check_image(client.images()[-1], 16, 16, expected)
    test.redraw()
    assert len(client.images()) == 1
    check_image(client.images()[0], 16, 16, expected)
    term = Terminal()
    term.feed(client.data)
    assert min(x for x, _ in term.pixels) == 0

    # BDSM on, RTL with Hebrew text before the image: text is laid out at the
    # right edge while the image stays at its logical column (5..6).
    test.emit(b'\033[2J\033[H\033[8h\033[2 k' + 'שלום '.encode() + wire)
    test.redraw()
    assert len(client.images()) == 1
    check_image(client.images()[0], 16, 16, expected)
    term = Terminal()
    term.feed(client.data)
    assert min(x for x, _ in term.pixels) == 5 * 8
    assert max(x for x, _ in term.pixels) == 7 * 8 - 1
    line0 = ''.join(term.cells.get((x, 0), (' ',))[0] for x in range(40))
    assert line0.endswith('םולש'), repr(line0)


# 2. Kitty graphics backend: BDSM off vs on (LTR and RTL), emit and redraw.
kitty_wire = kitty('a=T,f=24,s=2,v=2,c=2,r=1', bytes([255, 0, 0] * 4))
with image_test(tmux) as test:
    check_bidi_support(test)
    client = attach_bidi(test, graphical=True, kitty_graphics=True)
    term = KittyTerminal()

    def expected_rect(col):
        return {(col * 8 + xx, yy): (255, 0, 0)
            for yy in range(16) for xx in range(16)}

    test.emit(kitty_wire)
    term.feed(client.data)
    term.check(expected_rect(0))
    test.redraw()
    term.feed(client.data)
    term.check(expected_rect(0))

    test.emit(b'\033[2J\033[H\033[8h' + kitty_wire)
    assert test.run('display-message', '-p', '#{pane_bidi_layout}') == '1'
    term.feed(client.data)
    term.check(expected_rect(0))
    test.redraw()
    term.feed(client.data)
    term.check(expected_rect(0))

    # RTL with Hebrew text before the Kitty image: text at right edge, image at
    # logical columns 5..6.
    test.emit(b'\033[2J\033[H\033[8h\033[2 k' + 'שלום '.encode() + kitty_wire)
    term.feed(client.data)
    test.redraw()
    term.feed(client.data)
    term.check(expected_rect(5))
    line0 = ''.join(term.cells.get((x, 0), (' ',))[0] for x in range(40))
    assert line0.endswith('םולש'), repr(line0)


# 3. Text fallback backend: BDSM off vs on (LTR, offset empty collection,
#    RTL with Hebrew text, and RTL where an ASCII run overlaps the image).
fb_wire = sixel(16, 16, [(100, 0, 0), (0, 0, 100)],
    [y >= 8 for y in range(16) for x in range(16)])
with image_test(tmux) as test:
    check_bidi_support(test)
    test.run('set-option', '-as', 'terminal-features', 'screen-256color:RGB')
    client = attach_bidi(test, graphical=False)

    # BDSM off (baseline).
    test.emit(fb_wire)
    assert not client.images()
    test.redraw()
    term = Terminal()
    term.feed(client.data)
    for col in (0, 1):
        ch, fg, bg, bold = term.cells[col, 0]
        assert ch == '\u2584' and not bold, (col, ch, bold)
        assert (fg, bg) == ((0, 0, 255), (255, 0, 0)), (col, fg, bg)

    # BDSM on, LTR at column 0.
    test.emit(b'\033[2J\033[H\033[8h' + fb_wire)
    assert test.run('display-message', '-p', '#{pane_bidi_layout}') == '1'
    assert b'\xe2\x96\x84' in client.data, 'missing fallback emit with BDSM on'
    test.redraw()
    term = Terminal()
    term.feed(client.data)
    for col in (0, 1):
        ch, fg, bg, bold = term.cells[col, 0]
        assert ch == '\u2584' and not bold, (col, ch, bold)
        assert (fg, bg) == ((0, 0, 255), (255, 0, 0)), (col, fg, bg)

    # BDSM on, LTR with leading spaces (exercises empty-cell collection guard).
    test.emit(b'\033[2J\033[H\033[8h\033[1;6H' + fb_wire)
    test.redraw()
    term = Terminal()
    term.feed(client.data)
    for col in (5, 6):
        ch, fg, bg, bold = term.cells[col, 0]
        assert ch == '\u2584' and not bold, (col, ch, bold)
        assert (fg, bg) == ((0, 0, 255), (255, 0, 0)), (col, fg, bg)

    # BDSM on, RTL with Hebrew text before the image.
    test.emit(b'\033[2J\033[H\033[8h\033[2 k' + 'שלום '.encode() + fb_wire)
    test.redraw()
    term = Terminal()
    term.feed(client.data)
    for col in (5, 6):
        ch, fg, bg, bold = term.cells[col, 0]
        assert ch == '\u2584' and not bold, (col, ch, bold)
        assert (fg, bg) == ((0, 0, 255), (255, 0, 0)), (col, fg, bg)
    line0 = ''.join(term.cells.get((x, 0), (' ',))[0] for x in range(40))
    assert line0.endswith('םולש'), repr(line0)

    # BDSM on, RTL where a long ASCII run is visually placed over the image's
    # logical columns (exercises tty_draw_line_collect guard).
    # Place image at columns 34..35, then move to column 0 and write 20 ASCII
    # chars in an RTL paragraph so visual columns 20..39 hold the ASCII run.
    test.emit(b'\033[2J\033[H\033[8h\033[2 k\033[1;35H' + fb_wire +
        b'\033[1;1H' + b'A' * 20 + b'\033[2;1H')
    test.redraw()
    term = Terminal()
    term.feed(client.data)
    for col in (34, 35):
        ch, fg, bg, bold = term.cells[col, 0]
        assert ch == '\u2584' and not bold, (col, ch, bold)
        assert (fg, bg) == ((0, 0, 255), (255, 0, 0)), (col, fg, bg)
    for col in (20, 33, 36, 39):
        assert term.cells[col, 0][0] == 'A', (col, term.cells.get((col, 0)))

    # BDSM on, RTL where a tab (GRID_FLAG_TAB, width 8) spans across the
    # image's logical columns (34..35) in visual order.
    test.emit(b'\033[2J\033[H\033[8h\033[2 k\033[1;35H' + fb_wire +
        b'\033[1;1H\tA\033[2;1H')
    test.redraw()
    term = Terminal()
    term.feed(client.data)
    for col in (34, 35):
        ch, fg, bg, bold = term.cells[col, 0]
        assert ch == '\u2584' and not bold, (col, ch, bold)
        assert (fg, bg) == ((0, 0, 255), (255, 0, 0)), (col, fg, bg)

    # BDSM on, RTL where a wide (width-2) character's continuation column
    # lands on the image's logical column (35..36).
    test.emit(b'\033[2J\033[H\033[8h\033[2 k\033[1;36H' + fb_wire +
        b'\033[1;1HA' + ('中' * 10).encode() + b'\033[2;1H')
    test.redraw()
    term = Terminal()
    term.feed(client.data)
    for col in (35, 36):
        ch, fg, bg, bold = term.cells[col, 0]
        assert ch == '\u2584' and not bold, (col, ch, bold)
        assert (fg, bg) == ((0, 0, 255), (255, 0, 0)), (col, fg, bg)
PY
