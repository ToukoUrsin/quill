#!/bin/bash
# A/B: the previous image (v6, decoder restarted by fork) against the current one (v7, warm standby), side by side, benches D and H.
#   run-ab.sh -> out-ab/ (D6 H6 D7 H7)
cd "$(dirname "$0")"
hold() { for s in user.slice system.slice init.scope; do sudo -n systemctl set-property --runtime $s AllowedCPUs=$1; done; }
hold 0,6
sudo -n systemd-run --wait --collect --quiet --slice=bench.slice -p AllowedCPUs=1-4,7-10 -p LimitMEMLOCK=infinity \
  -p User=$USER -p WorkingDirectory=$PWD -E HOME=$HOME -E PATH=$PATH -E QEMU_LOCK=1 \
  bash -c 'IMG=img-v6 ./run-set.sh out-ab6 D 1 H 3 & IMG=img-v7 ./run-set.sh out-ab7 D 2 H 4 & wait'
hold 0-4,6-10
for c in 5 11; do echo performance | sudo -n tee /sys/devices/system/cpu/cpu$c/cpufreq/scaling_governor > /dev/null; done
echo ABDONE
