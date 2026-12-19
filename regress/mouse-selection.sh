#!/bin/sh

# Tests of the mouse-selection option, which lets tmux keep left button drags
# and multiple clicks for copy mode while a pane with mouse reporting still
# gets the wheel and single clicks.
#
# The inner client is attached inside a pane of an outer tmux server, so SGR
# sequences written to the outer pane reach the inner server as real mouse
# input. Each test pane runs an application which logs every byte it receives.
#
# An optional argument runs only one of the cases listed at the end.

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM

. ./regress-common.inc

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Lmouse-sel-$$ -f/dev/null"
TMUX2="$TEST_TMUX -Lmouse-sel-outer-$$ -f/dev/null"

TMP=$(test_tmpdir) || exit 1
LOG="$TMP/log"
name=setup

cleanup()
{
	stop_server $TMUX
	stop_server $TMUX2
	rm -rf "$TMP"
}
trap cleanup 0
trap 'exit 1' 1 2 3 15

fail()
{
	echo "$name: $*" >&2
	exit 1
}

send()
{
	$TMUX2 send-keys -l "$(printf "$1")" || fail "send-keys failed"
}

press()
{
	send "\033[<0;$1;$2M"
}

release()
{
	send "\033[<0;$1;$2m"
}

# drag FROM TO ROW
drag()
{
	press "$1" "$3"
	send "\033[<32;$2;$3M"
	release "$2" "$3"
}

# click COUNT COL ROW
#
# All the clicks are written at once so they are within the click timeout.
click()
{
	clicks=
	n=0
	while [ "$n" -lt "$1" ]; do
		clicks="$clicks\033[<0;$2;$3M\033[<0;$2;$3m"
		n=$((n + 1))
	done
	send "$clicks"
}

pane_format()
{
	$TMUX display-message -p -t "$pane" "$1"
}

log_text()
{
	cat -v "$LOG"
}

# start_pane SCREEN VALUE
#
# Set mouse-selection to VALUE and open a new pane on the alternate or normal
# screen. A new pane also means clicks never join those of the last case.
start_pane()
{
	$TMUX set -g mouse-selection "$2" || fail "cannot set option to $2"
	LOG="$TMP/log.$name.$1"
	pane=$($TMUX new-window -P -F '#{pane_id}' \
	    "exec sh $TMP/app $1 $LOG") || fail "new-window failed"
	wait_for_text READY $TMUX capture-pane -p -t "$pane" ||
		fail "application did not start"
	while $TMUX delete-buffer 2>/dev/null; do :; done
}

expect_active()
{
	actual=$(pane_format '#{mouse_selection}')
	[ "$actual" = "$1" ] ||
		fail "expected mouse_selection $1, got [$actual]"
}

expect_buffer()
{
	wait_for_output "$1" $TMUX show-buffer 2>/dev/null ||
		fail "expected buffer [$1], got [$($TMUX show-buffer 2>&1)]"
	wait_for_output 0 pane_format '#{pane_in_mode}' ||
		fail "pane did not leave copy mode"
}

# The Z is typed after the mouse events, so once the application has read it
# any forwarded mouse input must have arrived as well.
expect_log()
{
	send Z
	wait_for_text Z log_text ||
		fail "key did not reach pane, mode [$(pane_format \
		    '#{pane_mode}')], got [$(log_text)]"
	[ "$(log_text)" = "$1Z" ] ||
		fail "expected input [$1Z], got [$(log_text)]"
	actual=$(pane_format '#{pane_in_mode}')
	[ "$actual" = 0 ] || fail "pane is in a mode"
}

expect_drag_forwarded()
{
	drag 7 10 2
	expect_log '^[[<0;7;2M^[[<32;10;2M^[[<0;10;2m'
}

expect_drag_selects()
{
	drag 7 10 2
	expect_buffer BETA
	expect_log ''
}

test_off()
{
	# Check the default before start_pane sets the option explicitly.
	actual=$($TMUX show -gwv mouse-selection)
	[ "$actual" = off ] || fail "default is [$actual]"
	start_pane alternate off
	expect_active 0
	expect_drag_forwarded
}

test_alternate_normal()
{
	start_pane normal alternate
	expect_active 0
	expect_drag_forwarded
}

test_wheel()
{
	start_pane alternate alternate
	expect_active 1
	send '\033[<64;7;2M'
	send '\033[<65;7;2M'
	expect_log '^[[<64;7;2M^[[<65;7;2M'
}

test_drag()
{
	start_pane alternate alternate
	expect_active 1
	expect_drag_selects
}

test_click()
{
	start_pane alternate alternate
	expect_active 1
	click 1 7 2
	expect_log '^[[<0;7;2M^[[<0;7;2m'
}

# Only the first click is forwarded.
test_double_click()
{
	start_pane alternate alternate
	click 2 7 3
	expect_buffer BAR_WORD
	expect_log '^[[<0;7;3M^[[<0;7;3m'

	name=triple-click
	start_pane alternate alternate
	click 3 7 3
	expect_buffer 'foo BAR_WORD baz'
	expect_log '^[[<0;7;3M^[[<0;7;3m'
}

