#!/bin/bash
# Pins the live guest like a bench guest: its vCPU thread on LIVE_CPU at SCHED_FIFO 20, QEMU's other threads on
# that core's hyperthread sibling. Called by server/server.js (ON_QEMU) with the PID it started; nice and
# run-qemu.sh both exec, so that PID becomes QEMU itself.
#   vcpu.sh PID
pid=$1; cpu=${LIVE_CPU:-5}; sib=${LIVE_SIB:-11}
for i in $(seq 100); do
  if [[ $(cat /proc/$pid/comm 2>/dev/null) == qemu-system* ]]; then
    for t in /proc/$pid/task/*; do
      tid=${t##*/}
      if [[ $(cat $t/comm) == CPU*KVM* ]]; then sudo -n taskset -pc $cpu $tid > /dev/null && sudo -n chrt -f -p 20 $tid && v=$tid
      else sudo -n taskset -pc $sib $tid > /dev/null; fi
    done
    [ -n "${v:-}" ] && { echo "vcpu.sh: vCPU thread $v on CPU $cpu at SCHED_FIFO 20, other QEMU threads on CPU $sib"; exit 0; }
  fi
  sleep 0.2
done
echo "vcpu.sh: no vCPU thread in $pid" >&2; exit 1
