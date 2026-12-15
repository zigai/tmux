#!/bin/sh

# A piped control client has an empty ttyname; it must not match an empty pane
# TTY in server_client_check_nested() when TMUX is set in the environment.

PATH=/bin:/usr/bin:/usr/local/bin
TERM=screen
export PATH TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX_CMD="$TEST_TMUX -Lnested-empty-tty$$ -f/dev/null"
trap '$TMUX_CMD kill-server 2>/dev/null' 0 1 15

$TMUX_CMD new-session -d -s main || exit 1
$TMUX_CMD split-window -d -t main "" || exit 1

SOCK=$($TMUX_CMD display-message -p '#{socket_path}') || exit 1
PID=$($TMUX_CMD display-message -p '#{pid}') || exit 1

OUT=$(TMUX="$SOCK,$PID,0" $TEST_TMUX -S "$SOCK" -f/dev/null -C \
	attach-session -t '$0' \; display-message -p OK </dev/null 2>&1) || {
	printf '%s\n' "$OUT" >&2
	exit 1
}

case "$OUT" in
*OK*)
	;;
*)
	printf 'unexpected control output:\n%s\n' "$OUT" >&2
	exit 1
	;;
esac

exit 0
