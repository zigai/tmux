#!/bin/sh

# display-popup -p borrows an existing pane as the popup and parks it back in
# its home window when the popup is closed.

PATH=/bin:/usr/bin
TERM=screen
export TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"
. ./regress-common.inc

trap stop_servers 0 1 15

fail()
{
	echo "FAIL: $*" >&2
	exit 1
}

check_ok()
{
	$TMUX "$@" || fail "command failed: $*"
}

check_error()
{
	want=$1
	shift
	got=$($TMUX "$@" 2>&1) && fail "command succeeded: $*"
	[ "$got" = "$want" ] || fail "$*: got '$got', expected '$want'"
}

fmt()
{
	$TMUX display-message -p -t "$1" "$2"
}

expect()
{
	got=$(fmt "$1" "$2")
	[ "$got" = "$3" ] || fail "$4: $2 for $1 is '$got', expected '$3'"
}

expect_later()
{
	wait_for_output "$3" fmt "$1" "$2" ||
		fail "$4: $2 for $1 is '$(fmt "$1" "$2")', expected '$3'"
}

popup()
{
	check_ok display-popup -c "$CLIENT" "$@"
}

pane_gone()
{
	! $TMUX list-panes -a -F '#{pane_id}' | grep -qx -- "$1"
}

geometry()
{
	$TMUX list-panes -t "$1" \
	    -F '#{pane_index} #{pane_left},#{pane_top} #{pane_width}x#{pane_height}'
}

$TMUX new-session -d -s scratch -x 80 -y 24 cat || exit 1
$TMUX new-session -d -s main -x 80 -y 24 cat || exit 1
$TMUX new-window -d -t main:1 cat
$TMUX new-window -d -t main:2 cat
$TMUX2 new-session -d -x 80 -y 25 "$TMUX attach -t main" || exit 1
$TMUX2 set -g status off
wait_for_clients 1 $TMUX || fail "client did not attach"
OUTER=$($TMUX2 list-panes -F '#{pane_id}')
CLIENT=$($TMUX list-clients -F '#{client_name}')

SP=$(fmt scratch: '#{pane_id}')
PID=$(fmt "$SP" '#{pane_pid}')
HOME_W=$(fmt scratch: '#{window_id}')
MAIN0=$(fmt main:0 '#{pane_id}')
check_ok send-keys -t "$SP" scratch-content Enter
wait_for_text scratch-content $TMUX capture-pane -p -t "$SP" ||
	fail "scratch pane has no content"

# Attach: the same pane becomes the modal pane of main:0.
popup -t main:0 -p "$SP" -w 60 -h 16
expect main:0 '#{window_modal_pane}' "$SP" "attach"
expect main:0 '#{pane_id}' "$SP" "attach active"
expect "$SP" '#{window_id}' "$(fmt main:0 '#{window_id}')" "attach window"
expect "$SP" '#{pane_pid}' "$PID" "attach pid"
expect "$SP" '#{pane_width}x#{pane_height}' 58x14 "attach size"
expect scratch: '#{window_panes}' 1 "placeholder"
[ "$(fmt scratch: '#{pane_id}')" != "$SP" ] || fail "no placeholder"
wait_for_text scratch-content $TMUX2 capture-pane -p -t "$OUTER" ||
	fail "popup does not show the pane's content"
check_ok send-keys -t "$SP" typed-in-popup Enter
wait_for_text typed-in-popup $TMUX2 capture-pane -p -t "$OUTER" ||
	fail "popup did not show new input"

# Close with -C: the pane goes home with its process and content.
check_ok display-popup -C -t main:0
expect main:0 '#{window_modal_pane}' '' "-C"
expect main:0 '#{pane_id}' "$MAIN0" "-C focus"
expect "$SP" '#{window_id}' "$HOME_W" "-C home"
expect "$SP" '#{pane_pid}' "$PID" "-C pid"
expect "$SP" '#{pane_width}x#{pane_height}' 80x24 "-C size"
expect scratch: '#{window_panes}' 1 "-C placeholder"
expect scratch: '#{pane_id}' "$SP" "-C slot"
$TMUX capture-pane -p -t "$SP" | grep -q typed-in-popup ||
	fail "content lost after parking"

