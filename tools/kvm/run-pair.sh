#!/bin/bash
# Re-run two benches pinned, with chosen host CPUs: run-pair.sh OUT X CPU Y CPU
cd "$(dirname "$0")"; out=$1; shift; mkdir -p $out; rm -f $out/ALLDONE
old=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)
echo performance | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor > /dev/null
while [ $# -gt 1 ]; do
  PIN=$2 RTPRIO=20 python3 session.py img-secure kvm bench-$1.txt $out/bench-$1 $((17100 + $2)) > $out/bench-$1.drv 2>&1 &
  shift 2
done
wait
echo "$old" | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor > /dev/null
echo ALLDONE > $out/ALLDONE
