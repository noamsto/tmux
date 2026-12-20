#!/bin/sh
# shellcheck disable=SC1091,SC2086

# Test when a client lays out bidi panes: only after its terminal answers the
# bidi mode query (DECRQM for mode 8) with a mode it can be in explicitly, or
# when the bidi terminal feature is forced. It then puts the terminal in
# explicit mode (CSI 8 l) and nothing it wrote before is laid out. With no
# reply (or a reply after the query timed out, which is consumed), or with the
# feature removed (bidi@), it writes panes as they are and no bidi controls. A
# terminal that was in implicit mode is put back in it on detach.
#
# An inner tmux client runs in a pane of an outer tmux, which answers the
# query unless its server is stopped; the bytes the client writes are
# captured from the outer pane.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"

. ./regress-common.inc

RAW=$(mktemp)
SGR=$(mktemp)
KEYS=$(mktemp)
GO=$(mktemp -u)
STOPPED=
trap '[ -n "$STOPPED" ] && kill -CONT "$STOPPED"; rm -f "$RAW" "$SGR" "$KEYS" "$GO"; $TMUX kill-server 2>/dev/null; $TMUX2 kill-server 2>/dev/null' \
	0 1 15

exit_status=0
ESC=$(printf '\033')

fail() {
	echo "[FAIL] $*"
	exit_status=1
}

HE='שלום'
# An RTL bidi pane; anything sent to it as keys is saved in $KEYS.
PANE="printf '\\033[8h\\033[2 k$HE abc'; stty raw -echo; exec cat -v >'$KEYS'"
LOGICAL="$HE abc"
VISUAL="$(printf '%32s' '')abc םולש"

# start <features> <outer setup> [stop]
#   Start an inner session with the bidi pane and the given terminal-features
#   entry, then attach a client to it from an outer pane that first prints
#   the outer setup. With stop, the outer server is stopped while the client
#   attaches, until its queries have timed out.
start() {
	stop_servers
	: >"$RAW"
	: >"$KEYS"
	rm -f "$GO"
	$TMUX2 new -d -x40 -y3 "$PANE" || exit 1
	$TMUX2 set -g status off || exit 1
	if [ -n "$KEEP_SCREEN" ]; then
		$TMUX2 set -g clear-on-attach off || exit 1
	fi
	if [ -n "$1" ]; then
		$TMUX2 set -as terminal-features "$1" || exit 1
	fi
	$TMUX new -d -x40 -y3 "printf '$2'; while [ ! -e '$GO' ]; do sleep 0.01; done; TMUX= exec $TMUX2 attach" ||
		exit 1
	$TMUX set -g status off || exit 1
	$TMUX pipe-pane -O -t0:0.0 "cat >>'$RAW'" || exit 1
	if [ -n "$3" ]; then
		STOPPED=$($TMUX display -p '#{pid}')
		kill -STOP "$STOPPED"
		touch "$GO"
		wait_for_clients 1 $TMUX2 || exit 1
		sleep 6
		kill -CONT "$STOPPED"
		STOPPED=
	else
		touch "$GO"
		wait_for_clients 1 $TMUX2 || exit 1
	fi
}

# shown <case> <expected line 0>
shown() {
	if wait_for_output "$2" $TMUX capturep -p -t0:0.0 -S0 -E0 2>/dev/null; then
		[ -n "$VERBOSE" ] && echo "[PASS] $1"
	else
		fail "$1: shows '$($TMUX capturep -p -t0:0.0 -S0 -E0)'"
	fi
}

# offset <printf string>
#   The byte offset of the first string in the captured bytes (SGR removed),
#   or nothing.
offset() {
	sed "s/$ESC\[[0-9;]*m//g" "$RAW" >"$SGR"
	LC_ALL=C grep -abo -F -- "$(printf '%b' "$1")" "$SGR" | sed -n '1s/:.*//p'
}

# last <printf string>
#   The byte offset of the last string, or nothing.
last() {
	sed "s/$ESC\[[0-9;]*m//g" "$RAW" >"$SGR"
	LC_ALL=C grep -abo -F -- "$(printf '%b' "$1")" "$SGR" | sed -n '$s/:.*//p'
}

