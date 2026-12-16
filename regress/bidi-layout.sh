#!/bin/sh
# shellcheck disable=SC1091,SC2086

# Test how a client whose terminal is in explicit bidi mode (the bidi feature)
# shows panes: a pane whose application set the bidi mode (BDSM, SM 8) is laid
# out by tmux with FriBidi, one paragraph per line or per table cell between
# box-drawing borders, and written in visual order (RTL lines aligned at the
# pane's right edge, mirrored brackets, Arabic presentation forms); every other
# pane is written as it is. The cursor and
# mouse columns are mapped through the layout, copy mode is laid out but copies
# logical text, and the bidi-layout option turns the layout off or on per pane.
#
# An inner tmux client runs in a pane of an outer tmux, which answers its mode
# query (so it gets the bidi feature); the outer pane shows what the client
# wrote, and its bytes are captured with pipe-pane.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"

. ./regress-common.inc

RAW=$(mktemp)
OUT=$(mktemp)
GO=$(mktemp -u)
trap 'rm -f "$RAW" "$OUT" "$GO"; $TMUX kill-server 2>/dev/null; $TMUX2 kill-server 2>/dev/null' \
	0 1 15

exit_status=0
ESC=$(printf '\033')

fail() {
	echo "[FAIL] $*"
	exit_status=1
}

HE='שלום'
# The pane text: Hebrew, then English and brackets, in an RTL paragraph.
RTL_PANE="printf '\\033[8h\\033[2 k$HE abc (x)'; exec sleep 100"
# Shown right to left at the right edge of the 40 column pane.
RTL_SHOWN="                            abc (x) םולש"
PLAIN_PANE="printf '$HE abc'; exec sleep 100"
PLAIN_SHOWN="$HE abc"

# start <left> <right>
#   Start an inner window with two 40 column panes running the given shell
#   commands, and attach a client to it from an outer pane, capturing the
#   bytes the client writes in $RAW.
start() {
	stop_servers
	: >"$RAW"
	rm -f "$GO"
	$TMUX2 new -d -x81 -y6 "$1" || exit 1
	$TMUX2 set -g status off || exit 1
	$TMUX2 set -g mouse on || exit 1
	$TMUX2 splitw -h -l40 "$2" || exit 1
	$TMUX2 selectp -t:.0 || exit 1
	$TMUX new -d -x81 -y6 "while [ ! -e '$GO' ]; do sleep 0.01; done; TMUX= exec $TMUX2 attach" ||
		exit 1
	$TMUX set -g status off || exit 1
	$TMUX pipe-pane -O -t0:0.0 "cat >>'$RAW'" || exit 1
	touch "$GO"
	wait_for_clients 1 $TMUX2 || exit 1
}

# line <n>
#   Line n of what the outer pane shows.
line() {
	$TMUX capturep -p -t0:0.0 | sed -n "$(($1 + 1))p"
}

# check_line <case> <n> <expected>
check_line() {
	if wait_for_output "$3" line "$2" 2>/dev/null; then
		[ -n "$VERBOSE" ] && echo "[PASS] $1"
	else
		fail "$1: line $2 is '$(line "$2")', expected '$3'"
	fi
}

# holds <printf string>
#   Whether the captured bytes (SGR removed) hold the string.
holds() {
	sed "s/$ESC\[[0-9;]*m//g" "$RAW" >"$OUT"
	LC_ALL=C grep -Fq -- "$(printf '%b' "$1")" "$OUT"
}

