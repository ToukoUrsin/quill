#!/usr/bin/env python3
"""Boot a Quill image under QEMU and drive its serial console from a script.
   session.py IMAGE_DIR ACCEL SCRIPT OUT_PREFIX [PORT]
   Writes OUT_PREFIX.serial (everything the console printed) and, while 'stream on' is active,
   OUT_PREFIX.stream.jsonl (each JSON line quillnet sent on TCP 7070, with the host time it arrived).
   Env: PIN=CPU puts the guest's vCPU thread on that host CPU and QEMU's other threads on HOUSE (default 0,6);\n   RTPRIO=N runs the vCPU thread at SCHED_FIFO N (needs sudo);\n   QEMU_LOCK=1 locks the guest's RAM (needs a memlock limit above the guest's size).
   Script lines:  send CMD | sleep S | wait REGEX [TIMEOUT_S] | stream on|off | waitcount REGEX N [TIMEOUT_S]"""
import os, re, socket, subprocess, sys, threading, time, json
img, accel, script, out = sys.argv[1:5]
port = int(sys.argv[5]) if len(sys.argv) > 5 else 17070
sock = f"/tmp/quill-{os.getpid()}.sock"
disk = os.path.join(img, 'disk-qemu.qcow2')
mem = os.environ.get('QEMU_MEM', '256M')
cmd = ["qemu-system-x86_64", "-accel", accel, "-m", mem, "-smp", "1", "-cpu", "max", "-kernel", os.path.join(img, "ifs.bin"),
       "-drive", f"file={disk},if=ide,id=drv0", "-snapshot", "-display", "none", "-monitor", "none",
       "-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{port}-:7070", "-device", "virtio-net-pci,netdev=net0",
       "-chardev", f"socket,id=s0,path={sock},server=on,wait=off,logfile={out}.serial", "-serial", "chardev:s0"]
if os.environ.get('QEMU_LOCK'):    # lock the guest's RAM in host memory, so the host never swaps or pages it out
    cmd += ["-overcommit", "mem-lock=on"]
if os.environ.get('PIN'):          # QEMU's own threads (I/O, serial) stay on the housekeeping CPUs
    cmd = ["taskset", "-c", os.environ.get('HOUSE', '0,6')] + cmd
q = subprocess.Popen(cmd)
if os.environ.get('PIN'):          # the guest's vCPU thread gets its own host CPU, at SCHED_FIFO if RTPRIO is set
    vcpu = None
    for _ in range(100):
        for tid in os.listdir(f"/proc/{q.pid}/task"):
            try:
                if open(f"/proc/{q.pid}/task/{tid}/comm").read().startswith("CPU 0/KVM"): vcpu = tid
            except OSError: pass
        if vcpu: break
        time.sleep(0.05)
    subprocess.run(["taskset", "-cp", os.environ['PIN'], vcpu], check=True, stdout=subprocess.DEVNULL)
    if os.environ.get('RTPRIO'):
        subprocess.run(["sudo", "-n", "chrt", "-f", "-p", os.environ['RTPRIO'], vcpu], check=True)
for _ in range(300):
    if os.path.exists(sock): break
    time.sleep(0.1)
s = socket.socket(socket.AF_UNIX); s.connect(sock); s.settimeout(0.2)
buf = bytearray(); lock = threading.Lock(); t0 = time.time()
def reader():
    while True:
        try:
            d = s.recv(65536)
            if not d: break
            with lock: buf.extend(d)
        except socket.timeout: pass
        except OSError: break
threading.Thread(target=reader, daemon=True).start()
streaming = threading.Event(); stream_out = open(out + '.stream.jsonl', 'a')
def streamer():
    while True:
        streaming.wait()
        try:
            c = socket.create_connection(('127.0.0.1', port), timeout=5); f = c.makefile('r')
            for line in f:
                if not streaming.is_set(): break
                stream_out.write(json.dumps({"t": round(time.time() - t0, 3), "s": json.loads(line)}) + "\n"); stream_out.flush()
            c.close()
        except Exception: time.sleep(1)
threading.Thread(target=streamer, daemon=True).start()
def text():
    with lock: return buf.decode('utf-8', 'replace')
mark = 0
def log(*a): print(f"[{time.time()-t0:8.1f}]", *a, flush=True)
ok = True
for raw in open(script):
    line = raw.strip()
    if not line or line.startswith('#'): continue
    op, _, arg = line.partition(' ')
    if op == 'send':
        mark = len(text()); s.sendall((arg + "\r").encode()); log('send', arg)
    elif op == 'sleep': time.sleep(float(arg))
    elif op in ('wait', 'waitcount'):
        parts = arg.rsplit(' ', 2) if op == 'waitcount' else arg.rsplit(' ', 1)
        if op == 'wait':
            rx, to = (parts[0], float(parts[1])) if len(parts) == 2 and re.fullmatch(r'[0-9.]+', parts[1]) else (arg, 600)
            n = 1
        else:
            rx, n, to = parts[0], int(parts[1]), float(parts[2])
        end = time.time() + to
        while time.time() < end and len(re.findall(rx, text())) < n: time.sleep(0.2)
        got = len(re.findall(rx, text()))
        log(op, rx, 'ok' if got >= n else f'TIMEOUT ({got}/{n})')
        if got < n: ok = False; break
    elif op == 'stream': (streaming.set() if arg == 'on' else streaming.clear()); log('stream', arg)
q.kill(); log('end', 'ok' if ok else 'FAILED')
