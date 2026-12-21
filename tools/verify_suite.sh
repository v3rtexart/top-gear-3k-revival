#!/bin/sh
# verify every readable routine against the original on the whole test suite
# usage: tools/verify_suite.sh OUTDIR [per-routine limit]
cd "$(dirname "$0")/.."
O=${1:-/tmp/verify_suite}; L=${2:-2000}; mkdir -p $O
grep -v "^#" tests/suite.txt | while read n s f; do
  echo "HOOKS=verify RD=1 GEN=0 VERIFY_PER_HOOK=$L ./emu/tg3kemu rom/tg3k.smc $f $O/$n $s > /dev/null 2> $O/$n.err"
done | xargs -P 2 -I{} sh -c "{}"
for n in $(grep -v "^#" tests/suite.txt | awk '{print $1}'); do printf "%-8s " $n; grep -h "^\[rd\]" $O/$n.err; done
grep -h "^\[verify\] [a-zA-Z_0-9]* call" $O/*.err | head -20