# Toggle: the second -p closes it, even when named by its home window.
popup -t main:0 -p scratch: -w 60 -h 16
expect main:0 '#{window_modal_pane}' "$SP" "toggle open"
popup -t main:0 -p scratch: -w 60 -h 16
expect main:0 '#{window_modal_pane}' '' "toggle close"
expect "$SP" '#{window_id}' "$HOME_W" "toggle home"

# Escape parks the pane without -E and is passed to the pane with -E.
popup -t main:0 -p "$SP"
$TMUX2 send-keys -t "$OUTER" Escape
expect_later main:0 '#{window_modal_pane}' '' "escape"
expect "$SP" '#{window_id}' "$HOME_W" "escape home"
expect "$SP" '#{pane_pid}' "$PID" "escape pid"
popup -t main:0 -p "$SP" -E
$TMUX2 send-keys -t "$OUTER" Escape
check_ok send-keys -t "$SP" Enter
wait_for_text '^[' $TMUX capture-pane -p -t "$SP" ||
	fail "-E did not pass Escape to the pane"
expect main:0 '#{window_modal_pane}' "$SP" "-E escape"
check_ok display-popup -C -t main:0

# A key binding toggles it while the popup has focus, also with -E.
check_ok bind -n C-p display-popup -p "$SP" -E
$TMUX2 send-keys -t "$OUTER" C-p
expect_later main:0 '#{window_modal_pane}' "$SP" "binding open"
$TMUX2 send-keys -t "$OUTER" C-p
expect_later main:0 '#{window_modal_pane}' '' "binding close"
expect "$SP" '#{window_id}' "$HOME_W" "binding home"
check_ok unbind -n C-p

# Moving between windows: opening it elsewhere takes it from the first window.
popup -t main:0 -p "$SP"
popup -t main:1 -p "$SP"
expect main:0 '#{window_modal_pane}' '' "move from main:0"
expect main:1 '#{window_modal_pane}' "$SP" "move to main:1"
check_ok select-window -t main:2
popup -t main:2 -p "$SP"
expect main:1 '#{window_modal_pane}' '' "move from main:1"
expect main:2 '#{window_modal_pane}' "$SP" "move to main:2"
expect "$SP" '#{pane_pid}' "$PID" "move pid"
check_ok display-popup -C -t main:2
expect "$SP" '#{window_id}' "$HOME_W" "move home"
check_ok select-window -t main:0

# Errors.
check_error "pane is in the target window" \
    display-popup -c "$CLIENT" -t scratch: -p "$SP"
check_error "no command allowed with -p" \
    display-popup -c "$CLIENT" -t main:0 -p "$SP" cat
$TMUX display-popup -c "$CLIENT" -t main:0 cat &
expect_later main:0 '#{?window_modal_pane,1,0}' 1 "normal popup"
check_error "window already has a modal pane" \
    display-popup -c "$CLIENT" -t main:0 -p "$SP"
check_ok display-popup -C -t main:0
expect_later main:0 '#{window_modal_pane}' '' "normal popup closed"
expect "$SP" '#{window_id}' "$HOME_W" "errors home"

# A multi-pane home window keeps its layout, and the pane gets its slot back.
check_ok new-window -d -t scratch:1 cat
check_ok split-window -d -h -t scratch:1 cat
check_ok split-window -d -v -t scratch:1.1 cat
MP=$(fmt scratch:1.1 '#{pane_id}')
BEFORE=$(geometry scratch:1)
popup -t main:0 -p "$MP"
[ "$(geometry scratch:1)" = "$BEFORE" ] ||
	fail "home layout changed while borrowed"
expect scratch:1 '#{window_panes}' 3 "multi-pane placeholder"
check_ok display-popup -C -t main:0
[ "$(geometry scratch:1)" = "$BEFORE" ] ||
	fail "home layout changed after parking"
