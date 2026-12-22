#!/bin/sh
# shellcheck disable=SC1091,SC2086

# Test the bidi-swap-arrows option: Left and Right pressed on a client that
# shows the pane laid out are swapped while the cursor is in right-to-left
# text, with any modifiers, and are otherwise sent as they are.
#
# An inner tmux client runs in a pane of an outer tmux, which answers its mode
# query (so it gets the bidi feature); keys sent to the outer pane are typed on
# the inner client, and the inner pane saves what it receives.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"

. ./regress-common.inc

KEYS=$(mktemp)
KEYS2=$(mktemp)
GO=$(mktemp -u)
trap 'rm -f "$KEYS" "$KEYS2" "$GO"; $TMUX kill-server 2>/dev/null; $TMUX2 kill-server 2>/dev/null' \
	0 1 15

exit_status=0

fail() {
	echo "[FAIL] $*"
	exit_status=1
}

HE='שלום'
SHOWN='םולש'

# pane <printf string> <file>
#   The command for a pane that writes the string and then saves what it is
#   sent in the file.
pane() {
	echo "stty raw -echo; printf '$1'; exec cat -vu >>'$2'"
}

# A right-to-left line of a pane in the bidi mode, and a left-to-right one.
RTL_LINE="\\033[8h\\033[2 k$HE abc"
LTR_LINE="abc $HE"

# start <printf string> [features]
#   Start an inner session with a pane showing the string, laid out with
#   bidi-layout on, and attach a client to it from an outer pane with the
#   given terminal-features entry.
start() {
	stop_servers
	: >"$KEYS"
	rm -f "$GO"
	$TMUX2 new -d -x40 -y3 "$(pane "$1" "$KEYS")" || exit 1
	$TMUX2 set -g status off || exit 1
	# Arrows typed in one burst must not be taken for a paste.
	$TMUX2 set -g assume-paste-time 0 || exit 1
	$TMUX2 set -p bidi-layout on || exit 1
	if [ -n "$2" ]; then
		$TMUX2 set -as terminal-features "$2" || exit 1
	fi
	$TMUX new -d -x40 -y3 "while [ ! -e '$GO' ]; do sleep 0.01; done; TMUX= exec $TMUX2 attach" ||
		exit 1
	$TMUX set -g status off || exit 1
	touch "$GO"
	wait_for_clients 1 $TMUX2 || exit 1
}

# shown <case> <text>
#   Wait for the outer pane to show the text, so the client has drawn the
#   pane and knows whether its terminal can be given laid out lines.
shown() {
	wait_for_text "$2" $TMUX capturep -p -t0:0.0 2>/dev/null ||
		fail "$1: shows '$($TMUX capturep -p -t0:0.0)', expected '$2'"
}

# received <case> <file> <expected>
received() {
	if wait_for_output "$3" cat "$2" 2>/dev/null; then
		[ -n "$VERBOSE" ] && echo "[PASS] $1"
	else
		fail "$1: pane received '$(cat "$2")', expected '$3'"
	fi
}

# typed <case> <expected> <key>...
#   Type the keys on the client, then z, and check what the pane receives.
typed() {
	name=$1
	expected=$2
	shift 2
	: >"$KEYS"
	$TMUX send -t0:0.0 "$@" z || exit 1
	received "$name" "$KEYS" "${expected}z"
}

# option <on|off>
option() {
	$TMUX2 set -p -t:.0 bidi-swap-arrows "$1" || exit 1
}

$TMUX2 new -d "sleep 10" || exit 1
$TMUX2 set -p bidi-layout on || exit 1
if [ "$($TMUX2 display -p '#{pane_bidi_layout}')" != 1 ]; then
	echo "tmux built without FriBidi: skipped"
	exit 0
fi

# 1. Off by default.
start "$RTL_LINE"
shown "RTL line" "$SHOWN"
[ "$($TMUX2 show -Apv -t:.0 bidi-swap-arrows)" = off ] ||
	fail "bidi-swap-arrows is not off by default"
typed "option off" '^[[D^[[C' Left Right

# 2. On, on a right-to-left line: Left and Right are swapped with any
#    modifiers, and no other key is changed.
option on
typed "RTL line" '^[[C^[[D' Left Right
typed "RTL line, modified" '^[[1;5C^[[1;5D^[[1;3C^[[1;2D' \
	C-Left C-Right M-Left S-Right
