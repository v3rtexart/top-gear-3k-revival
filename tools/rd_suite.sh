#!/bin/sh
# run the test suite (tests/suite.txt) on readable C with fibers; report interpreter use per run
# usage: tools/rd_suite.sh OUTDIR [extra env...]
cd "$(dirname "$0")/.."
O=${1:-/tmp/rd_suite}; mkdir -p $O
grep -v "^#" tests/suite.txt | while read n s f; do
  echo "HOOKS=on RD=1 GEN=0 INTERP_PROF=1 RD_LOG=1 THREADLOG=1 ./emu/tg3kemu rom/tg3k.smc $f $O/$n $s $((f-1)) > /dev/null 2> $O/$n.err"
done | xargs -P 2 -I{} sh -c "{}"
for n in $(grep -v "^#" tests/suite.txt | awk '{print $1}'); do
  printf "%-8s " $n; grep -h "^frames=" $O/$n.err | sed 's/rom_code.*//' | tr '\n' ' '; grep -h "^\[fiber\]" $O/$n.err
done
