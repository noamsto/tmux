#!/bin/sh
# shellcheck disable=SC1091,SC2059,SC2086

# Test the direction of lines laid out by tmux (bidi-layout on) for a client
# whose terminal is in explicit bidi mode: the bidi-direction option takes it
# from the first strong character (first-strong) or from most of the words
# (dominant), and the bidi-fields option lays out text between quotes as a
# paragraph of its own (quotes). Both off keep the first-strong layout. An
# application that sets the bidi mode and its direction (SCP) still chooses.
#
# The harness is that of bidi-layout.sh: an inner tmux client runs in a pane
# of an outer tmux, which answers its mode query (so it gets the bidi
# feature), and the outer pane shows what the client wrote.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"

. ./regress-common.inc

ROW=$(mktemp)
GO=$(mktemp -u)
trap 'rm -f "$ROW" "$GO"; $TMUX kill-server 2>/dev/null; $TMUX2 kill-server 2>/dev/null' \
	0 1 15

exit_status=0
W=120

fail() {
	echo "[FAIL] $*"
	exit_status=1
}

# Directional controls stored in cells, left out of the captured lines.
RLM=$(printf '\342\200\217')
FSI=$(printf '\342\201\250')
PDI=$(printf '\342\201\251')

# start <direction> <fields> <bytes>
#   Start an inner pane of $W columns that shows the bytes (printf string)
#   laid out with bidi-layout on and the given options, and attach a client
#   to it from an outer pane.
start() {
	stop_servers
	# The format starts with %s so a row starting with - is not an option.
	printf "%s$3" "" >"$ROW"
	rm -f "$GO"
	$TMUX2 new -d -x$W -y4 "cat '$ROW'; exec sleep 100" || exit 1
	$TMUX2 set -g status off || exit 1
	$TMUX2 set -p bidi-layout on || exit 1
	$TMUX2 set -p bidi-direction "$1" || exit 1
	$TMUX2 set -p bidi-fields "$2" || exit 1
	$TMUX new -d -x$W -y4 "while [ ! -e '$GO' ]; do sleep 0.01; done; TMUX= exec $TMUX2 attach" ||
		exit 1
	$TMUX set -g status off || exit 1
	touch "$GO"
	wait_for_clients 1 $TMUX2 || exit 1
}

# line
#   The first line the outer pane shows, without directional controls.
line() {
	$TMUX capturep -p -t0:0.0 | sed -n 1p | sed "s/$RLM//g;s/$FSI//g;s/$PDI//g"
}

# rtl <text>
#   The text right-aligned in the pane, as an RTL line is shown.
rtl() {
	printf '%*s%s' $((W - $(printf '%s' "$1" | wc -m))) '' "$1"
}

# check <case> <direction> <fields> <bytes> <expected>
check() {
	start "$2" "$3" "$4"
	if wait_for_output "$5" line 2>/dev/null; then
		[ -n "$VERBOSE" ] && echo "[PASS] $1"
	else
		fail "$1: line is '$(line)', expected '$5'"
	fi
}

start first-strong off 'x'
if [ "$($TMUX2 display -p '#{pane_bidi_layout}')" != 1 ]; then
	echo "tmux built without FriBidi: skipped"
	exit 0
fi
[ "$($TMUX2 show -pv bidi-direction)" = first-strong ] ||
	fail "bidi-direction default"
[ "$($TMUX2 show -pv bidi-fields)" = off ] || fail "bidi-fields default"