typed "RTL line, other keys" '^[[A^[[B^[[1~^[[4~' Up Down Home End

# 3. Keys run through send-keys: from the command line they are sent as given,
#    from a key binding or as typed on the client (-K) they are swapped.
: >"$KEYS"
$TMUX2 send -t:.0 Left Right z || exit 1
received "send-keys" "$KEYS" '^[[D^[[Cz'
$TMUX2 bind -n F2 send-keys Left || exit 1
typed "send-keys in a binding" '^[[C' F2
$TMUX2 bind -n F4 if-shell -F 1 'send-keys C-Left' || exit 1
typed "send-keys through if-shell" '^[[1;5C' F4
$TMUX2 bind -n Right send-keys || exit 1
typed "send-keys of the key pressed" '^[[D' Right
$TMUX2 unbind -n Right || exit 1
$TMUX2 set -g mouse on || exit 1
$TMUX2 bind -n MouseDown1Pane send-keys Left || exit 1
typed "send-keys in a mouse binding" '^[[D' -l "$(printf '\033[<0;1;1M')"
$TMUX2 set -g mouse off || exit 1
: >"$KEYS"
client=$($TMUX2 list-clients -F '#{client_name}')
$TMUX2 send -K -c "$client" Left z || exit 1
received "send-keys -K" "$KEYS" '^[[Cz'

# The second column of a wide character is part of its text.
start "$RTL_LINE 中\\033[1D"
option on
shown "wide character" "$SHOWN"
typed "cursor in a wide character" '^[[C' Left

# 4. A left-to-right line is left alone.
start "$LTR_LINE"
option on
shown "LTR line" "abc $SHOWN"
typed "LTR line" '^[[D^[[C' Left Right

# 5. A line without text takes the application's direction, and the swapped
#    keys are still sent as application cursor keys.
start "\\033[8h\\033[2 k\\033[?1h$HE\\r\\n"
option on
shown "empty line" "$SHOWN"
typed "empty RTL line, application cursor keys" '^[OC^[OD' Left Right

# 6. A pane that is not laid out is left alone.
start "$HE abc"
option on
shown "bidi-layout on" "abc $SHOWN"
$TMUX2 set -p -t:.0 bidi-layout off || exit 1
shown "bidi-layout off" "$HE abc"
typed "bidi-layout off" '^[[D^[[C' Left Right

# 7. A client whose terminal is not given laid out lines.
start "$RTL_LINE" "*:bidi@"
option on
shown "no bidi feature" "$HE abc"
typed "no bidi feature" '^[[D^[[C' Left Right

# 8. The direction of the text between box-drawing borders that holds the
#    cursor, on a line that is left to right.
TABLE="│ abc │ $HE עולם │"
start "$TABLE\\033[1;11H"
option on
shown "table, Hebrew cell" "$SHOWN"
typed "table, Hebrew cell" '^[[C^[[D' Left Right
start "$TABLE\\033[1;4H"
option on
shown "table, Latin cell" "$SHOWN"
typed "table, Latin cell" '^[[D^[[C' Left Right

# 9. A quoted field does not change the direction of its line.
start "abc \"$HE עולם\" x\\033[1;8H"
$TMUX2 set -p -t:.0 bidi-fields quotes || exit 1
option on
shown "quoted field" "$SHOWN"
typed "quoted field" '^[[D^[[C' Left Right

# 10. With synchronize-panes each pane takes its own direction.
start "$RTL_LINE"
: >"$KEYS2"
$TMUX2 splitw -d -v -t:.0 "$(pane "$LTR_LINE" "$KEYS2")" || exit 1
$TMUX2 set -p -t:.1 bidi-layout on || exit 1
$TMUX2 set -w bidi-swap-arrows on || exit 1
$TMUX2 set -w synchronize-panes on || exit 1
wait_for_text "$HE abc" $TMUX2 capturep -p -t:.0 ||
	fail "synchronize-panes: first pane not ready"
shown "synchronize-panes, RTL" "abc $SHOWN"
wait_for_text "$HE" $TMUX2 capturep -p -t:.1 ||
	fail "synchronize-panes: second pane not ready"
: >"$KEYS"
$TMUX send -t0:0.0 Left z || exit 1
received "synchronize-panes, RTL pane" "$KEYS" '^[[Cz'
received "synchronize-panes, LTR pane" "$KEYS2" '^[[Dz'

exit $exit_status
