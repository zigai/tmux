#!/bin/sh

# A new popup is not drawn until its command writes something, exits or a
# short time passes, so it is not first shown empty.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. ./regress-common.inc

DIR=$(mktemp -d) || exit 1
INNER="$TEST_TMUX -Lpopupdefer-inner-$$ -f/dev/null"
OUTER="$TEST_TMUX -Lpopupdefer-outer-$$ -f/dev/null"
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

no_popup()
{
	$INNER display-message -p -t inner:0 '#{window_modal_pane}' |
	    grep -vq .
}

mark()
{
	OFFSET=$(wc -c <"$DIR/output")
}

phase()
{
	sleep 0.3
	tail -c +"$((OFFSET + 1))" "$DIR/output" >"$DIR/phase"
}

# Is the popup title first drawn in the same synchronized update as its
# content?
drawn_together()
{
	perl -0777 -ne '
		for (split /\e\[\?2026l/) {
			next unless /POPTITLE/;
			exit(/POPMARK/ ? 0 : 1);
		}
		exit 1;
	' "$DIR/phase"
}

# Open a popup with a quick command and close it. The command usually writes
# well within the deadline, but allow for a slow machine.
quick_popup()
{
	i=0
	while [ "$i" -lt 5 ]; do
		mark
		$OUTER send-keys -t outer:0.0 C-b P || exit 1
		wait_for_text POPMARK screen || fail "quick popup not shown"
		phase
		$INNER display-popup -C -t inner:0 || exit 1
		wait_until no_popup || fail "quick popup not closed"
		drawn_together && return 0
		i=$((i + 1))
	done
	return 1
}

# Open a popup whose command exits at once without writing anything.
exiting_popup()
{
	i=0
	while [ "$i" -lt 5 ]; do
		mark
		$OUTER send-keys -t outer:0.0 C-b E || exit 1
		sleep 0.2
		wait_until no_popup || fail "exiting popup not closed"
		phase
		grep -aq POPTITLE "$DIR/phase" || return 0
		i=$((i + 1))
	done
	return 1
}

$INNER new-session -d -s inner -x 40 -y 15 "printf UNDERMARK; exec cat" ||
    exit 1
$INNER set-option -g status off || exit 1
$INNER set-option -g window-size manual || exit 1
$INNER set-option -g status-interval 0 || exit 1
$INNER set-option -g automatic-rename off || exit 1
$INNER set-option -as terminal-features ',screen-256color:sync' || exit 1
$INNER bind-key P display-popup -T POPTITLE -w 20 -h 6 \
    "printf POPMARK; exec cat" || exit 1
$INNER bind-key S display-popup -T POPTITLE -w 20 -h 6 \
    "sleep 2; printf POPMARK; exec cat" || exit 1
$INNER bind-key E display-popup -E -T POPTITLE -w 20 -h 6 true || exit 1

$OUTER new-session -d -s outer -x 40 -y 15 'sleep 100' || exit 1
$OUTER set-option -g status off || exit 1
$OUTER set-option -g window-size manual || exit 1
$OUTER set-option -g default-terminal screen-256color || exit 1
$OUTER respawn-pane -k -t outer:0.0 \
    "$TEST_TMUX -Lpopupdefer-inner-$$ -f/dev/null attach-session -t inner" ||
    exit 1
wait_for_text UNDERMARK screen || fail "inner client did not attach"

$OUTER pipe-pane -O -t outer:0.0 "cat >'$DIR/output'" || exit 1
sleep 0.3

quick_popup || fail "popup was drawn before its content"
exiting_popup || fail "popup whose command exited at once was drawn"

# A command which writes nothing for a while still gets an empty popup.
$OUTER send-keys -t outer:0.0 C-b S || exit 1
wait_for_text POPTITLE screen || fail "empty popup not shown"
screen | grep -q POPMARK && fail "slow popup content shown too early"
wait_for_text POPMARK screen || fail "slow popup content not shown"
$INNER display-popup -C -t inner:0 || exit 1
wait_until no_popup || fail "slow popup not closed"

exit 0
