#!/bin/bash
# Run the benches, one single-CPU KVM guest each, at most three side by side so the host stays quiet.
#   run-benches.sh [BATCH...]   e.g. run-benches.sh "A D E" "B C"
cd "$(dirname "$0")"; mkdir -p out; rm -f out/ALLDONE
[ $# -gt 0 ] || set -- "A D E" "B C"
for batch in "$@"; do
  for k in $batch; do
    python3 session.py img-secure kvm bench-$k.txt out/bench-$k $((17080 + $(printf '%d' "'$k") - 65)) > out/bench-$k.drv 2>&1 &
  done
  wait
done
echo ALLDONE > out/ALLDONE
