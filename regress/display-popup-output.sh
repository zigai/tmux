#!/bin/sh

# A large burst of popup output arrives intact and in order.

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"
. ./regress-common.inc
TESTDIR=$(mktemp -d) || exit 1
IN=$TESTDIR/in
OUT=$TESTDIR/out

cleanup()
{
	stop_servers
	rm -rf "$TESTDIR"
}
trap cleanup 0 1 15

fail()
{
	echo "FAIL: $*" >&2
	exit 1
}

i=1
while [ $i -le 1200 ]; do
	printf 'line %05d abcdefghijklmnopqrstuvwxyz0123456789\n' $i
	i=$((i + 1))
done >"$IN"

$TMUX new-session -d -x 80 -y 24 'cat' || exit 1
$TMUX set -g history-limit 5000
$TMUX2 new-session -d -x 80 -y 25 "$TMUX attach" || exit 1
sleep 1
CLIENT=$($TMUX list-clients -F '#{client_name}' | head -1)
[ -n "$CLIENT" ] || exit 1

$TMUX display-popup -c "$CLIENT" -w 70 -h 20 -E \
    "sh -c 'cat $IN; printf DONE; exec cat'" &

i=0
while :; do
	POPUP=$($TMUX list-panes -F '#{pane_modal_flag} #{pane_id}' |
	    awk '$1 == 1 { print $2 }')
	if [ -n "$POPUP" ] &&
	    $TMUX capture-pane -p -t "$POPUP" | grep -q '^DONE'; then
		break
	fi
	[ $i -eq 50 ] && fail "popup output did not finish"
	i=$((i + 1))
	sleep 0.1
done

$TMUX capture-pane -p -S - -E - -t "$POPUP" | grep '^line ' >"$OUT"
cmp -s "$IN" "$OUT" || fail "popup output differs"

exit 0
