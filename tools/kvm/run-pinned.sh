#!/bin/bash
# All five benches at once, each guest's vCPU pinned to its own physical core of the host at real-time priority,
# with the host's CPU governor at "performance" for the run (restored after).
#   run-pinned.sh   -> out-pinned/bench-X.{serial,stream.jsonl,drv}
cd "$(dirname "$0")"; mkdir -p out-pinned; rm -f out-pinned/ALLDONE
old=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)
echo performance | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor > /dev/null
cpu=1
for k in A B C D E; do
  PIN=$cpu RTPRIO=20 python3 session.py img-secure kvm bench-$k.txt out-pinned/bench-$k $((17090 + cpu)) > out-pinned/bench-$k.drv 2>&1 &
  cpu=$((cpu + 1))
done
wait
echo "$old" | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor > /dev/null
echo ALLDONE > out-pinned/ALLDONE
