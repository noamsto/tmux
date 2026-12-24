#!/bin/sh

# The cursor of a client panned across a window larger than it is hidden
# only by a floating pane covering the cursor's window position, not one
# covering the cursor's client position.

PATH=/bin:/usr/bin

. ./regress-common.inc

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"
trap 'stop_servers' 0
trap 'exit 1' 1 2 15

# The pane's cursor is at window column 70, row 2.
$TMUX2 new-session -d -x120 -y10 "printf '\\033[3;71H'; exec cat" || exit 1
wait_for_output '70 2' $TMUX2 display -p '#{cursor_x} #{cursor_y}' || exit 1
$TMUX2 set -g window-size manual \; resize-window -x120 -y10 || exit 1
$TMUX new-session -d -x60 -y11 "$TMUX2 attach" || exit 1
wait_for_clients 1 $TMUX2 || exit 1

# Pan the client 40 columns right: the cursor is at client column 30.
$TMUX2 refresh-client -R 40 || exit 1

# A floating pane over window column 30 does not cover the cursor. The
# status line changes after the pane is created, so once it is seen, the
# client has had the cursor state with the pane.
$TMUX2 new-pane -d -x10 -y6 -X25 -Y0 'exec cat' || exit 1
$TMUX2 set -g status-right 'float-added' || exit 1
wait_for_text float-added $TMUX capture-pane -p || exit 1
[ "$($TMUX display -p '#{cursor_flag}')" = 1 ] || exit 1

# A floating pane over window column 70 does.
$TMUX2 kill-pane -t:.1 || exit 1
$TMUX2 new-pane -d -x10 -y6 -X65 -Y0 'exec cat' || exit 1
wait_for_output 0 $TMUX display -p '#{cursor_flag}' || exit 1

exit 0
