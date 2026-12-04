#!/bin/sh

# Opening and closing a pane floating over a zoomed pane (a popup, modal pane
# or new-pane -A) must leave the window zoomed throughout: the zoomed pane must
# not be resized or sent SIGWINCH, and no zoom hooks may fire. Unzooming must
# still work with the floating pane open and after it has closed.

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM

. ./regress-common.inc

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"
DIR=$(test_tmpdir) || exit 1

cleanup()
{
	stop_servers
	rm -rf "$DIR"
}
trap cleanup 0
trap 'exit 1' 1 2 15

fail()
{
	echo "$*" >&2
	exit 1
}

run()
{
	$TMUX "$@" || fail "failed: $*"
}

check()
{
	got=$(run display-message -p -t "$1" "$2") || exit 1
	[ "$got" = "$3" ] || fail "$1 $2: got '$got', expected '$3'"
}

# Log every SIGWINCH the zoomed pane's process receives.
cat >"$DIR/watch.sh" <<EOF
trap 'echo winch >>"$DIR/winch"' WINCH
while :; do
	sleep 0.05
done
EOF

pane_count_is()
{
	[ "$($TMUX list-panes -F x | grep -c x)" -eq "$1" ]
}

attached()
{
	[ -n "$($TMUX list-clients -F x)" ]
}

GEOMETRY='#{pane_left},#{pane_top} #{pane_width}x#{pane_height}'

run new-session -d -x 80 -y 24 "sh $DIR/watch.sh"
run set -g default-shell /bin/sh
run set -g default-command 'exec sleep 100'
base=$(run display-message -p '#{pane_id}') || exit 1
other=$(run split-window -dPF '#{pane_id}') || exit 1
layout=$(run display-message -p '#{window_layout}') || exit 1

$TMUX2 new-session -d -x 80 -y 25 "$TMUX attach" || exit 1
$TMUX2 set -g status off || exit 1
wait_until attached || exit 1
client=$(run list-clients -F '#{client_name}') || exit 1

run resize-pane -Z -t "$base"
run set-hook -g window-zoomed 'set -ga @events "zoomed "'
run set-hook -g window-unzoomed 'set -ga @events "unzoomed "'
run set-hook -g pane-resized 'set -gaF @events "resized:#{hook_pane} "'
sleep 0.5
rm -f "$DIR/winch"

for kind in popup modal float; do
	case "$kind" in
	popup)
		$TMUX display-popup -c "$client" -x 5 -y 15 -w 30 -h 8 &
		wait_until pane_count_is 3 || exit 1
		float=$(run display-message -p '#{pane_id}') || exit 1
		;;
	modal)
		float=$(run new-pane -O -PF '#{pane_id}' -x 30 -y 8 -X 5 -Y 3) ||
			exit 1
		;;
	float)
		float=$(run new-pane -A -PF '#{pane_id}' -x 30 -y 8 -X 5 -Y 3) ||
			exit 1
		;;
	esac
	check "$base" '#{window_zoomed_flag}:#{pane_zoomed_flag}' '1:1'
	check "$float" '#{pane_floating_flag}:#{pane_active}' '1:1'
	check "$base" "$GEOMETRY" '0,0 80x24'
	sleep 0.5
	[ ! -e "$DIR/winch" ] || fail "$kind: zoomed pane got SIGWINCH on open"
	check "$base" '#{@events}' ''
	geometry=$(run display-message -p -t "$float" "$GEOMETRY") || exit 1

	# Unzoom and zoom again with the floating pane open.
	run resize-pane -Z -t "$base"
	check "$base" '#{window_zoomed_flag}' 0
	check "$float" "$GEOMETRY" "$geometry"
	run resize-pane -Z -t "$base"
	check "$float" "$GEOMETRY" "$geometry"
	sleep 0.5
	rm -f "$DIR/winch"
	run set -g @events ''

	run kill-pane -t "$float"
	check "$base" '#{window_zoomed_flag}:#{pane_active}' '1:1'
	check "$base" "$GEOMETRY" '0,0 80x24'
	wait
	sleep 0.5
	[ ! -e "$DIR/winch" ] || fail "$kind: zoomed pane got SIGWINCH on close"
	check "$base" '#{@events}' ''

	# Open and close again, without unzooming.
	float=$(run new-pane -A -PF '#{pane_id}' -x 30 -y 8 -X 5 -Y 3) ||
		exit 1
	run kill-pane -t "$float"
	sleep 0.5
	[ ! -e "$DIR/winch" ] || fail "$kind: zoomed pane got SIGWINCH"
	check "$base" '#{@events}' ''
	check "$base" '#{window_zoomed_flag}:#{pane_active}' '1:1'
done

# Unzooming after the floating panes have gone restores the layout.
run resize-pane -Z -t "$base"
check "$base" '#{window_layout}' "$layout"
case "$(run show -gv @events)" in
*unzoomed*) ;;
*) fail "no window-unzoomed hook" ;;
esac

exit 0