test_on()
{
	start_pane normal on
	expect_active 1
	expect_drag_selects
}

test_pane_override()
{
	start_pane alternate alternate
	expect_active 1
	$TMUX set -p -t "$pane" mouse-selection off || fail "set -p failed"
	expect_active 0
	expect_drag_forwarded
}

# Mouse keys over a pane range have their own names but use the same bindings.
start_range_pane()
{
	start_pane alternate alternate
	expect_active 1
	$TMUX new-range -t "$pane" -a grid -r "$1" ||
		fail "new-range failed"
}

test_range()
{
	start_range_pane 1:6-1:9
	expect_drag_selects

	name=range-click
	start_range_pane 1:6-1:9
	click 1 7 2
	expect_log '^[[<0;7;2M^[[<0;7;2m'

	name=range-double-click
	start_range_pane 2:4-2:11
	click 2 7 3
	expect_buffer BAR_WORD
	expect_log '^[[<0;7;3M^[[<0;7;3m'
}

test_focus_out()
{
	$TMUX set -s focus-events on || fail "cannot set focus-events"
	start_pane alternate alternate
	expect_active 1
	press 7 2
	send '\033[O'
	release 7 2
	expect_log ''
	$TMUX set -s focus-events off || fail "cannot reset focus-events"
}

# Presses must reach the application in order, with nothing lost.
test_chord()
{
	start_pane alternate alternate
	expect_active 1
	send '\033[<0;7;2M\033[<2;7;2M\033[<2;7;2m\033[<0;7;2m'
	expect_log '^[[<0;7;2M^[[<2;7;2M^[[<2;7;2m^[[<0;7;2m'

	# Release the right button while the second left click is held.
	name=chord-double-click
	start_pane alternate alternate
	send '\033[<2;7;3M'
	click 1 7 3
	send '\033[<0;7;3M\033[<2;7;3m\033[<0;7;3m'
	expect_buffer BAR_WORD
	expect_log '^[[<2;7;3M^[[<0;7;3M^[[<0;7;3m^[[<2;7;3m'
}

test_drag_binding()
{
	$TMUX list-keys -T root MouseDrag1Pane >"$TMP/binding" ||
		fail "cannot save binding"
	$TMUX bind -n MouseDrag1Pane send -M || fail "bind failed"
	start_pane alternate alternate
	expect_active 1
	expect_drag_forwarded
	$TMUX source "$TMP/binding" || fail "cannot restore binding"
}

test_mode_while_held()
{
	start_pane alternate alternate
	expect_active 1
	press 7 2

	# Once the Y is read, the press before it has been handled.
	send Y
	wait_for_text Y log_text || fail "key did not reach pane"
	$TMUX copy-mode -t "$pane" || fail "copy-mode failed"
	$TMUX send-keys -t "$pane" -X cancel || fail "cancel failed"
	release 7 2
	expect_log Y
}

test_modal()
{
	for value in alternate on; do
		name="modal-$value"
		$TMUX set -g mouse-selection "$value" || fail "set failed"
		LOG="$TMP/log.$name"
		$TMUX display-popup -B -E -x0 -y0 -w40 -h8 \
		    "exec sh $TMP/app alternate $LOG" &
		wait_for_output 1 $TMUX display-message -p \
		    '#{pane_modal_flag}' || fail "popup did not open"
		pane=$($TMUX display-message -p '#{pane_id}')
		wait_for_text READY $TMUX capture-pane -p -t "$pane" ||
			fail "application did not start"
		expect_active 0
		expect_drag_forwarded
		$TMUX kill-pane -t "$pane" || fail "kill-pane failed"
		wait $!
	done
}

all='off alternate-normal wheel drag click double-click on pane-override
range focus-out chord drag-binding mode-while-held modal'
case "${1:-all}" in
all)
	cases=$all
	;;
off|alternate-normal|wheel|drag|click|double-click|on|pane-override|range|\
focus-out|chord|drag-binding|mode-while-held|modal)
	cases=$1
	;;
*)
	echo "usage: $0 [all|$(echo $all | tr ' ' '|')]" >&2
	exit 1
	;;
esac

cat >"$TMP/app" <<'EOF' || exit 1
stty raw -echo
[ "$1" = alternate ] && printf '\033[?1049h'
printf '\033[?1002h\033[?1006h\033[H\033[2J'
printf 'header\r\nALPHA_BETA_GAMMA\r\nfoo BAR_WORD baz\r\nREADY'
exec cat >"$2"
EOF

# With vi keys, the cell under the mouse at the end of a drag is included.
$TMUX new-session -d -x40 -y8 'exec sleep 100' || exit 1
$TMUX set -g status off \; set -g mouse on \; set -gw mode-keys vi \; \
	set -g assume-paste-time 0 || exit 1
$TMUX2 new-session -d -x40 -y8 "$TMUX attach" || exit 1
wait_for_clients 1 $TMUX || exit 1

for name in $cases; do
	test_$(echo "$name" | tr - _)
done

exit 0