# has <case> <yes|no> <printf string>
#   Whether the captured bytes hold the string, waiting for pipe-pane to
#   write them first.
has() {
	if [ "$2" = yes ] && wait_until holds "$3" 2>/dev/null; then
		found=yes
	elif sleep 0.5 && holds "$3"; then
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

start "$RTL_PANE" "$PLAIN_PANE"
$TMUX2 set -p -t:.1 bidi-layout on || exit 1
[ "$($TMUX2 show -pv -t:.1 bidi-layout)" = on ] || exit 1
if [ "$($TMUX2 display -p -t:.1 '#{pane_bidi_layout}')" != 1 ]; then
	echo "tmux built without FriBidi: skipped"
	exit 0
fi
$TMUX2 set -pu -t:.1 bidi-layout || exit 1

# 1. A row shared by a bidi pane and a plain pane: the bidi pane's line in
#    visual order at its right edge, the plain pane's as written, and the
#    terminal in explicit mode with no other bidi controls.
check_line "shared row" 0 "$RTL_SHOWN│$PLAIN_SHOWN"
has "explicit mode" yes '\033[8l'
has "no implicit mode" no '\033[8h'
has "no autodetect" no '\033[?2501'
has "no SCP" no ' k'
has "no isolates" no '\342\201\246'
has "no isolates" no '\342\201\247'
has "no isolates" no '\342\201\250'
has "no isolates" no '\342\201\251'
has "visual order written" yes 'abc (x) \327\235\327\225\327\234\327\251'
has "plain pane written as-is" yes "$HE abc"

# 2. The bidi-layout option: off shows the bidi pane as written, on lays out
#    a pane that never set the mode, each line in the direction of its first
#    strong character (RTL here).
$TMUX2 set -p -t:.0 bidi-layout off || exit 1
$TMUX2 set -p -t:.1 bidi-layout on || exit 1
check_line "bidi-layout off and on" 0 \
	"$HE abc (x)                            │$(printf '%32s' '')abc םולש"
[ "$($TMUX2 display -p -t:.0 '#{pane_bidi_layout}')" = 0 ] ||
	fail "pane_bidi_layout with bidi-layout off"
[ "$($TMUX2 display -p -t:.1 '#{pane_bidi_layout}')" = 1 ] ||
	fail "pane_bidi_layout with bidi-layout on"
$TMUX2 set -pu -t:.0 bidi-layout || exit 1
$TMUX2 set -pu -t:.1 bidi-layout || exit 1
check_line "bidi-layout back to app" 0 "$RTL_SHOWN│$PLAIN_SHOWN"

# 3. Mirrored brackets and Arabic presentation forms in an RTL line.
start "printf '\\033[8h\\033[2 k($HE) سلام'; exec sleep 100" "$PLAIN_PANE"
check_line "mirroring and shaping" 0 \
	"$(printf '%29s\357\273\241\357\272\216\357\273\240\357\272\263 (םולש)' '')│$PLAIN_SHOWN"

# 4. The cursor after the Hebrew word of an RTL line is left of it.
start "printf '\\033[8h\\033[2 k$HE'; exec sleep 100" "$PLAIN_PANE"
check_line "cursor line" 0 "$(printf '%36s' '')םולש│$PLAIN_SHOWN"
if ! wait_for_output 35 $TMUX display -p -t0:0.0 '#{cursor_x}' 2>/dev/null; then
	fail "cursor at $($TMUX display -p -t0:0.0 '#{cursor_x}'), expected 35"
fi

# 5. A click on the second letter of the word as shown (column 38) is the
#    third letter written, reported at column 3.
start "printf '\\033[8h\\033[2 k\\033[?1000h\\033[?1006h$HE'; stty raw -echo; dd bs=1 count=9 2>/dev/null | cat -v >'$OUT'; exec sleep 100" \
	"$PLAIN_PANE"
check_line "mouse line" 0 "$(printf '%36s' '')םולש│$PLAIN_SHOWN"
$TMUX send -t0:0.0 -l "$(printf '\033[<0;38;1M\033[<0;38;1m')" || exit 1
if ! wait_for_output '^[[<0;3;1M' cat "$OUT" 2>/dev/null; then
	fail "mouse reported as '$(cat "$OUT")', expected '^[[<0;3;1M'"
fi

# 6. Copy mode shows the line laid out and copies it as written.
start "printf '\\033[8h\\033[2 k\\n$HE abc (x)'; exec sleep 100" "$PLAIN_PANE"
check_line "before copy mode" 1 "$RTL_SHOWN│"
$TMUX2 copy-mode -t:.0 || exit 1
wait_for_text "[0/" line 0 >/dev/null 2>&1 || fail "copy mode not shown"
check_line "copy mode" 1 "$RTL_SHOWN│"
$TMUX2 send -t:.0 -X select-line || exit 1
$TMUX2 send -t:.0 -X copy-selection-and-cancel || exit 1
if [ "$($TMUX2 show-buffer)" != "$HE abc (x)" ]; then
	fail "copied '$($TMUX2 show-buffer)', expected '$HE abc (x)'"
fi

# 7. A mode other than copy mode in a bidi pane is written as it is.
$TMUX2 choose-tree -t:.0 || exit 1
wait_for_text "(0)" line 0 >/dev/null 2>&1
case "$(line 0)" in
"(0)"*)
	;;
