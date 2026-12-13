# The main KVM run (v13)

`tools/kvm/run-v13.sh` on a Dell XPS 15 7590 (Intel Core i7-9750H, 6 cores, 12 threads), Linux host, QEMU with KVM, on the image built from the repo as published.

- Batch 1: A, F, G and C at once, on host CPUs 1, 2, 3 and 4.
- Batch 2: D, E, B and H at once, on host CPUs 1, 2, 3 and 4.
- Batch 3 (`tools/kvm/run-v13c.sh`): C and H again, on their own, on host CPUs 1 and 2, with the same fence. It waits until the laptop is quiet (load and free memory) before it starts. The C and H files here are from this batch; the ones from batch 1 are in `../main-v13-pass1/`.

Each guest is QNX 8.0 with one vCPU and 256 MB of RAM, locked in host memory. Its vCPU thread is pinned to its CPU at SCHED_FIFO 20; QEMU's other threads run on that CPU's hyperthread sibling (CPU + 6). The guests run in a systemd slice that owns CPUs 1–4 and 7–10. CPU 5 and its sibling 11 stay with the live demo's guest (`tools/live/`), which kept running. For the run, every other process on the laptop (user session, system services) is held on CPUs 0 and 6. The CPU governor is set to performance and restored afterwards.

Bench H is A plus a thread at priority 58 (above the decoder, its watchdog and its supervisor) that never stops spinning, under SCHED_SPORADIC: at 58 for at most 1 ms of every 20 ms, at priority 5 otherwise (`hog r 58 0 1000 20000`).

Files: `bench-X.serial` is everything the guest's console printed (the `QUILL trial=` lines carry per-sentence steps, late steps, the slowest step, the guard's dead events and rebuilds, and the final text; `QUILL recover` lines carry each crash or hang recovery; `quilld: rebuild:` lines carry the rebuild thread's solve times, at most one every 2 s); `bench-X.drv` is the driver's log of the bench script `tools/kvm/bench-X.txt`. The per-step streams (`bench-X.stream.jsonl`, tens of MB) feed `tools/web/make_runs.py` and are not in git.

`summary.json` is written by `tools/web/make_runs.py`; `tools/web/collect_numbers.py` reads it with the serial logs and writes `web/numbers.json`.

The image is v13: v12 plus the rebuild of dead electrodes (guard 2, on by default). When the guard finds an electrode dead, the decoder hands the running sums of how the 192 inputs moved together earlier in the sentence to a thread below it (SCHED_FIFO 30). That thread solves a ridge regression of each dead electrode on the live ones, and the decoder uses the weights 100 ms after the failure (`qnx/quilld.c`, `src/quill_core.c`). If the weights were late, the decoder would solve them itself (`fix_inline` in the logs); it never had to in any bench. The older mode, which feeds a dead electrode its calibration mean, is still there as `quillctl guard mean`. `quillsay` (type `lm_t`, SCHED_RR 10, below everything else of ours) reads the decoder's per-letter scores from shared memory it can only read and turns them into words, with v12's 721,705 word pairs (`../../lm/README.md`); it ran through every sentence of every bench. After a crash or a hang, a warm standby decoder (forked at start, memory locked, waiting at SCHED_FIFO 57 on a robust mutex the active decoder holds) is handed that mutex by the kernel (`EOWNERDEAD`) and takes over; the supervisor forks a new standby. A watchdog thread checks every millisecond that the step in progress is still moving and kills a decoder whose step has not moved in two checks (`-S 2`). The decoder's log lines go through a ring printed by a lower-priority thread.

Results: 0 late steps in A, D, E, F and G (155,171 steps each); the slowest step 12.1–15.9 ms (A 14.1 ms, D 12.7 ms, E 12.1 ms). F: 63 crashes, standby running a median 1.22 ms after the kill (0.55–2.84 ms), back on time after a median 10.8 ms, no late step in any recovery. G: 63 hangs, all caught by the watchdog, standby running a median 4.61 ms after the hang began (3.63–6.51 ms), no late step. In batch 3, C had 1 late step (21.5 ms) and H 3 (the slowest 24.3 ms). C's late step and H's slowest fell in the same sentence (sentence 9) at the same time, in two separate guests, which points at the host; H's other 2 were in sentence 10. B, demoted to the load's priority, fell seconds behind: 104,638 of 104,900 steps late in the 42 sentences with a result line, the slowest 5.1 s; steps that late also lose bins, so its text differs from the offline decoder. No watchdog kill outside the injected hangs. The final texts of A, C, D, E, F, G and H, 441 sentences, are identical to the same C decoder run offline.

Dead electrodes: with the 12 busiest lost halfway through every sentence, 4.76% of letters were wrong with the rebuild (D) and 8.44% with the guard off (E), as offline (`../../offline/`, where the calibration mean gives 6.46%). In intact sentences the guard flags electrodes that are just quiet for a while, 4,143 times over the 63 sentences in A, about 66 a sentence; offline that costs 3.24% → 3.36%. The rebuild thread's logged solves took a median 0.9–1.3 ms per bench (1.3 ms in D), the slowest 4.0 ms; `web/numbers.json` lists them per bench under `runs.X.rebuild`.

The language model, on these sentences as QNX decoded them: 3.36% of letters wrong before it, 0.98% after, and 44 of 63 sentences exactly right, up from 15 (A). With 12 electrodes lost and rebuilt (D): 4.76% to 2.12%, 34 exactly right. With the guard off (E): 8.44% to 5.31%. It used a mean 10.1 ms per letter in A, the slowest 216 ms.

`../main-v13-pass1/` is C and H from batch 1, on host CPU 4 beside the other guests, while the laptop was short of memory (about 7 GB of swap used) and other jobs ran on the held cores. C had 9 late steps in one sentence (the slowest 158 ms) and H 75 in 23 sentences (the slowest 493 ms). The text was the same.

`../main-v12/` is the previous main run, on v12, where the guard fed dead electrodes their calibration mean: 0 late steps in A, C, D, E and H, the slowest 10.7–15.2 ms; F 2 late steps and G 3. `../main-v12-pass2/` is A, F, G and C run again on v12 while the laptop was short of memory: A 2 late steps, C 0, F 34, G 84.

`../main-v11/` and `../main-v10/` are the same run on v11 (a language model with 2.28 million word pairs) and v10 (no language model). `../main-v7/` is the image before the warm standby, where the standby waited on a semaphore and the watchdog acted only after 50 ms without a step (G: 167 late steps). `../main-v6/` is the image before that, where the supervisor forked a fresh decoder after each crash. `../main-v5/` and `../main-v3/` are benches A–G on the two images before that.

`../ab/` is D and H run again after v7's main run, v6 and v7 side by side as four guests (`tools/kvm/run-ab.sh`): 0 late steps in all four.

`../standby/` is the standby smoke test (`standby-smoke.txt`): three crashes and two hangs in one sentence, with `pidin` showing the standby waiting.

`../unfenced/` is batch 1 run on v7 without the slice. A had 5 late steps there.
