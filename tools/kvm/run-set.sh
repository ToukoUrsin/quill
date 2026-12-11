#!/bin/bash
# Run benches side by side, each guest vCPU pinned to its own host CPU at SCHED_FIFO 20, and QEMU's other
# threads on that core's hyperthread sibling (SIB=6: CPU N's sibling is N+6 on the 6-core laptop): run-set.sh OUT X CPU [Y CPU ...]
cd "$(dirname "$0")"; out=$1; shift; mkdir -p $out; rm -f $out/ALLDONE
old=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)
echo performance | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor > /dev/null
while [ $# -gt 1 ]; do
  PIN=$2 HOUSE=$(( $2 + ${SIB:-6} )) RTPRIO=20 python3 session.py ${IMG:-img-secure} kvm bench-$1.txt $out/bench-$1 $((17100 + $2)) > $out/bench-$1.drv 2>&1 &
  shift 2
done
wait
echo "$old" | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor > /dev/null
echo ALLDONE > $out/ALLDONE
