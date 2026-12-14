#!/bin/sh

# Test Indic clusters in a pane in BDSM (SM 8). An isolate control kept at
# column 0 leads the cluster's cell, and the cluster still joins after it: the
# join looks at the character, not at the controls before it. When
# unicode-cluster-width widens the cluster to two columns the control is
# dropped, as for a VS16. An isolate region inside a row keeps the cluster
# whole between its controls. The pane's grid is checked, and the bytes a
# bidi-capable client writes for it.

. ./input-common.inc

LC_ALL=C.UTF-8
export LC_ALL

OUTER="$TEST_TMUX -LtestC$$ -f/dev/null"
INNER="$TEST_TMUX -LtestD$$ -f/dev/null"
RAW=$(mktemp)
trap 'rm -f "$TMP" "$EXP" "$RAW"; $OUTER kill-server 2>/dev/null;
    $INNER kill-server 2>/dev/null; stop_server $TMUX || exit 1' 0 1 15

ESC=$(printf '\033')
BORDER=$(printf '\342\224\202')
LRI='\342\201\246'
RLI='\342\201\247'
FSI='\342\201\250'
PDI='\342\201\251'
KSSA='\340\244\225\340\245\215\340\244\267'

# Fix the width of every character used, so the results do not depend on the
# platform's wcwidth().
WIDTHS='U+0915=1,U+0937=1,U+094D=0'

# grid <mode>
#   Start the grid cases' server with unicode-cluster-width set to mode.
grid() {
	stop_server $TMUX || exit 1
	$TMUX new-session -d -s test-setup "$INPUT_HOLD" || exit 1
	$TMUX set -s codepoint-widths "$WIDTHS" || exit 1
	$TMUX set -s unicode-cluster-width "$1" || exit 1
}

# A control kept at column 0 leads the joined cluster in one narrow cell.
grid 1
start_pane narrow-rli 10 3 "\033[8h$RLI${KSSA}x"
check_raw_matches narrow-rli \
    "C 0,0 data=\\(1,12,$(printf '%b' "$RLI$KSSA")\\) flags=NONE" \
    'C 0,1 data=\(1,1,x\)'
check_cursor narrow-rli '2,0'
start_pane narrow-lri-rli 10 3 "\033[8h$LRI$RLI${KSSA}x"
check_raw_matches narrow-lri-rli \
    "C 0,0 data=\\(1,15,$(printf '%b' "$LRI$RLI$KSSA")\\) flags=NONE" \
    'C 0,1 data=\(1,1,x\)'
check_cursor narrow-lri-rli '2,0'

# Inside an isolate region the controls stay on either side of the cluster.
start_pane narrow-region 10 3 "\033[8hab$RLI$KSSA${PDI}c"
check_capture narrow-region "$(printf '%b' "ab$RLI$KSSA${PDI}c")"
check_cursor narrow-region '4,0'

# A cluster widened to two columns drops the control it was kept for.
grid 2
start_pane wide-rli 10 3 "\033[8h$RLI${KSSA}x"
check_raw_matches wide-rli \
    "C 0,0 data=\\(2,9,$(printf '%b' "$KSSA")\\) flags=NONE" \
    'C 0,1 .*flags=PADDING' \
    'C 0,2 data=\(1,1,x\)'
check_cursor wide-rli '3,0'
start_pane wide-lri-rli 10 3 "\033[8h$LRI$RLI${KSSA}x"
check_raw_matches wide-lri-rli \
    "C 0,0 data=\\(2,9,$(printf '%b' "$KSSA")\\) flags=NONE" \
    'C 0,2 data=\(1,1,x\)'
check_cursor wide-lri-rli '3,0'
start_pane wide-region 10 3 "\033[8hab$RLI$KSSA${PDI}c"
check_capture wide-region "$(printf '%b' "ab$RLI$KSSA${PDI}c")"
check_cursor wide-region '5,0'

# Each character on its own: the control leads the first one only.
grid separate
start_pane separate-rli 10 3 "\033[8h$RLI${KSSA}x"
check_raw_matches separate-rli \
    "C 0,0 data=\\(1,9,$(printf '%b' "$RLI\340\244\225\340\245\215")\\)" \
    "C 0,1 data=\\(1,3,$(printf '%b' '\340\244\267')\\)" \
    'C 0,2 data=\(1,1,x\)'
check_cursor separate-rli '3,0'

stop_server $TMUX || exit 1

