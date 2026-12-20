#!/bin/sh

# Scroll layout: columns keep their widths on a strip wider than the client,
# and each client's view follows the active pane on its own.

PATH=/bin:/usr/bin

. ./regress-common.inc

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"
trap 'stop_servers' 0
trap 'exit 1' 1 2 15

panes()
{
	$TMUX2 list-panes -t main -F '#{pane_left}+#{pane_width}' | tr '\n' ' '
}

client()
{
	$TMUX2 list-clients -F '#{client_width} #{client_name}' |
	    awk -v w="$1" '$1 == w { print $2 }'
}

offset()
{
	$TMUX2 display -c "$1" -p '#{scroll_layout_offset}'
}

check()
{
	wait_for_output "$@" || { echo "expected $1 from: $*"; exit 1; }
}

# Without the option, a split shares the window as before.
$TMUX2 new -d -x80 -y10 -s off 'exec cat' || exit 1
$TMUX2 split -h -t off 'exec cat' || exit 1
check '0+40 41+39 ' sh -c \
    "$TMUX2 list-panes -t off -F '#{pane_left}+#{pane_width}' | tr '\n' ' '"

$TMUX2 new -d -x80 -y10 -s main 'exec cat' || exit 1
$TMUX2 set -g window-size largest \; set -g scroll-layout on || exit 1
$TMUX new -d -x80 -y11 -s a "$TMUX2 attach -t main" || exit 1
wait_for_clients 1 $TMUX2 || exit 1
A=$(client 80)
[ -n "$A" ] || exit 1

# Each new column is 50% of the view (39 cells with its border), the window
# grows and the view shows the new column.
for i in 1 2 3 4; do
	$TMUX2 split -h -t main 'exec cat' || exit 1
	check $((80 + 40 * i)) $TMUX2 display -t main -p '#{window_width}'
	check $((40 * i)) offset "$A"
done
check '0+80 81+39 121+39 161+39 201+39 ' panes
check '3 0' $TMUX2 display -c "$A" -p \
    '#{scroll_layout_left} #{scroll_layout_right}'

# Focus moves pan as little as possible and stop at the strip ends.
for expected in 160 121 81 0 0; do
	$TMUX2 scroll-column -t main -L || exit 1
	check $expected offset "$A"
done
$TMUX2 scroll-column -t main -R || exit 1
check 40 offset "$A"

# Centre once, then always.
$TMUX2 scroll-column -t main -c || exit 1
check 60 offset "$A"
$TMUX2 set -g scroll-layout-centre on || exit 1
for pane in 3:140 0:0 4:160; do
	$TMUX2 select-pane -t "main:.${pane%:*}" || exit 1
	check "${pane#*:}" offset "$A"
done
$TMUX2 set -g scroll-layout-centre off || exit 1

# Width presets 33%,50%,67% of 80 are 25, 39 and 53 cells.
$TMUX2 select-pane -t main:.2 || exit 1
for width in 53 25 39; do
	$TMUX2 scroll-column -t main -w || exit 1
	check "$width" $TMUX2 display -t main:.2 -p '#{pane_width}'
done
$TMUX2 scroll-column -t main -W || exit 1
check 25 $TMUX2 display -t main:.2 -p '#{pane_width}'
check 226 $TMUX2 display -t main -p '#{window_width}'
$TMUX2 scroll-column -t main -w || exit 1
check '0+80 81+39 121+39 161+39 201+39 ' panes

# Resizing a column changes only that column and the strip.
$TMUX2 resize-pane -t main:.2 -R 5 || exit 1
check '0+80 81+39 121+44 166+39 206+39 ' panes
$TMUX2 resize-pane -t main:.2 -x 39 || exit 1
check '0+80 81+39 121+39 161+39 201+39 ' panes

