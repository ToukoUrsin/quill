#!/bin/bash
# The benches as published: two batches of guests side by side (run-set.sh), inside a systemd slice that owns
# host CPUs 1-4 and their hyperthread siblings 7-10. For the run, every other process on the host (desktop,
# browser, system services) is held on CPUs 0, 5, 6 and 11, so nothing else ever runs on a bench core or its
# sibling. Guest RAM is locked in host memory (QEMU_LOCK). Needs passwordless sudo for systemctl and systemd-run.
#   run-isolated.sh   -> out-main1/ (A F G C) and out-main2/ (D E B)
cd "$(dirname "$0")"
HOUSE_CPUS=0,5,6,11
hold() { for s in user.slice system.slice init.scope; do sudo -n systemctl set-property --runtime $s AllowedCPUs=$1; done; }
run() {
  sudo -n systemd-run --wait --collect --quiet --slice=bench.slice -p AllowedCPUs=1-4,7-10 -p LimitMEMLOCK=infinity \
    -p User=$USER -p WorkingDirectory=$PWD -E HOME=$HOME -E PATH=$PATH -E IMG=${IMG:-img-secure} -E QEMU_LOCK=1 ./run-set.sh "$@"
}
hold $HOUSE_CPUS
run out-main1 A 1 F 2 G 3 C 4
run out-main2 D 1 E 2 B 3
hold ""
