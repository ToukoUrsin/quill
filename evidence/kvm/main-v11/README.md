# The main KVM run (v11)

`tools/kvm/run-v11.sh` on a Dell XPS 15 7590 (Intel Core i7-9750H, 6 cores, 12 threads), Linux host, QEMU with KVM, on the image built from the repo as published.

- Batch 1: A, F, G and C at once, on host CPUs 1, 2, 3 and 4.
- Batch 2: D, E, B and H at once, on host CPUs 1, 2, 3 and 4.

Each guest is QNX 8.0 with one vCPU and 256 MB of RAM, locked in host memory. Its vCPU thread is pinned to its CPU at SCHED_FIFO 20; QEMU's other threads run on that CPU's hyperthread sibling (CPU + 6). The guests run in a systemd slice that owns CPUs 1–4 and 7–10. CPU 5 and its sibling 11 stay with the live demo's guest (`tools/live/`), which kept running. For the run, every other process on the laptop (user session, system services) is held on CPUs 0 and 6. The CPU governor is set to performance and restored afterwards.

Bench H is A plus a thread at priority 58 (above the decoder, its watchdog and its supervisor) that never stops spinning, under SCHED_SPORADIC: at 58 for at most 1 ms of every 20 ms, at priority 5 otherwise (`hog r 58 0 1000 20000`).

Files: `bench-X.serial` is everything the guest's console printed (the `QUILL trial=` lines carry per-sentence steps, late steps, the slowest step and the final text; `QUILL recover` lines carry each crash or hang recovery); `bench-X.drv` is the driver's log of the bench script `tools/kvm/bench-X.txt`. The per-step streams (`bench-X.stream.jsonl`, tens of MB) feed `tools/web/make_runs.py` and are not in git.

`summary.json` is written by `tools/web/make_runs.py`; `tools/web/collect_numbers.py` reads it with the serial logs and writes `web/numbers.json`.

The image is v11: v10 plus the language model. `quillsay` (type `lm_t`, SCHED_RR 10, below everything else of ours) reads the decoder's per-letter scores from shared memory it can only read and turns them into words; it ran through every sentence of every bench. Its own numbers are in `../../lm/README.md`. As in v10, After a crash or a hang, a warm standby decoder (forked at start, memory locked, waiting at SCHED_FIFO 57 on a robust mutex the active decoder holds) is handed that mutex by the kernel (`EOWNERDEAD`) and takes over; the supervisor forks a new standby. A watchdog thread checks every millisecond that the step in progress is still moving and kills a decoder whose step has not moved in two checks (`-S 2`). The decoder's log lines go through a ring printed by a lower-priority thread.

Results: 0 late steps in A, C, D, E, F and G (155,171 steps each). H had 1 late step: the slowest took 20.95 ms against the 20 ms deadline. With the language model running, the slowest step per bench rose from 12.3–15.0 ms (v10) to 12.6–21.0 ms: most likely because the four guests share the laptop's 12 MB L3 cache and each model's 17 MB of word tables pushes the decoder's weights out of it between steps (we have not measured cache misses). F: 63 crashes, standby running a median 0.9 ms after the kill. G: 63 hangs, standby running a median 4.6 ms after the hang began. The language model, on these sentences as QNX decoded them: 3.36% of letters wrong before it, 1.00% after (A); with 12 electrodes lost and the guard on, 6.46% before, 3.53% after (D). No watchdog kill outside the injected hangs.

`../main-v10/` is the same run on v10, without the language model: 0 late steps in A, C, D, E, F, G and H. `../main-v7/` is the same run on the image before the warm standby, where the standby waited on a semaphore and the watchdog acted only after 50 ms without a step (G: 167 late steps). `../main-v6/` is the image before that, where the supervisor forked a fresh decoder after each crash. `../main-v5/` and `../main-v3/` are benches A–G on the two images before that.

`../ab/` is D and H run again after v7's main run, v6 and v7 side by side as four guests (`tools/kvm/run-ab.sh`): 0 late steps in all four.

`../standby/` is the standby smoke test (`standby-smoke.txt`): three crashes and two hangs in one sentence, with `pidin` showing the standby waiting.

`../unfenced/` is batch 1 run on v7 without the slice. The user's processes were moved off the bench CPUs when it started, but system services and processes started during the run (a browser's new tabs, for one) could still run on the bench CPUs and their siblings. A had 5 late steps there.
