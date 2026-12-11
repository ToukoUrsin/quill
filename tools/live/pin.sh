#!/bin/bash
# The live demo host (the laptop the benches ran on) gives the QNX guest behind hk-quill.fly.dev one physical core
# of its own, as the benches do: the quill-live service runs in live.slice on CPU 5 and its sibling 11, its vCPU at
# SCHED_FIFO 20 (vcpu.sh), and every other process on the host is held off that core. Device interrupts are moved off
# it and its deep sleep states are switched off (all at run time: a reboot undoes them). Needs passwordless sudo.
#   pin.sh [HOUSE_CPUS]   default 0-4,6-10; while run-isolated.sh holds the bench cores, pass 0,6
cd "$(dirname "$0")"
house=${1:-0-4,6-10}
for s in user.slice system.slice init.scope; do sudo -n systemctl set-property --runtime $s AllowedCPUs=$house; done
sudo -n install -m 644 live.slice /etc/systemd/system/live.slice
sudo -n install -D -m 644 quill-live.conf /etc/systemd/system/quill-live.service.d/live.conf
sudo -n systemctl daemon-reload
for c in 5 11; do
  echo performance | sudo -n tee /sys/devices/system/cpu/cpu$c/cpufreq/scaling_governor > /dev/null
  # no deep sleep on the live core: an idle vCPU halts, and waking a core from C6-C10 can take a millisecond or more
  for s in /sys/devices/system/cpu/cpu$c/cpuidle/state*; do case $(cat $s/name) in POLL|C1) ;; *) echo 1 | sudo -n tee $s/disable > /dev/null;; esac; done
done
# device interrupts go to the house CPUs, not the live core
for i in /proc/irq/[0-9]*; do echo $house | sudo -n tee $i/smp_affinity_list > /dev/null 2>&1; done
[ "$house" = 0-4,6-10 ] && echo 7df | sudo -n tee /proc/irq/default_smp_affinity > /dev/null
sudo -n systemctl restart quill-live
