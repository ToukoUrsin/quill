#!/bin/bash
# The benches on the current image (v11: v10 plus the language model, quillsay at RR 10, running through every bench) while the live demo keeps its own core (CPU 5 and its sibling 11, tools/live):
# the same two batches as run-isolated.sh plus bench H, with every other host process held on CPUs 0 and 6.
#   IMG=img-v11 run-v11.sh [a|b]   -> out-v11a/ (A F G C) and out-v11b/ (D E B H); no argument: both
cd "$(dirname "$0")"
hold() { for s in user.slice system.slice init.scope; do sudo -n systemctl set-property --runtime $s AllowedCPUs=$1; done; }
run() {
  sudo -n systemd-run --wait --collect --quiet --slice=bench.slice -p AllowedCPUs=1-4,7-10 -p LimitMEMLOCK=infinity \
    -p User=$USER -p WorkingDirectory=$PWD -E HOME=$HOME -E PATH=$PATH -E IMG=${IMG:-img-secure} -E QEMU_LOCK=1 ./run-set.sh "$@"
}
hold 0,6
[ "${1:-a}" = a ] && run out-v11a A 1 F 2 G 3 C 4
[ "${1:-b}" = b ] && run out-v11b D 1 E 2 B 3 H 4
hold 0-4,6-10
for c in 5 11; do echo performance | sudo -n tee /sys/devices/system/cpu/cpu$c/cpufreq/scaling_governor > /dev/null; done
echo V11DONE $1
