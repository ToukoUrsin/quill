#!/bin/bash
# Boot the Quill image in QEMU (KVM when available, else TCG).
#   image/run-qemu.sh [serial-socket] [quillnet-port]
here="$(cd "$(dirname "$0")" && pwd)"
sock="${1:-/tmp/quill-serial.sock}"
port="${2:-7070}"
accel=tcg
[ -w /dev/kvm ] && accel=kvm
mem="${QEMU_MEM:-256M}"
img="${IMAGE_DIR:-$here/vm/output}"
disk="$img/disk-qemu.qcow2"
snap="-snapshot"
if [ -n "${QEMU_DISK:-}" ]; then
  disk=$QEMU_DISK; snap=""
elif [ "${QEMU_RESTORE:-1}" = 1 ] && qemu-img snapshot -l "$disk" 2>/dev/null | grep -qw booted; then
  run=$(mktemp /tmp/quill-disk.XXXXXX); cp "$disk" "$run"; disk=$run; snap="-loadvm booted"
  (sleep 30; rm -f "$run") &
fi
tcgopt=""; icount=""; lock=""
[ -n "${QEMU_LOCK:-}" ] && lock="-overcommit mem-lock=on"   # keep the guest's RAM in host memory
if [ $accel = tcg ]; then
  tcgopt=",tb-size=${QEMU_TB_MB:-64}"
  [ "${QEMU_ICOUNT:-0}" = 1 ] && icount="-icount shift=auto,sleep=on"
fi
exec qemu-system-x86_64 -accel $accel$tcgopt -m $mem -smp 1 -cpu "${QEMU_CPU:-max}" \
  -kernel "$img/ifs.bin" \
  -drive file="$disk",if=ide,id=drv0 $snap \
  -netdev user,id=net0,hostfwd=tcp:127.0.0.1:${port}-:7070 \
  -device virtio-net-pci,netdev=net0 \
  -chardev socket,id=ser0,path="$sock",server=on,wait=off,logfile="${SERIAL_LOG:-/dev/null}" \
  -serial chardev:ser0 -display none -monitor none $lock $icount ${QEMU_EXTRA:-}