*)
	fail "choose-tree line is '$(line 0)'"
	;;
esac
[ "$($TMUX2 display -p -t:.0 '#{pane_bidi_layout}')" = 0 ] ||
	fail "pane_bidi_layout in choose-tree"

# start_on <command>
#   Start with the left pane running the command and laid out with
#   bidi-layout on.
start_on() {
	start "$1" "$PLAIN_PANE"
	$TMUX2 set -p -t:.0 bidi-layout on || exit 1
}

# 8. Box-drawing borders stay at their columns and the text between two
#    borders is laid out on its own, so each cell keeps its text: with the
#    direction from the text, in an RTL paragraph (where the whole row would
#    be mirrored) and in an LTR one (where two Hebrew cells would swap).
TABLE="│ $HE world │ abc │"
TABLE_SHOWN="│ world םולש │ abc │$(printf '%20s' '')│$PLAIN_SHOWN"
start_on "printf '$TABLE'; exec sleep 100"
check_line "table, bidi-layout on" 0 "$TABLE_SHOWN"
start "printf '\\033[8h\\033[2 k$TABLE\\r\\n├────────────┼─────┤'; exec sleep 100" \
	"$PLAIN_PANE"
check_line "table, RTL" 0 "$TABLE_SHOWN"
check_line "table rule, RTL" 1 "├────────────┼─────┤$(printf '%20s' '')│"
start "printf '\\033[8h│ $HE │ עולם │'; exec sleep 100" "$PLAIN_PANE"
check_line "table, LTR" 0 "│ םולש │ םלוע │$(printf '%25s' '')│$PLAIN_SHOWN"

# 9. With bidi-layout on, a line whose first strong character is Hebrew is
#    RTL even after a neutral prompt symbol (mirrored), and one whose first
#    strong character is Latin is LTR.
start_on "printf '❯ $HE עולם nix-amd-ai'; exec sleep 100"
check_line "prompt" 0 \
	"$(printf '%18s' '')nix-amd-ai םלוע םולש ❮│$PLAIN_SHOWN"
start_on "printf 'abc $HE'; exec sleep 100"
check_line "LTR line" 0 "abc םולש$(printf '%32s' '')│$PLAIN_SHOWN"

# 10. A space typed after a Hebrew word puts the cursor left of the word.
start_on "printf '$HE '; exec sleep 100"
check_line "trailing space line" 0 "$(printf '%36s' '')םולש│$PLAIN_SHOWN"
if ! wait_for_output 34 $TMUX display -p -t0:0.0 '#{cursor_x}' 2>/dev/null; then
	fail "trailing space cursor at $($TMUX display -p -t0:0.0 '#{cursor_x}'), expected 34"
fi
start_on "printf '❯ $HE '; exec sleep 100"
check_line "prompt trailing space line" 0 \
	"$(printf '%34s' '')םולש ❮│$PLAIN_SHOWN"
if ! wait_for_output 32 $TMUX display -p -t0:0.0 '#{cursor_x}' 2>/dev/null; then
	fail "prompt trailing space cursor at $($TMUX display -p -t0:0.0 '#{cursor_x}'), expected 32"
fi

exit $exit_status
