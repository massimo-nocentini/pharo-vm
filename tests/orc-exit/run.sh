#!/usr/bin/env bash
# run.sh - the VM leaves while LLVMOrcPlugin compiles
#
#   tests/orc-exit/run.sh [--rounds N] [--jobs N] [--only CASES] <pharo> <image>
#
# exit() destroys the static objects of LLVM. When the compiler thread of the
# plugin was still at work the VM crashed at quit, after its last output. Each
# case runs exit.st in a copy of <image>, which needs LLVM-Orc (llvm.st):
#
#   sync-quit    quit after a compilation on the VM thread
#   async-quit   quit while the compiler thread works on a queue of 6 jobs
#   async-save   the same, saving the image, which must then start again
#   idle-quit    quit while the background worker compiles (PHARO_LLVM_ORC_IDLE=1)
#   async-nowait the same as async-quit with PHARO_LLVM_ORC_EXIT_WAIT_MS=0: the VM
#                leaves without waiting for LLVM, with the same exit status
#   async-term   SIGTERM while the compiler thread works
#   sync-term    SIGTERM while the VM thread compiles
#   async-kill   SIGKILL while the compiler thread works; the disk cache that it
#                leaves must serve the next session
#
# A round passes when the exit status is the expected one (0, 143, 137), nothing
# reports a crash or an LLVM error, and the VM is gone 5 seconds after it was told
# to leave. The delay before leaving differs from round to round.
#
# Linux. --rounds defaults to 5, --jobs (parallel VMs) to 4. KEEP=1 keeps the work directory.
# Exit status: 0 all passed, 1 a round failed, 2 usage.
set -u
rounds=5 jobs=4 only=sync-quit,async-quit,async-save,idle-quit,async-nowait,async-term,sync-term,async-kill
usage() { echo "usage: run.sh [--rounds N] [--jobs N] [--only CASES] <pharo> <image>" >&2; exit 2; }
while [ $# -gt 2 ]; do
  case "$1" in
    --rounds) rounds=$2; shift 2 ;;
    --jobs) jobs=$2; shift 2 ;;
    --only) only=$2; shift 2 ;;
    *) usage ;;
  esac
done
[ $# -eq 2 ] && [ -x "$1" ] && [ -f "$2" ] || usage
vm=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
image=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/orc-exit.XXXXXX") || exit 2

run_vm() { # <seconds> <arguments of the image>...
  timeout -k 5 "$1" "$vm" --headless test.image --no-default-preferences "${@:2}"
}

round() { # <case> <round>
  local name=$1 dir="$work/$1-$2" want=0 how=quit sig="" status t0 t1 pid i problem=""
  mkdir -p "$dir/tmp"
  cd "$dir" || return 1
  cp "$image" test.image
  cp "${image%.image}.changes" test.changes 2>/dev/null
  for i in "$(dirname "$image")"/*.sources; do [ -e "$i" ] && ln -s "$i" .; done
  export TMPDIR="$dir/tmp" PHARO_LLVM_ORC_CACHE_DIR="$dir/cache"
  export ORC_EXIT_CASE=${name%%-*} ORC_EXIT_DELAY=$((50 + ($2 * 370) % 1900))
  unset PHARO_LLVM_ORC PHARO_LLVM_ORC_IDLE PHARO_LLVM_ORC_EXIT_WAIT_MS
  case "$name" in
    async-save) how=save ;;
    async-nowait) export PHARO_LLVM_ORC_EXIT_WAIT_MS=0 ;;
    idle-quit) export PHARO_LLVM_ORC_IDLE=1 ;;
    *-term) how='wait' sig=TERM want=143 ;;
    *-kill) how='wait' sig=KILL want=137 ;;
  esac
  export ORC_EXIT_HOW=$how
  "$vm" --headless test.image --no-default-preferences st "$here/exit.st" > log 2>&1 &
  pid=$!
  local marker='ORC-EXIT leaving'
  [ -n "$sig" ] && marker='ORC-EXIT started'
  for ((i = 0; i < 1200; i++)); do
    grep -aq "$marker" log && break
    kill -0 $pid 2>/dev/null || break
    sleep 0.05
  done
  if [ -n "$sig" ]; then
    sleep "$(awk -v d="$ORC_EXIT_DELAY" 'BEGIN { print d / 1000 }')"
    kill -$sig $pid
  fi
  t0=$(date +%s%N)
  # saving the image takes its own time
  local limit=100; [ $how = save ] && limit=600
  for ((i = 0; i < limit; i++)); do kill -0 $pid 2>/dev/null || break; sleep 0.05; done
  if kill -0 $pid 2>/dev/null; then problem="still running"; kill -KILL $pid; fi
  wait $pid 2>/dev/null; status=$?
  t1=$(date +%s%N)
  grep -aq "$marker" log || problem="$problem, no '$marker'"
  [ $status -eq $want ] || problem="$problem, status $status instead of $want"
  grep -aqE 'Segmentation fault|error: |Not in VM thread|terminate called|Recursive fault' log && problem="$problem, crash or LLVM error reported"
  if [ -z "$problem" ]; then
    case "$name" in
      async-save | async-kill)
        run_vm 120 eval "[ (LLVMOrcEngine default enable; compileAndInstall: Float >> #absPrintExactlyOn:base: optLevel: 3) notNil and: [ 0.1 printString = '0.1' ] ] value" > again 2>&1
        tail -n 1 again | grep -q 'true$' || problem="the next session failed: $(tail -n 1 again)" ;;
    esac
  fi
  rm -f test.image test.changes
  [ -z "$problem" ] && echo "ok   $name $2 delay=$ORC_EXIT_DELAY left_ms=$(((t1 - t0) / 1000000))" && return 0
  echo "FAIL $name $2 delay=$ORC_EXIT_DELAY: ${problem#, } ($dir)"
  return 1
}

for ((r = 1; r <= rounds; r++)); do
  for name in ${only//,/ }; do
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do wait -n 2>/dev/null || sleep 0.1; done
    (round "$name" "$r") >> "$work/results" 2>/dev/null &
  done
done
wait
sort "$work/results"
total=$((rounds * $(echo "${only//,/ }" | wc -w)))
passed=$(grep -c '^ok ' "$work/results")
echo "orc-exit: $passed of $total rounds passed"
[ "$passed" -eq "$total" ] || { echo "kept $work"; exit 1; }
[ "${KEEP:-0}" = 1 ] && echo "kept $work" || rm -rf "$work"
exit 0