# A Hebrew sentence starting with English words (Claude Code output).
PAGES='- Pages, Word ו-iCloud מחזיקים הפניות לקובץ לפי השם שלו. שינוי שם באמצע עבודה יכול לגרום לתוכנה \042לאבד\042 את המסמך'
PAGES_LTR='- Pages, Word ו-iCloud ךמסמה תא "דבאל" הנכותל םורגל לוכי הדובע עצמאב םש יוניש .ולש םשה יפל ץבוקל תוינפה םיקיזחמ'
PAGES_RTL=$(rtl 'ךמסמה תא "דבאל" הנכותל םורגל לוכי הדובע עצמאב םש יוניש .ולש םשה יפל ץבוקל תוינפה םיקיזחמ iCloud-ו Pages, Word -')
MARKS='- tmux יתעלם מסימני הכיוון הבלתי נראים, כמו RLM, LRM'
MARKS_LTR='- tmux ומכ ,םיארנ יתלבה ןוויכה ינמיסמ םלעתי RLM, LRM'
MARKS_RTL=$(rtl 'RLM, LRM ומכ ,םיארנ יתלבה ןוויכה ינמיסמ םלעתי tmux -')
ENGLISH='Pure English rows stay left to right.'
CODE='x = foo(bar)  # הערה בעברית'
CODE_LTR='x = foo(bar)  # תירבעב הרעה'
CODE_RTL=$(rtl 'תירבעב הרעה #  x = foo(bar)')
# An eza row with a macOS screenshot name, written with RLM, FSI and PDI.
EZA=".rw-r--r--@ 454k noams  5 Jul 21:21 \047\342\200\217צילום מסך 2026-07-05 בשעה \342\201\25022\342\200\217.21\342\200\217.48\342\201\251.png\047"
EZA_BROKEN=".rw-r--r--@ 454k noams  5 Jul 21:21 'העשב 2026-07-05 ךסמ םוליצ 48.21.22.png'"
EZA_SHOWN=".rw-r--r--@ 454k noams  5 Jul 21:21 'png.48.21.22 העשב 2026-07-05 ךסמ םוליצ'"
QUOTES='don\047t ״קובץ.png״ ok \042קובץ.png\042'
QUOTES_OFF='don'"'"'t ץבוק״.png״ ok "ץבוק.png"'
QUOTES_ON='don'"'"'t ״png.ץבוק״ ok "png.ץבוק"'
EMPTY='echo \047\047 \047שלום עולם\047'
EMPTY_ON="echo '' 'םלוע םולש'"
TABLE='│ Word ו-iCloud מחזיקים │ abc │'
TABLE_LTR='│ Word ו-iCloud םיקיזחמ │ abc │'
TABLE_RTL='│ םיקיזחמ iCloud-ו Word │ abc │'

# 1. Both options off: each line and cell takes the direction of its first
#    strong character, and a quoted name is part of its line.
check "off: pages" first-strong off "$PAGES" "$PAGES_LTR"
check "off: marks" first-strong off "$MARKS" "$MARKS_LTR"
check "off: code" first-strong off "$CODE" "$CODE_LTR"
check "off: eza" first-strong off "$EZA" "$EZA_BROKEN"
check "off: quotes" first-strong off "$QUOTES" "$QUOTES_OFF"
check "off: table" first-strong off "$TABLE" "$TABLE_LTR"

# 2. Both on: a line (or cell) is RTL when most of its words are, so Hebrew
#    sentences starting with English words are RTL; English and a code line
#    with a Hebrew comment (a tie, which goes to the first strong word) stay
#    LTR; quoted text is laid out on its own, the quotes at its edges, an
#    empty pair of quotes is not a field, and an apostrophe or a gershayim
#    inside a word is not a quote.
check "on: pages" dominant quotes "$PAGES" "$PAGES_RTL"
check "on: marks" dominant quotes "$MARKS" "$MARKS_RTL"
check "on: english" dominant quotes "$ENGLISH" "$ENGLISH"
check "on: code" dominant quotes "$CODE" "$CODE_LTR"
check "on: eza" dominant quotes "$EZA" "$EZA_SHOWN"
check "on: quotes" dominant quotes "$QUOTES" "$QUOTES_ON"
check "on: empty quotes" dominant quotes "$EMPTY" "$EMPTY_ON"
check "on: table" dominant quotes "$TABLE" "$TABLE_RTL"

# 3. Each option alone.
check "dominant: pages" dominant off "$PAGES" "$PAGES_RTL"
check "dominant: eza" dominant off "$EZA" "$EZA_BROKEN"
check "quotes: pages" first-strong quotes "$PAGES" "$PAGES_LTR"
check "quotes: eza" first-strong quotes "$EZA" "$EZA_SHOWN"

# 4. An application that sets the bidi mode and direction (SCP) chooses it.
check "SCP LTR" dominant quotes "\033[8h\033[1 k$MARKS" "$MARKS_LTR"
check "SCP RTL" dominant quotes "\033[8h\033[2 k$CODE" "$CODE_RTL"

exit $exit_status
