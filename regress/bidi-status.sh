#!/bin/sh
# shellcheck disable=SC1091,SC2086

# Test how a client whose terminal is in explicit bidi mode (the bidi feature)
# shows the status line, the side status column and pane border status lines:
# right-to-left runs are reordered in place with a left-to-right base, each
# style range is laid out on its own so neighbouring window names stay put,
# bidi-layout off turns the layout off, and a terminal without the bidi
# feature is written as today.
#
# An inner tmux client runs in a pane of an outer tmux, which answers its mode
# query (so it gets the bidi feature); the outer pane shows what the client
# wrote.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"

. ./regress-common.inc

GO=$(mktemp -u)
trap 'rm -f "$GO"; $TMUX kill-server 2>/dev/null; $TMUX2 kill-server 2>/dev/null' \
	0 1 15

exit_status=0

fail() {
	echo "[FAIL] $*"
	exit_status=1
}

HE='שלום'
HE2='עולם'
# Visual order of each word, laid out in place.
HEV='םולש'
HE2V='םלוע'

# start [features]
#   Start an inner session and attach a client to it from an outer pane.
#   features, if given, is a terminal-features entry set before the attach.
start() {
	stop_servers
	rm -f "$GO"
	$TMUX2 new -d -x40 -y6 "exec sleep 100" || exit 1
	$TMUX2 set -g status-interval 0 || exit 1
	$TMUX2 set -g status-left '' || exit 1
	$TMUX2 set -g status-right '' || exit 1
	if [ -n "$1" ]; then
		$TMUX2 set -as terminal-features "$1" || exit 1
	fi
	$TMUX new -d -x40 -y6 "while [ ! -e '$GO' ]; do sleep 0.01; done; TMUX= exec $TMUX2 attach" ||
		exit 1
	$TMUX set -g status off || exit 1
	touch "$GO"
	wait_for_clients 1 $TMUX2 || exit 1
}

# line <n>
#   Line n of what the outer pane shows.
line() {
	$TMUX capturep -p -t0:0.0 | sed -n "$(($1 + 1))p"
}

# check_prefix <case> <n> <expected>
#   The shown line starts with the expected text.
check_prefix() {
	wait_until prefix_is "$2" "$3" 2>/dev/null
	got=$(line "$2")
	case "$got" in
	"$3"*)
		[ -n "$VERBOSE" ] && echo "[PASS] $1"
		;;
	*)
		fail "$1: line $2 is '$got', expected prefix '$3'"
		;;
	esac
}

# shellcheck disable=SC2329 # invoked by wait_until
prefix_is() {
	got=$(line "$1")
	case "$got" in
	"$2"*)
		return 0
		;;
	esac
	return 1
}

# check_has <case> <n> <expected>
#   The shown line contains the expected text.
check_has() {
	wait_until line_has "$2" "$3" 2>/dev/null
	got=$(line "$2")
	case "$got" in
	*"$3"*)
		[ -n "$VERBOSE" ] && echo "[PASS] $1"
		;;
	*)
		fail "$1: line $2 is '$got', expected to contain '$3'"
		;;
	esac
}

# shellcheck disable=SC2329 # invoked by wait_until
line_has() {
	got=$(line "$1")
	case "$got" in
	*"$2"*)
		return 0
		;;
	esac
	return 1
}

start
$TMUX2 set -p -t:.0 bidi-layout on || exit 1
if [ "$($TMUX2 display -p -t:.0 '#{pane_bidi_layout}')" != 1 ]; then
	echo "tmux built without FriBidi: skipped"
	exit 0
fi
$TMUX2 set -pu -t:.0 bidi-layout || exit 1

# 1. A Hebrew window name in the status line is laid out in place and stays
#    left aligned.
$TMUX2 rename-window "$HE" || exit 1
$TMUX2 set -g status-format[0] '#[range=window|#{window_index}]#W' || exit 1
check_prefix "status Hebrew name" 5 "$HEV"

# 2. The same name in a side status column.
$TMUX2 set -g status off || exit 1
$TMUX2 set -g side-status left || exit 1
$TMUX2 set -g side-status-width 12 || exit 1
$TMUX2 set -g side-status-format '#[range=window|#{window_index}]#W' || exit 1
check_prefix "side status Hebrew name" 0 "$HEV"

# 2b. On the right the separator is column 0, so range edges are shifted by
#     one. Two Hebrew names in separate ranges must still stay in order.
$TMUX2 new-window -n "$HE2" || exit 1
$TMUX2 select-window -t:0 || exit 1
$TMUX2 set -g side-status right || exit 1
$TMUX2 set -g side-status-format \
	"#[range=window|0]$HE#[norange] #[range=window|1]$HE2" || exit 1
check_has "side status right adjacent names" 0 "$HEV $HE2V"

# 3. A pane border status line. The B: prefix distinguishes this line from
#    the previous side-status frame, which also contained the visual name.
$TMUX2 set -g side-status off || exit 1
$TMUX2 set -g pane-border-status top || exit 1
$TMUX2 set -g pane-border-format 'B:#W' || exit 1
check_has "pane border status" 0 "B:$HEV"

# 4. Two adjacent Hebrew window names in separate ranges stay in order.
#    Without the range split they are one right-to-left run and swap.
$TMUX2 set -g pane-border-status off || exit 1
$TMUX2 set -g status on || exit 1
$TMUX2 select-window -t:0 || exit 1
$TMUX2 set -g status-format[0] \
	"#[range=window|0]$HE#[norange] #[range=window|1]$HE2" || exit 1
check_prefix "adjacent Hebrew names" 5 "$HEV $HE2V"

# 4b. A message overlays one status line. The other line still shows the
#     window names, so its ranges must still keep those names in order.
$TMUX2 set -g status 2 || exit 1
$TMUX2 set -g status-format[1] \
	"#[range=window|0]$HE#[norange] #[range=window|1]$HE2" || exit 1
check_prefix "status line 1 adjacent names" 5 "$HEV $HE2V"
$TMUX2 display-message -d 5000 'hello' || exit 1
check_prefix "message keeps other status line" 5 "$HEV $HE2V"
$TMUX2 set -g status on || exit 1

# 5. A mixed Latin and Hebrew row stays left aligned.
$TMUX2 set -g status-format[0] "abc $HE" || exit 1
check_prefix "mixed row left aligned" 5 "abc $HEV"

# 6. bidi-layout off on the current window leaves the status line as written.
$TMUX2 set -g status-format[0] '#[range=window|#{window_index}]#W' || exit 1
$TMUX2 set -w -t:0 bidi-layout off || exit 1
check_prefix "bidi-layout off" 5 "$HE"
$TMUX2 set -wu -t:0 bidi-layout || exit 1
check_prefix "bidi-layout back to app" 5 "$HEV"

# 7. A terminal without the bidi feature is written as today.
start '*:bidi@'
$TMUX2 rename-window "$HE" || exit 1
$TMUX2 set -g status-format[0] '#[range=window|#{window_index}]#W' || exit 1
check_prefix "no bidi feature" 5 "$HE"

exit $exit_status
