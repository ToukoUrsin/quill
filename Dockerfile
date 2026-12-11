# Quill on Fly: the QNX 8.0 image in QEMU plus a small Node web server.
# The QNX image (image/vm/output) is built with image/build.sh; it is not in git.
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends qemu-system-x86 qemu-utils socat nodejs ca-certificates \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY image/run-qemu.sh image/snapshot.sh image/
# the web server's build: same binaries and policy, cortexd plays at 0.4x (CORTEX_ARGS="-p 25000")
# because this CPU is emulated; the deadline scales with the pace (two bin periods), and the decoder's
# watchdog waits 400 ms instead of 50 (QUILLD_ARGS="-W 400")
COPY image/vm-fly/output/ifs.bin image/vm-fly/output/disk-qemu.qcow2 image/vm/output/
RUN image/snapshot.sh
COPY server server
COPY web web
ENV PORT=8080
EXPOSE 8080
CMD ["node", "server/server.js"]
