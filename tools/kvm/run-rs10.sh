#!/bin/bash
# The runaway smoke runs again on the v10 image, both at once inside the fenced bench slice: IMG=img-v10 run-rs10.sh -> out-rs10/
cd "$(dirname "$0")"
cp runaway-smoke.txt bench-RS1.txt; cp runaway-smoke2.txt bench-RS2.txt
hold() { for s in user.slice system.slice init.scope; do sudo -n systemctl set-property --runtime $s AllowedCPUs=$1; done; }
hold 0,6
sudo -n systemd-run --wait --collect --quiet --slice=bench.slice -p AllowedCPUs=1-4,7-10 -p LimitMEMLOCK=infinity \
  -p User=$USER -p WorkingDirectory=$PWD -E HOME=$HOME -E PATH=$PATH -E IMG=${IMG:-img-v10} -E QEMU_LOCK=1 ./run-set.sh out-rs10 RS1 1 RS2 2
hold 0-4,6-10
for c in 5 11; do echo performance | sudo -n tee /sys/devices/system/cpu/cpu$c/cpufreq/scaling_governor > /dev/null; done
echo RSDONE
