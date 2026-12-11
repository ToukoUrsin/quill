# Codelab: a data-paced resource manager, fenced by a security policy (QNX 8.0)

In this tutorial you build the core of Quill on QNX 8.0. It has three parts:

1. **A periodic timer that sends a pulse** and releases one data record per tick, at exactly the pace it was recorded.
2. **A resource manager whose `read()` blocks** until the next record exists. A real-time reader is then paced by the data, the way a driver is paced by its hardware.
3. **A security policy that locks one process out of that device.** The process that talks to the network gets EPERM when it opens it, and you can watch that happen.

The code is from this repo (`qnx/cortexd.c`, `qnx/quilld.c`, `qnx/quillctl.c`, `image/`), cut down to what each step needs.

**You need:** QNX SDP 8.0 (the QNX Everywhere licence is free for non-commercial use), `qcc`, `mkqnximage` and QEMU. KVM is optional. Time: about an hour.

## 1. A timer that sends a pulse

A thread at a high FIFO priority creates a channel and a timer whose event is a pulse to that channel. With `TIMER_ABSTIME` and an interval, the ticks stay on a fixed grid and do not drift.

```c
struct sched_param sp = { .sched_priority = 60 };
pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
int chid = ChannelCreate(0), coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
struct sigevent ev; SIGEV_PULSE_INIT(&ev, coid, 60, 1, 0);      /* pulse priority = thread priority */
timer_t tm; timer_create(CLOCK_MONOTONIC, &ev, &tm);
struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
struct itimerspec it = { .it_interval = { 0, pace_us * 1000L }, .it_value = now };
it.it_value.tv_nsec += pace_us * 1000L; /* normalise tv_nsec, then: */
timer_settime(tm, TIMER_ABSTIME, &it, NULL);
for (;;) { struct _pulse pl; MsgReceivePulse(chid, &pl, sizeof pl, NULL); /* release what is due */ }
```

**Gotcha: pulses from a timer do not pile up.** Suppose the thread does not run for a while, for example because the hypervisor paused the guest. The timer then counts an overrun instead of queueing a second pulse, and you lose a tick for good. Do not release "one record per pulse". Work out from the clock how many records are due and release all of them, the way an amplifier's buffer would hand over everything it sampled. This is what `cortexd` does:

```c
uint32_t last = s0 + (uint32_t)((nowns - t0ns) / pace_ns);   /* newest record that is due by now */
if ((int32_t)(last - cur) > 50) { t0ns = nowns; s0 = cur + 1; last = s0; }  /* a long pause: restart the grid */
while ((int32_t)(last - cur) > 0) release(cur + 1);          /* each stamped with how late its tick was */
```

## 2. A resource manager whose read() blocks

Register a path with `resmgr_attach` and override `io_read`. If the reader has already consumed everything, **do not reply**. Store the `rcvid` and return `_RESMGR_NOREPLY`. The client stays blocked in `read()`, and no thread inside the resource manager is tied up waiting. The timer thread replies later with `MsgReply`.

```c
typedef struct { iofunc_ocb_t o; uint32_t next; } ocb_t;    /* per-open state: the next record this reader wants */
static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
  int st = iofunc_read_verify(ctp, msg, ocb, NULL); if (st != EOK) return st;
  ocb_t *o = (ocb_t *)ocb;
  pthread_mutex_lock(&mu);
  if (o->next <= cur && cur) reply_bin(ctp->rcvid, o);       /* data is there: MsgReply now */
  else { W[nw].rcvid = ctp->rcvid; W[nw].ocb = o; nw++; }    /* park the reader */
  pthread_mutex_unlock(&mu);
  return _RESMGR_NOREPLY;
}
/* in the timer thread, after releasing records: */
for (int i = 0; i < nw; ) if (W[i].ocb->next <= cur) { reply_bin(W[i].rcvid, W[i].ocb); W[i] = W[--nw]; } else i++;
```

There are three things to get right:

