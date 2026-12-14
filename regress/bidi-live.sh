#!/bin/sh

# Test what a bidi-capable client writes for pane output that arrives after it
# attached: the paragraph direction a bidi pane sets (SCP, CSI 2 SP k and
# CSI 0 SP k) goes to the terminal before the text is drawn in that direction,
# and a cell a VS16 widens is rewritten in place, with the row's isolate region
# closed again after it.
#
# An inner tmux client (with the bidi terminal feature) runs in a pane of an
# outer tmux; the bytes it writes are captured from the outer pane (pipe-pane
# -O) and checked as they are, with the SGR sequences taken out.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"

RAW=$(mktemp)
SGR=$(mktemp)
LOOP=$(mktemp)
GO=$(mktemp -u)
trap 'rm -f "$RAW" "$SGR" "$LOOP" "$GO"; $TMUX kill-server 2>/dev/null; $TMUX2 kill-server 2>/dev/null' \
	0 1 15

exit_status=0

ESC=$(printf '\033')
PDI='\0342\0201\0251'
SUN='\342\230\200'
VS16='\357\270\217'

# Panes run lines of shell read from the inner server's send-keys.
cat >"$LOOP" <<'EOF'
stty -echo
while IFS= read -r l; do eval "$l"; done
EOF
PANE="sh $LOOP"
# Pane output is batched and drawn from the grid, so a pane whose cells are to
# be sent on as they are written uses the alternate screen with a synchronized
# update seen, which turns batching off.
NOBATCH='printf "\033[?1049h\033[?2026h\033[?2026l"'

# setup
#   Start an inner session of one 80x5 window with the bidi terminal feature
#   and no status line, and an outer one to attach it from.
setup() {
	$TMUX kill-server 2>/dev/null
	$TMUX2 kill-server 2>/dev/null
	sleep 0.5
	$TMUX2 new -d -x80 -y5 "$PANE" || exit 1
	$TMUX2 set -g status off || exit 1
	$TMUX2 set -g window-size manual || exit 1
	$TMUX2 set -as terminal-features '*:bidi' || exit 1
}

# attach
#   Attach a client to the inner session from the first window of an outer
#   session, with the bytes it writes saved in $RAW from its start.
attach() {
	: >"$RAW"
	MARK=0
	rm -f "$GO"
	$TMUX new -d -x80 -y5 "while [ ! -e '$GO' ]; do sleep 0.01; done; TMUX= exec $TMUX2 attach -t0" ||
		exit 1
	$TMUX pipe-pane -O -t0:0.0 "cat >>'$RAW'" || exit 1
	touch "$GO"
	sleep 1
}

# write <pane> <shell>
#   Run shell in a pane of the inner session.
write() {
	$TMUX2 send-keys -t "$1" -l "$2" || exit 1
	$TMUX2 send-keys -t "$1" Enter || exit 1
	sleep 0.3
}

# mark
#   Count only the bytes the client writes from here on.
mark() {
	MARK=$(wc -c <"$RAW")
}

# since
#   Save the bytes written since mark in $SGR, without the SGR sequences.
since() {
	sleep 0.5
	tail -c "+$((MARK + 1))" "$RAW" | sed "s/$ESC\[[0-9;]*m//g" >"$SGR"
}

# offset <string>
#   The byte offset of the first string (printf format) in $SGR, or nothing.
offset() {
	LC_ALL=C grep -abo -F -- "$(printf '%b' "$1")" "$SGR" |
		sed -n '1s/:.*//p'
}

# expect_before <case> <first> <second> <what>
#   The captured bytes hold first, and second somewhere after it (both printf
#   format).
expect_before() {
	a=$(offset "$2")
	if [ -z "$a" ] || ! tail -c "+$((a + 1))" "$SGR" |
		LC_ALL=C grep -aqF -- "$(printf '%b' "$3")"; then
		echo "[FAIL] case $1: expected $4"
		exit_status=1
	fi
}

# expect_none <case> <bytes> <what>
expect_none() {
	[ -z "$(offset "$2")" ] || {
		echo "[FAIL] case $1: unexpected $3"
		exit_status=1
	}
}

# A full width bidi pane: the client sets the right-to-left direction (SCP)
# before it redraws the row in the pane's new modes (the text written with the
# modes goes out once before them, inside the same synchronized update), and
# the default direction before the text written after it is reset. CSI 2 k
# (no space) is an erase, not SCP.
setup
attach
mark
write %0 "printf '\\033[8h\\033[2 kabc'"
since
expect_before scp-rtl "\033[2 k" "abc" "CSI 2 SP k before the redrawn text"
mark
write %0 "printf '\\033[0 kdq'"
since
expect_before scp-default "\033[0 k" "dq" "CSI 0 SP k before the text"
setup
attach
mark
write %0 "printf '\\033[8h\\033[2kabc'"
since
expect_before scp-erase "\033[8h" "abc" "the text, redrawn with BDSM on"
expect_none scp-erase "\033[2 k" "CSI 2 SP k for an erase"

# A VS16 widens a cell already written in a full width bidi pane: the client
# no longer knows where the cursor is, so it moves it back to the cell,
# rewrites the cell with the VS16 and goes on with the next one.
setup
write %0 "$NOBATCH; printf '\\033[8h'"
attach
mark
write %0 "printf '$SUN${VS16}x'"
since
expect_before forced-wide "$SUN\033[1;1H$SUN$VS16" "x" \
    "the cell, a move back to it, the widened cell, then the x"

# The same in the right-hand pane at the end of the row: the cell is rewritten
# inside the pane's isolate region, which is closed again.
setup
$TMUX2 splitw -h "$PANE" || exit 1
sleep 0.3
write %1 "$NOBATCH; printf '\\033[8h'"
attach
width=$($TMUX2 display -p -t %1 '#{pane_width}')
mark
write %1 "printf '\\033[1;$((width - 1))H$SUN$VS16'"
since
expect_before forced-wide-end "$SUN$VS16" "$PDI" "the widened cell, then a PDI"

exit $exit_status
