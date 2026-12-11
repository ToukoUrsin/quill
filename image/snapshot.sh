#!/bin/bash
# Boot the image once and save the running system as the qcow2 snapshot "booted", so a cold start
# resumes it in seconds instead of booting QNX on a small shared CPU.
#   image/snapshot.sh [image-dir]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
img="${1:-$here/vm/output}"
work=$(mktemp -d); mon=$work/mon.sock
cp "$img/disk-qemu.qcow2" "$work/disk.qcow2"
QEMU_DISK="$work/disk.qcow2" QEMU_EXTRA="-monitor unix:$mon,server=on,wait=off" SERIAL_LOG=$work/serial.log \
  IMAGE_DIR="$img" "$here/run-qemu.sh" "$work/serial.sock" 17999 &
q=$!
for i in $(seq 900); do grep -aq "quilld: network loaded" $work/serial.log 2>/dev/null && break; sleep 1; done
grep -aq "quilld: network loaded" $work/serial.log || { echo "snapshot: QNX did not come up"; cat $work/serial.log; kill $q; exit 1; }
sleep 5
printf 'stop\nsavevm booted\nquit\n' | socat - UNIX-CONNECT:$mon >/dev/null
wait $q || true
qemu-img snapshot -l "$work/disk.qcow2"
mv "$work/disk.qcow2" "$img/disk-qemu.qcow2"
rm -rf "$work"