- **A custom OCB.** It holds the per-reader cursor. Provide `ocb_calloc` and `ocb_free` through an `iofunc_funcs_t`, and hang it on the attribute's `mount`. `ocb_free` must remove any parked entry for that OCB.
- **`io_unblock`.** When a parked client is signalled or times out, the kernel sends an unblock pulse. Find its `rcvid` and `MsgError(rcvid, EINTR)`, or the client hangs.
- **`devctl`** carries the control plane. In Quill it is a test bench that disconnects electrodes: `DCMD_CORTEX_CUT`, `RESTORE`, `STATS`.

## 3. A real-time reader that measures itself

The decoder runs at SCHED_FIFO 50, below the timer thread and above everything else. It locks its memory, then loops on `read()`. Each record carries the `ClockCycles()` value from its release and how late its tick was. So the reader can time every step from the tick to the result and count the steps that miss a deadline:

```c
mlockall(MCL_CURRENT | MCL_FUTURE);
uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
for (;;) {
  read(fd, &b, sizeof b);                       /* blocks until cortexd's tick releases b */
  step(&b);                                      /* the work */
  uint64_t us = (ClockCycles() - b.t_rel) * 1000000ULL / cps + b.lag_us;
  if (us > 2 * b.pace_us) late++;                /* by then the next step's input is waiting */
}
```

To see what priority buys, start a CPU spinner and a memory streamer at priority 10 (`hog c & hog m &`). Then compare `quillctl prio fifo 50` with `quillctl prio rr 10`. The `late` counter in `quillctl show` tells the story. Measure your own software this way. The QNX Everywhere licence does not allow publishing benchmarks of QNX itself.

## 4. Start each process as its own user and type with SLM

In `image/snippets/slm.custom`, each component gets a non-root user and a security type. `waitfor` holds back the next component until the path exists:

```xml
<SLM:component name="quill-cortexd">
  <SLM:command>/system/bin/cortexd</SLM:command>
  <SLM:waitfor wait="pathname">/dev/cortex</SLM:waitfor>
  <SLM:repair>restart</SLM:repair>
  SLMTYPE_P(cortex_t)SLMUSER_P(701)
</SLM:component>
```

Build with `mkqnximage --type=qemu --slm=yes ...` and check the result with `pidin -f an_`. The last column is each process's type:

```
  106509 system/bin/cortexd      cortex_t
  221198 system/bin/quillnet     net_t
```

## 5. Let QNX write the policy, then take one right away

Writing a policy by hand from nothing is slow and easy to get wrong. Let the system record it instead:

1. Build with `--secpol=open` (`SECPOL=open image/build.sh`). Boot the image and exercise everything, the way `tools/kvm/gen-policy.txt` does.
2. Read `/dev/secpolgenerate/policy`. It allows exactly what each type did. `/dev/secpolgenerate/errors` should be empty.
3. Remove the right you want to deny. Here the network process should never reach the electrodes, so `cortex_t` comes off its `channel_connect` list:

```
allow net_t self:ability {
    nonroot
    prot_exec
    map_fixed
    channel_connect:devc_con_t,io_sock_t,quill_t     # cortex_t removed
    network/jailroot
};
```

4. To show the refusal from a shell, let the console start programs as that type: add `settypeid:net_t` to `console_t`.
5. Rebuild with `--secpol=secure --policy=image/quill.policy`.

## 6. Check it

On the console:

```
# on -T net_t quillctl probe; quillctl probe
probe: open("/dev/cortex") = -1, errno 1 (Operation not permitted)
probe: open("/dev/cortex") succeeded
```

The same binary is refused as `net_t` and allowed as the console. `quillnet` itself prints `open("/dev/cortex") = -1, errno 1` at boot, because the kernel refuses the connection before any message reaches `cortexd`. The resource manager never has to check who is calling.

## Where to go next

- `qnx/quilld.c` serves its own state as a second resource manager (`/dev/quill`, JSON on `read`, controls on `devctl`). The network process reads that and nothing else.
- `tools/kvm/session.py` drives a QEMU guest over its serial console from a script (`send`, `wait REGEX`, `stream on`), which makes runs like these repeatable.
