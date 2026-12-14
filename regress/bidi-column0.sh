#!/bin/sh

# Test that a directional isolate control (U+2066 .. U+2069) printed at
# column 0 is dropped, with BDSM (SM 8) on or off, as upstream tmux does and as
# kitty does (kitty/screen.c:3789-3792, kitty_tests/bidi.py
# test_leading_isolates_dropped): a zero width character joins the cell left
# of the cursor, and column 0 has none (decision 3). A control printed after
# the first character joins that cell.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
$TMUX kill-server 2>/dev/null
sleep 1

TMP=$(mktemp)
trap 'rm -f "$TMP"; $TMUX kill-server 2>/dev/null' 0 1 15

exit_status=0

PDI='\0342\0201\0251'
LRI='\0342\0201\0246'
SUN='\0342\0230\0200'
VS16='\0357\0270\0217'
A10=aaaaaaaaaa
A40=$A10$A10$A10$A10

# check <case> <pane_output> <rows> <expected>
#   Show pane_output in a 40x5 pane, then compare rows (a sed address, 1-based)
#   of the captured pane with expected (printf format).
check() {
	printf '%b' "$2" >"$TMP"
	$TMUX new -d -x40 -y5 "cat '$TMP'; sleep 100" || exit 1
	sleep 1
	captured=$($TMUX capture-pane -p -t0:0.0) || {
		echo "[FAIL] case $1: capture-pane failed"
		exit_status=1
		$TMUX kill-server 2>/dev/null
		sleep 1
		return
	}
	actual=$(printf '%s\n' "$captured" | sed -n "$3p")
	expected=$(printf '%b' "$4")
	$TMUX kill-server 2>/dev/null
	sleep 1
	if [ "$actual" != "$expected" ]; then
		echo "[FAIL] case $1: expected '$expected', got '$actual'"
		exit_status=1
	fi
}

# Decision 3: these kept the control at column 0 before; it is dropped now.
check 1 "\033[8h${PDI}abc" 1 "abc"
check 2 "${PDI}abc" 1 "abc"
check 3 "\033[8h${LRI}\r\nx" 1,2 "\nx"
check 4 "\033[8h\033[5;1H${PDI}\r\nx" 5 "x"
check 5 "\033[8h${PDI}漢abc" 1 "漢abc"
check 6 "\033[8h${LRI}${SUN}${VS16}abc" 1 "${SUN}${VS16}abc"
check 13 "\033[8h${PDI}☝abc" 1 "☝abc"
check 14 "\033[8h\033(0${LRI}lqk\033(B" 1 "lqk"
check 15 "\033[8h${LRI}${LRI}${LRI}${LRI}${LRI}${LRI}${LRI}${LRI}${LRI}a" 1 "a"

# After the first character the control joins its cell.
check 16 "\033[8hx${LRI}a${PDI}" 1 "x${LRI}a${PDI}"
check 17 "x${LRI}a" 1 "x${LRI}a"

# Column 0 controls followed by operations that touch the row: still dropped.
check 7 "\033[8h${LRI}\033[La" 1 "a"
check 8 "\033[8h${LRI}\033[Mb" 1 "b"
check 9 "\033[8hx\r${LRI}\033[@c" 1 "cx"
check 10 "\033[8h${LRI}\033[8la" 1 "a"
check 12 "\033[8h${LRI}\033[Pc" 1 "c"

# A row the cursor reached by wrapping: dropped too.
check 11 "\033[8h${A40}b\r${LRI}c" 2 "c"

$TMUX kill-server 2>/dev/null

exit $exit_status
