#!/bin/bash
# ci-watch.sh - runs a test that must end, for the CI (macOS has no timeout)
#
#   bash ci-watch.sh <seconds> <log> <command> [<argument>...]
#
# The output of the command goes to <log>, then to the standard output.  The
# status is the command's; or 124 when it still runs after <seconds>: then the
# log also gets the processes of the user, and on macOS what each process of
# the command is waiting for (sample(1)), and they are killed.

limit=$1 log=$2
shift 2
set -m      # the command gets a process group of its own
"$@" > "$log" 2>&1 < /dev/null &
pid=$!
seconds=0
while kill -0 $pid 2> /dev/null && test $seconds -lt "$limit"; do
    sleep 1
    seconds=$((seconds + 1))
done
if kill -0 $pid 2> /dev/null; then
    {
        echo "ci-watch: still running after $limit s: $*"
        ps -U "$(id -u)" -o pid,ppid,pgid,stat,etime,command
        if command -v sample > /dev/null; then
            # (sudo: the VM has the hardened runtime)
            for one in $(pgrep -g $pid); do sudo -n sample "$one" 2 -file /dev/stdout; done
        fi
    } >> "$log" 2>&1
    kill -TERM -- -$pid
    sleep 2
    kill -KILL -- -$pid 2> /dev/null
    status=124
else
    wait $pid
    status=$?
fi 2> /dev/null
cat "$log"
echo "ci-watch: exit status $status after $seconds s: $*"
exit $status