# A second, narrower client keeps its own view.
$TMUX2 select-pane -t main:.4 || exit 1
check 160 offset "$A"
$TMUX new -d -x60 -y11 -s b "$TMUX2 attach -t main" || exit 1
wait_for_clients 2 $TMUX2 || exit 1
B=$(client 60)
[ -n "$B" ] || exit 1
check 180 offset "$B"
$TMUX2 refresh-client -t "$B" -L 30 || exit 1
check 150 offset "$B"
check 160 offset "$A"
$TMUX2 select-pane -t main:.0 || exit 1
check 0 offset "$A"
check 0 offset "$B"
$TMUX kill-session -t b || exit 1
wait_for_clients 1 $TMUX2 || exit 1

# Killing a column shrinks the strip.
$TMUX2 kill-pane -t main:.4 || exit 1
check 200 $TMUX2 display -t main -p '#{window_width}'
check '0+80 81+39 121+39 161+39 ' panes

# Moving a column keeps the widths and the view follows it.
$TMUX2 select-pane -t main:.1 || exit 1
check 40 offset "$A"
$TMUX2 scroll-column -t main -r || exit 1
check '0+80 121+39 81+39 161+39 ' panes
check 80 offset "$A"
$TMUX2 scroll-column -t main -l || exit 1
check '0+80 81+39 121+39 161+39 ' panes
check 80 offset "$A"

# Floating a column's only pane removes the column; tiling it again puts
# it back at the default width.
$TMUX2 break-pane -W -s main:.1 || exit 1
check 160 $TMUX2 display -t main -p '#{window_width}'
$TMUX2 join-pane -s main:.1 -t main:.1 || exit 1
check '0+80 81+39 121+39 161+39 ' panes

# A split percentage includes the border, as for the options.
$TMUX2 split -h -t main:.0 -l 50% 'exec cat' || exit 1
check '0+80 81+39 121+39 161+39 201+39 ' panes
$TMUX2 kill-pane -t main:.1 || exit 1
check '0+80 81+39 121+39 161+39 ' panes

# A zoomed pane is as wide as the view, follows the view's width, and the
# strip is left alone.
$TMUX2 set -g @resized 0 \; set-hook -g window-resized 'set -g @resized 1' ||
    exit 1
$TMUX2 resize-pane -t main:.1 -Z || exit 1
check '1 80 200' $TMUX2 display -t main:.1 -p \
    '#{window_zoomed_flag} #{pane_width} #{window_width}'
$TMUX2 set -g status-left 'zoomed' || exit 1
wait_for_text zoomed $TMUX capture-pane -p -t a || exit 1
check '1 200' $TMUX2 display -t main -p '#{window_zoomed_flag} #{window_width}'
check 0 $TMUX2 show -gv @resized
$TMUX resize-window -t a -x 70 || exit 1
check '1 70 200' $TMUX2 display -t main:.1 -p \
    '#{window_zoomed_flag} #{pane_width} #{window_width}'
$TMUX resize-window -t a -x 80 || exit 1
check '1 80 200' $TMUX2 display -t main:.1 -p \
    '#{window_zoomed_flag} #{pane_width} #{window_width}'
$TMUX2 resize-pane -t main:.1 -Z || exit 1
check '0+80 81+39 121+39 161+39 ' panes

# The hook does fire when the strip changes.
$TMUX2 resize-pane -t main:.1 -R 1 || exit 1
check 1 $TMUX2 show -gv @resized
$TMUX2 resize-pane -t main:.1 -L 1 || exit 1
check '0+80 81+39 121+39 161+39 ' panes

# A new floating pane appears in the client's view.
$TMUX2 select-pane -t main:.3 || exit 1
check 120 offset "$A"
$TMUX2 new-pane -t main 'exec cat' || exit 1
check '1 124' $TMUX2 display -t main -p '#{pane_floating_flag} #{pane_left}'
check 120 offset "$A"
$TMUX2 kill-pane -t main || exit 1

# Without the option, the window is the client's width again.
$TMUX2 set -g scroll-layout off || exit 1
check 80 $TMUX2 display -t main -p '#{window_width}'
check 0 offset "$A"

exit 0