expect scratch:1.1 '#{pane_id}' "$MP" "multi-pane slot"

# A zoomed home window stays zoomed.
check_ok select-pane -t "$MP"
check_ok resize-pane -Z -t "$MP"
popup -t main:0 -p "$MP"
expect scratch:1 '#{window_zoomed_flag}' 1 "zoomed home"
check_ok display-popup -C -t main:0
expect scratch:1 '#{window_zoomed_flag}' 1 "zoomed home parked"
expect scratch:1 '#{pane_id}' "$MP" "zoomed home active"
check_ok resize-pane -Z -t "$MP"

# Attaching over a zoomed window keeps it zoomed.
check_ok split-window -d -t main:0 cat
check_ok resize-pane -Z -t "$MAIN0"
popup -t main:0 -p "$SP"
expect main:0 '#{window_modal_pane}' "$SP" "zoomed target"
expect main:0 '#{window_zoomed_flag}' 1 "zoomed target flag"
check_ok display-popup -C -t main:0
expect main:0 '#{window_zoomed_flag}' 1 "zoomed target parked"
expect main:0 '#{pane_id}' "$MAIN0" "zoomed target focus"
check_ok resize-pane -Z -t "$MAIN0"

# Killing the window showing the popup sends the pane home.
check_ok new-window -d -t main:3 cat
popup -t main:3 -p "$SP"
check_ok kill-window -t main:3
expect "$SP" '#{window_id}' "$HOME_W" "killed target"
expect "$SP" '#{pane_pid}' "$PID" "killed target pid"
expect scratch: '#{window_panes}' 1 "killed target placeholder"

# If the popup is the window's last pane, closing it closes the window.
check_ok new-window -d -t main:4 cat
LAST=$(fmt main:4 '#{pane_id}')
popup -t main:4 -p "$SP"
check_ok kill-pane -t "$LAST"
expect main:4 '#{window_panes}' 1 "only popup left"
check_ok display-popup -C -t main:4
$TMUX list-windows -t main -F "#{window_index}" | grep -qx 4 &&
	fail "empty window left behind"
expect "$SP" '#{window_id}' "$HOME_W" "only popup home"

# The pane exits while borrowed: the popup and the home session go away.
check_ok new-session -d -s exit -x 80 -y 24 cat
EP=$(fmt exit: '#{pane_id}')
popup -t main:0 -p "$EP"
check_ok send-keys -t "$EP" C-d
expect_later main:0 '#{window_modal_pane}' '' "exit"
wait_until pane_gone "$EP" || fail "exited pane left behind"
wait_until eval "! $TMUX has-session -t exit 2>/dev/null" ||
	fail "exited pane's home session left behind"

# The pane is killed while borrowed.
check_ok new-session -d -s killed -x 80 -y 24 cat
check_ok split-window -d -t killed: cat
KP=$(fmt killed: '#{pane_id}')
popup -t main:0 -p "$KP"
check_ok kill-pane -t "$KP"
expect_later killed: '#{window_panes}' 1 "killed placeholder"
expect main:0 '#{window_modal_pane}' '' "killed modal"

# The home session is killed while borrowed: the pane goes with it.
check_ok new-session -d -s gone -x 80 -y 24 cat
GP=$(fmt gone: '#{pane_id}')
popup -t main:0 -p "$GP"
check_ok kill-session -t gone
wait_until pane_gone "$GP" || fail "pane outlived its home session"
expect_later main:0 '#{window_modal_pane}' '' "home killed"
expect main:0 '#{pane_id}' "$MAIN0" "home killed focus"

# The scratch pane survived all of the above.
expect "$SP" '#{pane_pid}' "$PID" "final pid"
expect "$SP" '#{window_id}' "$HOME_W" "final home"
$TMUX capture-pane -p -t "$SP" | grep -q scratch-content ||
	fail "content lost"

exit 0