# has <case> <yes|no> <printf string>
has() {
	sleep 0.5
	if [ -n "$(offset "$3")" ]; then
		found=yes
	else
		found=no
	fi
	if [ "$found" = "$2" ]; then
		[ -n "$VERBOSE" ] && echo "[PASS] $1"
	else
		fail "$1: bytes $3 found: $found"
	fi
}

# feature <case> <yes|no>
#   Whether the client has the bidi feature.
feature() {
	case ",$($TMUX2 list-clients -F '#{client_termfeatures}')," in
	*,bidi,*)
		found=yes
		;;
	*)
		found=no
		;;
	esac
	if [ "$found" = "$2" ]; then
		[ -n "$VERBOSE" ] && echo "[PASS] $1"
	else
		fail "$1: bidi feature: $found"
	fi
}

$TMUX2 new -d "sleep 10" || exit 1
$TMUX2 set -p bidi-layout on || exit 1
[ "$($TMUX2 show -pv bidi-layout)" = on ] || exit 1
if [ "$($TMUX2 display -p '#{pane_bidi_layout}')" != 1 ]; then
	exit 101
fi

# 1. The terminal answers (outer tmux, BDSM reset: Ps 2): explicit mode, then
#    the line laid out; what was drawn before the reply is as written; nothing
#    is restored on detach.
start "" ""
shown "reply: laid out" "$VISUAL"
feature "reply: feature" yes
sleep 0.5
before=$(offset "$LOGICAL")
mode=$(offset '\033[8l')
after=$(offset 'abc \327\235\327\225\327\234\327\251')
if [ -z "$mode" ] || [ -z "$after" ] || [ "$mode" -gt "$after" ]; then
	fail "reply: explicit mode ($mode) not before the laid out line ($after)"
elif [ -n "$before" ] && [ "$before" -gt "$mode" ]; then
	fail "reply: line as written ($before) after explicit mode ($mode)"
fi
$TMUX2 detach || exit 1
sleep 0.5
has "reply 2: no implicit mode on detach" no '\033[8h'

# 2. No reply before the query times out: written as it is, no bidi
#    controls, and the late reply is not taken as keys.
start "" "" stop
shown "no reply: as written" "$LOGICAL"
sleep 1
feature "no reply: feature" no
has "no reply: no explicit mode" no '\033[8l'
has "no reply: no implicit mode" no '\033[8h'
if grep -q '\[8;' "$KEYS"; then
	fail "no reply: late reply sent to the pane as '$(cat "$KEYS")'"
fi

# 3. The feature forced, with no reply: explicit mode and laid out.
start "*:bidi" "" stop
shown "forced: laid out" "$VISUAL"
feature "forced: feature" yes
has "forced: explicit mode" yes '\033[8l'

# 4. The feature removed, with a reply: as written, no bidi controls.
start "*:bidi@" ""
shown "removed: as written" "$LOGICAL"
sleep 1
feature "removed: feature" no
has "removed: no explicit mode" no '\033[8l'

# 5. A terminal in implicit mode (Ps 1) is put back in it on detach. The outer
#    pane keeps the mode only on its main screen, so the client does not
#    switch to the alternate screen.
KEEP_SCREEN=1
start "" '\033[8h'
shown "reply 1: laid out" "$VISUAL"
$TMUX2 detach || exit 1
sleep 0.5
mode=$(offset '\033[8l')
restore=$(last '\033[8h')
if [ -z "$mode" ] || [ -z "$restore" ] || [ "$restore" -lt "$mode" ]; then
	fail "reply 1: explicit ($mode) then implicit ($restore) mode"
elif [ -n "$VERBOSE" ]; then
	echo "[PASS] reply 1: implicit mode on detach"
fi

# 6. The same with the feature forced: the mode is asked before it is reset.
start "*:bidi" '\033[8h'
shown "forced, reply 1: laid out" "$VISUAL"
$TMUX2 detach || exit 1
sleep 0.5
mode=$(offset '\033[8l')
restore=$(last '\033[8h')
if [ -z "$mode" ] || [ -z "$restore" ] || [ "$restore" -lt "$mode" ]; then
	fail "forced, reply 1: explicit ($mode) then implicit ($restore) mode"
elif [ -n "$VERBOSE" ]; then
	echo "[PASS] forced, reply 1: implicit mode on detach"
fi

exit $exit_status
