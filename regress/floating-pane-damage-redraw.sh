#!/bin/sh

# Opening, resizing and closing a floating pane or popup without changing the
# tiled layout must redraw only the area it covers, plus any pane whose
# active style changes.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. ./regress-common.inc

DIR=$(mktemp -d) || exit 1
INNER="$TEST_TMUX -Lfloatdamage-inner-$$ -f/dev/null"
OUTER="$TEST_TMUX -Lfloatdamage-outer-$$ -f/dev/null"
OFFSET=0

fail()
{
	echo "$*" >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

screen()
{
	$OUTER capture-pane -p -t outer:0.0
}

# Start a new phase of captured output.
mark()
{
	OFFSET=$(wc -c <"$DIR/output")
}

# Wait for the client output to settle and save it since the last mark.
phase()
{
	sleep 0.3
	tail -c +"$((OFFSET + 1))" "$DIR/output" >"$DIR/phase"
}

phase_has()
{
	grep -aq "$1" "$DIR/phase"
}

$INNER new-session -d -s inner -x 40 -y 15 \
    "printf '\\033[15;1HLEFTMARK'; exec cat" || exit 1
$INNER set-option -g status off || exit 1
$INNER set-option -g window-size manual || exit 1
$INNER set-option -g status-interval 0 || exit 1
$INNER set-option -g automatic-rename off || exit 1
$INNER split-window -h -t inner:0.0 \
    "printf '\\033[2;1HRIGHTOUT\\033[8;4HUNDERMARK'; exec cat" || exit 1
$INNER bind-key P display-popup -x 21 -y 11 -w 16 -h 6 \
    "printf POPMARK; exec cat" || exit 1

$OUTER new-session -d -s outer -x 40 -y 15 'sleep 100' || exit 1
$OUTER set-option -g status off || exit 1
$OUTER set-option -g window-size manual || exit 1
$OUTER respawn-pane -k -t outer:0.0 \
    "$TEST_TMUX -Lfloatdamage-inner-$$ -f/dev/null attach-session -t inner" ||
    exit 1
wait_for_text UNDERMARK screen || fail "inner client did not attach"
wait_for_text LEFTMARK screen || fail "left pane not shown"

$OUTER pipe-pane -O -t outer:0.0 "cat >'$DIR/output'" || exit 1
sleep 0.3

# A floating pane over UNDERMARK.
mark
FLOAT=$($INNER new-pane -PF '#{pane_id}' -t inner:0.1 -x 14 -y 4 -X 22 \
    -Y 5 "printf FLOATMARK; read x") || exit 1
wait_for_text FLOATMARK screen || fail "floating pane not shown"
phase
screen | grep -q UNDERMARK && fail "floating pane did not cover UNDERMARK"
phase_has LEFTMARK && fail "opening floating pane redrew left pane"
phase_has RIGHTOUT && fail "opening floating pane redrew uncovered rows"

# Shrink it with resize-pane so part of UNDERMARK shows again.
mark
$INNER resize-pane -t "$FLOAT" -x 6 || exit 1
[ "$($INNER display-message -p -t "$FLOAT" '#{pane_width}')" -eq 4 ] ||
    fail "floating pane was not resized"
phase
phase_has LEFTMARK && fail "resizing floating pane redrew left pane"
phase_has RIGHTOUT && fail "resizing floating pane redrew uncovered rows"
screen | grep -q 'MARK *$' || fail "resize did not uncover UNDERMARK"

# Closing it when its command exits restores what was under it.
mark
$INNER send-keys -t "$FLOAT" Enter || exit 1
wait_for_text UNDERMARK screen || fail "UNDERMARK not restored"
phase
phase_has UNDERMARK || fail "closing floating pane did not redraw under it"
phase_has LEFTMARK && fail "closing floating pane redrew left pane"
phase_has RIGHTOUT && fail "closing floating pane redrew uncovered rows"

# The same for a popup, closed with display-popup -C.
mark
$OUTER send-keys -t outer:0.0 C-b P || exit 1
wait_for_text POPMARK screen || fail "popup not shown"
phase
screen | grep -q UNDERMARK && fail "popup did not cover UNDERMARK"
phase_has LEFTMARK && fail "opening popup redrew left pane"
phase_has RIGHTOUT && fail "opening popup redrew uncovered rows"
mark
$INNER display-popup -C -t inner:0 || exit 1
wait_for_text UNDERMARK screen || fail "UNDERMARK not restored after popup"
phase
phase_has UNDERMARK || fail "closing popup did not redraw under it"
phase_has LEFTMARK && fail "closing popup redrew left pane"
phase_has RIGHTOUT && fail "closing popup redrew uncovered rows"

# With different active and inactive styles, the previously active pane must
# be redrawn in its inactive style and then again in its active style.
$INNER set-option -g window-active-style bg=colour1 || exit 1
wait_until output_has '[41m' $OUTER capture-pane -ep -t outer:0.0 ||
    fail "active style not shown"
mark
$OUTER send-keys -t outer:0.0 C-b P || exit 1
wait_for_text POPMARK screen || fail "styled popup not shown"
phase
phase_has RIGHTOUT || fail "previous active pane not redrawn as inactive"
phase_has LEFTMARK && fail "opening styled popup redrew left pane"
$OUTER capture-pane -ep -t outer:0.0 | grep RIGHTOUT | grep -q '41m' &&
    fail "previous active pane still has active style"
mark
$INNER display-popup -C -t inner:0 || exit 1
wait_for_text UNDERMARK screen || fail "UNDERMARK not restored"
phase
phase_has RIGHTOUT || fail "restored active pane not redrawn as active"
phase_has LEFTMARK && fail "closing styled popup redrew left pane"
$OUTER capture-pane -ep -t outer:0.0 | grep RIGHTOUT | grep -q '41m' ||
    fail "restored active pane does not have active style"

exit 0
