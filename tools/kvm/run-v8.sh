#!/bin/bash
# The benches on the current image (v8: warm standby decoder woken by a robust mutex) while the live demo keeps its own core (CPU 5 and its sibling 11, tools/live):
# the same two batches as run-isolated.sh plus bench H, with every other host process held on CPUs 0 and 6.
#   IMG=img-v8 run-v8.sh   -> out-v8a/ (A F G C) and out-v8b/ (D E B H)
cd "$(dirname "$0")"
hold() { for s in user.slice system.slice init.scope; do sudo -n systemctl set-property --runtime $s AllowedCPUs=$1; done; }
run() {
  sudo -n systemd-run --wait --collect --quiet --slice=bench.slice -p AllowedCPUs=1-4,7-10 -p LimitMEMLOCK=infinity \
    -p User=$USER -p WorkingDirectory=$PWD -E HOME=$HOME -E PATH=$PATH -E IMG=${IMG:-img-secure} -E QEMU_LOCK=1 ./run-set.sh "$@"
}
hold 0,6
run out-v8a A 1 F 2 G 3 C 4
run out-v8b D 1 E 2 B 3 H 4
hold 0-4,6-10
for c in 5 11; do echo performance | sudo -n tee /sys/devices/system/cpu/cpu$c/cpufreq/scaling_governor > /dev/null; done
echo V8DONE
