#!/bin/sh

# A popup command that is a simple list of words is run without the shell,
# anything else still goes through default-shell.

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"
. ./regress-common.inc
TESTDIR=$(mktemp -d) || exit 1
LOG=$TESTDIR/log
FAILED=0

cleanup()
{
	stop_servers
	rm -rf "$TESTDIR"
}
trap cleanup 0 1 15

bad()
{
	echo "FAIL: $*" >&2
	FAILED=1
}

popup()
{
	: >"$LOG"
	$TMUX display-popup -c "$CLIENT" -E "$@" || bad "popup failed: $*"
}

used_shell()
{
	[ -s "$LOG" ]
}

mkdir "$TESTDIR/bin" || exit 1
printf '#!/bin/sh\necho "$*" >>%s\nPATH=%s:$PATH\nexec /bin/sh "$@"\n' \
    "$LOG" "$TESTDIR/bin" >"$TESTDIR/shell"
printf '#!/bin/sh\ntouch %s\n' "$TESTDIR/f" >"$TESTDIR/bin/shellonly"
chmod +x "$TESTDIR/shell" "$TESTDIR/bin/shellonly"

$TMUX new-session -d -x 80 -y 24 'cat' || exit 1
$TMUX set -g default-shell "$TESTDIR/shell"
$TMUX2 new-session -d -x 80 -y 25 "$TMUX attach" || exit 1
sleep 1
CLIENT=$($TMUX list-clients -F '#{client_name}' | head -1)
[ -n "$CLIENT" ] || exit 1

# Simple command with arguments runs directly.
popup "touch $TESTDIR/a1 $TESTDIR/a2"
[ -f "$TESTDIR/a1" ] && [ -f "$TESTDIR/a2" ] || bad "1: files not created"
used_shell && bad "1: simple command used the shell"

# Single-quoted arguments are kept as one literal word.
popup "touch '$TESTDIR/b c' $TESTDIR/'b;d'"
[ -f "$TESTDIR/b c" ] && [ -f "$TESTDIR/b;d" ] ||
	bad "2: quoted files not created"
used_shell && bad "2: quoted command used the shell"

# Shell syntax goes through the shell.
popup "touch $TESTDIR/c1 && touch $TESTDIR/c2"
[ -f "$TESTDIR/c1" ] && [ -f "$TESTDIR/c2" ] || bad "3a: && not run"
used_shell || bad "3a: && did not use the shell"

popup "echo x | tee $TESTDIR/c3"
[ -f "$TESTDIR/c3" ] || bad "3b: pipe not run"
used_shell || bad "3b: pipe did not use the shell"

$TMUX set-environment -g POPUPFILE "$TESTDIR/c4"
popup 'touch $POPUPFILE'
[ -f "$TESTDIR/c4" ] || bad "3c: variable not expanded"
used_shell || bad "3c: variable did not use the shell"

popup "touch '$TESTDIR/c5'' x'"
[ -f "$TESTDIR/c5 x" ] || bad "3d: adjacent quotes not run"
used_shell || bad "3d: adjacent quotes did not use the shell"

# Shell builtins and commands only the shell can find use the shell.
popup "echo x"
used_shell || bad "4a: builtin did not use the shell"

popup "shellonly"
[ -f "$TESTDIR/f" ] || bad "4b: command not found through the shell"
used_shell || bad "4b: missing command did not fall back to the shell"

exit $FAILED
