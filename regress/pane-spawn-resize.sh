#!/bin/sh

# A new pane's process must start at the pane's size without a resize being
# queued for it: a queued resize would fire pane-resized and hold back the
# next real resize, such as one the process asks for itself, for 250 ms.
# Resizing a pane resizes its terminal before the command returns, so the
# process can check its size straight after the command.

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM

. ./regress-common.inc

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
DIR=$(test_tmpdir) || exit 1

cleanup()
{
	stop_server $TMUX
	rm -rf "$DIR"
}
trap cleanup 0
trap 'exit 1' 1 2 15

fail()
{
	echo "$*" >&2
	exit 1
}

# Record the starting size, resize the pane from inside it and record the
# size the terminal has once the command returns.
cat >"$DIR/resize.sh" <<EOF
name=\$1
shift
stty size >"$DIR/\$name.start"
$TMUX resize-pane -t "\$TMUX_PANE" "\$@" || exit 1
stty size >"$DIR/\$name.resized"
exec sleep 100
EOF

# Record the size each time the terminal is resized.
cat >"$DIR/watch.sh" <<EOF
trap 'stty size >"$DIR/watch"' WINCH
while :; do
	sleep 0.1
done
EOF

file_exists()
{
	[ -s "$1" ]
}

# Does the pane's terminal size match the size tmux has for it?
size_matches()
{
	expected=$($TMUX display-message -p -t "$1" \
	    '#{pane_height} #{pane_width}') || return 1
	[ "$(cat "$DIR/$2")" = "$expected" ]
}

check_size()
{
	wait_until file_exists "$DIR/$2" || exit 1
	wait_until size_matches "$1" "$2" ||
		fail "$2: got '$(cat "$DIR/$2")', pane is $($TMUX \
		    display-message -p -t "$1" '#{pane_height} #{pane_width}')"
}

resized_panes()
{
	$TMUX show -gv @resized
}

# Has the pane been reported resized the given number of times?
resized_count()
{
	n=$(resized_panes | tr ' ' '\n' | grep -c "^$1:")
	[ "$n" "$2" "$3" ]
}

$TMUX new-session -d -x 80 -y 24 "sh $DIR/watch.sh" || exit 1
$TMUX set -g default-shell /bin/sh || exit 1
$TMUX set -g remain-on-exit on || exit 1
$TMUX set -g pane-border-status top || exit 1
$TMUX set -g pane-scrollbars on || exit 1
first=$($TMUX display-message -p '#{pane_id}') || exit 1
$TMUX set-hook -g pane-resized \
    "set -gaF @resized '#{hook_pane}:#{pane_width}x#{pane_height} '" ||
	exit 1

# A floating pane. Its only resize is the one it asks for.
float=$($TMUX new-pane -PF '#{pane_id}' -x 40 -y 12 \
    "sh $DIR/resize.sh float -y 6") || exit 1
check_size "$float" float.resized
size=$($TMUX display-message -p -t "$float" '#{pane_width}x#{pane_height}')
wait_for_output "$float:$size " resized_panes || fail "float: $(resized_panes)"
[ "$(cat "$DIR/float.start")" != "$(cat "$DIR/float.resized")" ] ||
	fail "float: size did not change"
$TMUX kill-pane -t "$float" || exit 1

# A tiled pane. The existing pane must still be resized and told about it.
$TMUX set -g @resized '' || exit 1
tiled=$($TMUX split-window -PF '#{pane_id}' \
    "sh $DIR/resize.sh tiled -y 5") || exit 1
check_size "$tiled" tiled.resized
check_size "$first" watch
wait_until resized_count "$first" -ge 1 || fail "tiled: $(resized_panes)"
wait_until resized_count "$tiled" -eq 1 || fail "tiled: $(resized_panes)"

# A respawned pane must not keep resizes queued while it was dead.
$TMUX respawn-pane -k -t "$tiled" 'exit 0' || exit 1
wait_for_output 1 $TMUX display-message -p -t "$tiled" '#{pane_dead}' ||
	exit 1
$TMUX resize-pane -t "$tiled" -y 8 || exit 1
$TMUX respawn-pane -t "$tiled" "sh $DIR/resize.sh respawn -y 4" || exit 1
check_size "$tiled" respawn.resized

exit 0
