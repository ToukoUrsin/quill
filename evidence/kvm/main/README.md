# The main KVM run (v10)

`tools/kvm/run-v10.sh` on a Dell XPS 15 7590 (Intel Core i7-9750H, 6 cores, 12 threads), Linux host, QEMU with KVM, on the image built from the repo as published.

- Batch 1: A, F, G and C at once, on host CPUs 1, 2, 3 and 4.
- Batch 2: D, E, B and H at once, on host CPUs 1, 2, 3 and 4.

Each guest is QNX 8.0 with one vCPU and 256 MB of RAM, locked in host memory. Its vCPU thread is pinned to its CPU at SCHED_FIFO 20; QEMU's other threads run on that CPU's hyperthread sibling (CPU + 6). The guests run in a systemd slice that owns CPUs 1–4 and 7–10. CPU 5 and its sibling 11 stay with the live demo's guest (`tools/live/`), which kept running. For the run, every other process on the laptop (user session, system services) is held on CPUs 0 and 6. The CPU governor is set to performance and restored afterwards.

Bench H is A plus a thread at priority 58 (above the decoder, its watchdog and its supervisor) that never stops spinning, under SCHED_SPORADIC: at 58 for at most 1 ms of every 20 ms, at priority 5 otherwise (`hog r 58 0 1000 20000`).

Files: `bench-X.serial` is everything the guest's console printed (the `QUILL trial=` lines carry per-sentence steps, late steps, the slowest step and the final text; `QUILL recover` lines carry each crash or hang recovery); `bench-X.drv` is the driver's log of the bench script `tools/kvm/bench-X.txt`. The per-step streams (`bench-X.stream.jsonl`, tens of MB) feed `tools/web/make_runs.py` and are not in git.

`summary.json` is written by `tools/web/make_runs.py`; `tools/web/collect_numbers.py` reads it with the serial logs and writes `web/numbers.json`.

The image is v10. After a crash or a hang, a warm standby decoder (forked at start, memory locked, waiting at SCHED_FIFO 57 on a robust mutex the active decoder holds) is handed that mutex by the kernel (`EOWNERDEAD`) and takes over; the supervisor forks a new standby. A watchdog thread checks every millisecond that the step in progress is still moving and kills a decoder whose step has not moved in two checks (`-S 2`). The decoder's log lines go through a ring printed by a lower-priority thread.

Results: 0 late steps in A, C, D, E, F, G and H. F: 63 crashes, standby running a median 0.8 ms after the kill. G: 63 hangs, standby running a median 4.4 ms after the hang began. No watchdog kill outside the injected hangs.

`../main-v7/` is the same run on the previous image, where the standby waited on a semaphore and the watchdog acted only after 50 ms without a step (G: 167 late steps). `../main-v6/` is the image before that, where the supervisor forked a fresh decoder after each crash. `../main-v5/` and `../main-v3/` are benches A–G on the two images before that.

`../ab/` is D and H run again after v7's main run, v6 and v7 side by side as four guests (`tools/kvm/run-ab.sh`): 0 late steps in all four.

`../standby/` is the standby smoke test (`standby-smoke.txt`): three crashes and two hangs in one sentence, with `pidin` showing the standby waiting.

`../unfenced/` is batch 1 run on v7 without the slice. The user's processes were moved off the bench CPUs when it started, but system services and processes started during the run (a browser's new tabs, for one) could still run on the bench CPUs and their siblings. A had 5 late steps there.
