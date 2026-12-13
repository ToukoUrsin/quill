# The v12 KVM run, kept for comparison

This is the main run on image v12, before the rebuild of dead electrodes, kept for comparison. The current main run, on v13, is in `../main/`.

`tools/kvm/run-v12.sh` on a Dell XPS 15 7590 (Intel Core i7-9750H, 6 cores, 12 threads), Linux host, QEMU with KVM, on the v12 image.

- Batch 1: A, F, G and C at once, on host CPUs 1, 2, 3 and 4.
- Batch 2: D, E, B and H at once, on host CPUs 1, 2, 3 and 4.

Each guest is QNX 8.0 with one vCPU and 256 MB of RAM, locked in host memory. Its vCPU thread is pinned to its CPU at SCHED_FIFO 20; QEMU's other threads run on that CPU's hyperthread sibling (CPU + 6). The guests run in a systemd slice that owns CPUs 1–4 and 7–10. CPU 5 and its sibling 11 stay with the live demo's guest (`tools/live/`), which kept running. For the run, every other process on the laptop (user session, system services) is held on CPUs 0 and 6. The CPU governor is set to performance and restored afterwards.

Bench H is A plus a thread at priority 58 (above the decoder, its watchdog and its supervisor) that never stops spinning, under SCHED_SPORADIC: at 58 for at most 1 ms of every 20 ms, at priority 5 otherwise (`hog r 58 0 1000 20000`).

Files: `bench-X.serial` is everything the guest's console printed (the `QUILL trial=` lines carry per-sentence steps, late steps, the slowest step and the final text; `QUILL recover` lines carry each crash or hang recovery); `bench-X.drv` is the driver's log of the bench script `tools/kvm/bench-X.txt`. The per-step streams (`bench-X.stream.jsonl`, tens of MB) feed `tools/web/make_runs.py` and are not in git.

`summary.json` was written by `tools/web/make_runs.py` when this was the main run; `web/numbers.json` now lists this run under `other_runs.main-v12`.

The image is v12: v11 with a smaller language model. `quillsay` (type `lm_t`, SCHED_RR 10, below everything else of ours) reads the decoder's per-letter scores from shared memory it can only read and turns them into words; it ran through every sentence of every bench. v12's model keeps the 721,705 word pairs seen at least 10 times instead of v11's 2.28 million (its tables in memory: about 4 MB of pairs instead of 14 MB); it scores the same (`../../lm/README.md`). After a crash or a hang, a warm standby decoder (forked at start, memory locked, waiting at SCHED_FIFO 57 on a robust mutex the active decoder holds) is handed that mutex by the kernel (`EOWNERDEAD`) and takes over; the supervisor forks a new standby. A watchdog thread checks every millisecond that the step in progress is still moving and kills a decoder whose step has not moved in two checks (`-S 2`). The decoder's log lines go through a ring printed by a lower-priority thread.

Results: 0 late steps in A, C, D, E and H (155,171 steps each); the slowest step 10.7–15.2 ms. H, with the runaway above the decoder, had none late, the slowest 11.8 ms. F had 2 late steps, both in one sentence about 6 s before that sentence's crash, the slowest 40.6 ms. G had 3: 2 in one sentence at the moment of its hang (the slowest 47.1 ms) and 1 while the standby took over from another hang. F: 63 crashes, standby running a median 0.8 ms after the kill, no late step during any recovery. G: 63 hangs, standby running a median 4.5 ms after the hang began. The language model, on these sentences as QNX decoded them: 3.36% of letters wrong before it, 0.98% after, and 44 of 63 sentences exactly right, up from 15 (A); on the 31 even-numbered sentences, which were never used to tune it, 3.33% to 1.02%. With 12 electrodes lost and the guard on (D): 6.46% to 3.53%, 9 to 31 exactly right. It used a mean 7.9 ms per letter in A, the slowest 163 ms. No watchdog kill outside the injected hangs.

On v11, whose model had 2.28 million pairs, the slowest step per bench was 12.6–21.0 ms and H had 1 late step (`../main-v11/`); on v10, without a model, 12.3–15.0 ms. With v12's smaller tables it is 10.7–15.2 ms outside F and G. That fits the reading that the model's tables pushed the decoder's weights out of the 12 MB L3 cache the four guests share; we have not measured cache misses.

`../main-v12-pass2/` is A, F, G and C run again on the same v12 image straight after, while the laptop was short of memory (swap nearly full, load average about 40, another job encoding video on the cores held for the rest of the laptop). All four guests had late steps in the same sentences: A 2 (slowest 20.2 ms), C 0 (20.0 ms), F 34 (228 ms), G 84 (249 ms). Pinning the guests does not shield them from a host that stalls; the main run's numbers hold for a quiet host.

`../main-v10/` is the same run on v10, without the language model: 0 late steps in A, C, D, E, F, G and H. `../main-v7/` is the same run on the image before the warm standby, where the standby waited on a semaphore and the watchdog acted only after 50 ms without a step (G: 167 late steps). `../main-v6/` is the image before that, where the supervisor forked a fresh decoder after each crash. `../main-v5/` and `../main-v3/` are benches A–G on the two images before that.

`../ab/` is D and H run again after v7's main run, v6 and v7 side by side as four guests (`tools/kvm/run-ab.sh`): 0 late steps in all four.

`../standby/` is the standby smoke test (`standby-smoke.txt`): three crashes and two hangs in one sentence, with `pidin` showing the standby waiting.

`../unfenced/` is batch 1 run on v7 without the slice. The user's processes were moved off the bench CPUs when it started, but system services and processes started during the run (a browser's new tabs, for one) could still run on the bench CPUs and their siblings. A had 5 late steps there.