# inner <case> <mode> <pane_output> <split>
#   Show pane_output in the first pane of an inner session with
#   unicode-cluster-width set to mode (split in two side by side panes if split
#   is 1), attach an inner client with the bidi terminal feature to it from an
#   outer pane, and save the bytes the client writes for a refresh in $RAW
#   without SGR sequences.
inner() {
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	printf '%b' "$3" >"$TMP"
	$INNER set -s codepoint-widths "$WIDTHS" \; \
	    set -s unicode-cluster-width "$2" \; \
	    new -d -x80 -y5 "cat '$TMP'; $INPUT_HOLD" || exit 1
	$INNER set -g status off || exit 1
	$INNER set -g window-size manual || exit 1
	$INNER set -as terminal-features '*:bidi' || exit 1
	[ "$4" = 1 ] && { $INNER splitw -h "$INPUT_HOLD" || exit 1; }
	$OUTER new -d -x80 -y5 "TMUX= $INNER attach" || exit 1
	wait_for_clients 1 $INNER || exit 1
	sleep 1
	: >"$RAW"
	$OUTER pipe-pane -O -t0:0.0 "cat >>'$RAW'" || exit 1
	$INNER refresh-client -t "$($INNER list-clients -F '#{client_name}')" ||
	    exit 1
	sleep 1
	sed "s/$ESC\[[0-9;]*m//g" "$RAW" >"$TMP"
	[ -s "$TMP" ] || {
		echo "FAIL: $1: the inner client's refresh was not captured"
		exit_status=1
		return 1
	}
}

# has <case> <expected> <what>
#   The bytes the client wrote hold expected (printf format) as they are.
has() {
	LC_ALL=C grep -aqF -- "$(printf '%b' "$2")" "$TMP" || {
		echo "FAIL: $1: expected $3"
		exit_status=1
	}
}

# lacks <case> <unexpected> <what>
lacks() {
	if LC_ALL=C grep -aqF -- "$(printf '%b' "$2")" "$TMP"; then
		echo "FAIL: $1: unexpected $3"
		exit_status=1
	fi
}

# count <string>
#   The number of times string (printf format) occurs in the first row of the
#   pane as the client wrote it: from its last move to the top left corner (the
#   refresh draws the borders first) up to the border after it.
count() {
	LC_ALL=C sed -n "1{s/^.*$ESC\[H//;s/$BORDER.*//p;}" "$TMP" |
	    LC_ALL=C grep -aoF -- "$(printf '%b' "$1")" | wc -l
}

# balanced <case>
#   The first row the client wrote has isolate initiators, and as many PDI.
balanced() {
	open=$(($(count "$RLI") + $(count "$LRI") + $(count "$FSI")))
	close=$(count "$PDI")
	if [ "$open" -eq 0 ] || [ "$open" -ne "$close" ]; then
		echo "FAIL: $1: $open initiators and $close PDI in row 1"
		exit_status=1
	fi
}

# A pane that shares its rows: at column 0 the client writes the kept controls
# after the FSI it leads the row with and right before the narrow cluster, and
# none before a wide one.
inner shared-narrow-rli 1 "\033[8h\033[?2501h$RLI${KSSA}x" 1 && {
	has shared-narrow-rli "$FSI$RLI${KSSA}x" "the RLI right before the cluster"
	balanced shared-narrow-rli
}
inner shared-narrow-lri-rli 1 "\033[8h\033[?2501h$LRI$RLI${KSSA}x" 1 && {
	has shared-narrow-lri-rli "$FSI$LRI$RLI${KSSA}x" \
	    "the LRI and RLI right before the cluster"
	balanced shared-narrow-lri-rli
}
inner shared-wide-rli 2 "\033[8h\033[?2501h$RLI${KSSA}x" 1 && {
	has shared-wide-rli "$FSI${KSSA}x" "the FSI right before the cluster"
	lacks shared-wide-rli "$RLI" "RLI"
	balanced shared-wide-rli
}

# A pane that fills the window: its rows are outer rows, where the client keeps
# a control at column 0 only before a cell the terminal is known to size alike,
# which a Devanagari cluster is not.
for mode in 1 2; do
	name=outer-$mode
	inner $name $mode "\033[8h\033[?2501h$RLI${KSSA}x" 0 || continue
	has $name "\033[H${KSSA}x" "the cluster at column 0"
	lacks $name "$RLI" "RLI"
done

# Inside an isolate region of a row shared with another pane the controls stay
# on either side of the cluster.
for mode in 1 2; do
	name=region-$mode
	inner $name $mode "\033[8h\033[?2501hab$RLI$KSSA${PDI}c" 1 || continue
	has $name "b$RLI$KSSA${PDI}c" "the cluster inside its isolate region"
	balanced $name
done

exit $exit_status
