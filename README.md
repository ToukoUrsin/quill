# Quill

**Brain-to-text decoding on QNX 8.0.** Quill turns the recorded brain signals of a paralysed man into text, one decoding step every 20 ms, on QNX 8.0. On a fenced core it made all 155,171 of its 20 ms deadlines with the CPU flooded, again when we killed it halfway through every sentence, and again when we made it hang: a watchdog sees the step stop moving, and a warm standby decoder takes over from the last checkpoint in milliseconds. A runaway thread above it can't starve it. If electrodes fail in the middle of a sentence, it keeps writing. A language model, a separate process below it, turns its letters into words and cuts letters wrong from 3.4% to 1.0%. The network side of the system has no right to touch the raw neural data, and the kernel enforces that.

- Live: **https://hk-quill.fly.dev** (QNX 8.0 running under KVM on a core of its own on the bench laptop, relayed by the web server, with recorded real-time runs next to it)
- Video: {{VIDEO}}
- Tutorial: [docs/CODELAB.md](docs/CODELAB.md), a blocking resource manager fed by a timer pulse, plus a security policy that locks one process out of it

## T5

T5 is a man with a high-level spinal cord injury. He is "paralyzed from the neck down; his hand movements were entirely non-functional and limited to twitching and micromotion". He is a participant in the BrainGate clinical trial. Two arrays of 96 electrodes each (192 in all) sit in the "hand 'knob' area of precentral gyrus", the part of the motor cortex that moves the hand. In sessions in 2019 and 2020 he looked at sentences on a screen and copied them by hand, "imagining that he was holding a pen on a piece of ruled paper". A recurrent neural network read his neurons and wrote the letters as he went, at up to 90 characters per minute (Willett et al., *High-performance brain-to-text communication via handwriting*, Nature 593:249–254, 2021, doi:10.1038/s41586-021-03506-2).

The team published the recordings and the trained network under CC0 (Dryad, doi:10.5061/dryad.wh70rxwmv). Quill takes those real recordings and that network and builds what a device needs around them: the computer that runs the decoder.

## The problem

In every one of these systems, decoding happens on a computer outside the skull. Neuralink's implant sends its signals to "the Neuralink Application, which decodes the data stream into actions and intents" ([neuralink.com/technology](https://neuralink.com/technology)). Paradromics decodes on "a compact external computing system" ([paradromics.com/connexus](https://paradromics.com/connexus)). Blackrock sells "a neural signal processor" ([blackrockneurotech.com/our-tech](https://blackrockneurotech.com/our-tech)). That computer has two jobs that pull against each other:

1. **A deadline.** T5's network takes one step every 20 ms. A step that runs late delays every letter after it. Meanwhile the same computer runs a radio, a display and software updates.
2. **A wall.** Raw neural data is about as private as data gets. In the US, a BCI with a network connection is a "cyber device" under section 524B of the FD&C Act, and FDA's cybersecurity guidance of 3 February 2026 asks for a security architecture ([fda.gov/media/119933/download](https://www.fda.gov/media/119933/download)). The part of the system that talks to the network should not be able to read the electrodes.

QNX was built for exactly this pair: a priority scheduler that is predictable, and a microkernel in which every service is a separate process whose rights the kernel checks.

## What runs on QNX

Four processes, started by SLM in order. Each runs under its own security policy type.

| Process | Type | What it does |
|---|---|---|
| `cortexd` | `cortex_t` | A **resource manager** at `/dev/cortex`. It plays the electrode front end. A 10 ms CLOCK_MONOTONIC timer sends a **pulse**, and each pulse releases one 10 ms bin of T5's recorded spike counts (192 channels) into a 512-bin ring. `read()` blocks (`_RESMGR_NOREPLY`, answered by `MsgReply` from the tick). Each bin carries its release time and how late its tick was. If ticks are missed, it releases every overdue bin, the way an amplifier's buffer would. A test bench uses `devctl` to disconnect electrodes. |
| `quilld` | `quill_t` | The decoder. It runs at **SCHED_FIFO 50** with its memory locked (`mlockall`) and blocks on `/dev/cortex`. Every second bin it runs one 20 ms step of the published network, ported to C: z-scoring, Gaussian smoothing, a per-day input layer, two GRU-512 layers and a character readout. As in the paper, the second layer and the readout run on every fifth step (every 100 ms). It times each step against the bin's tick (`ClockCycles`) and counts every step that ends more than 20 ms after its tick. It serves text and counters as JSON at `/dev/quill`. |
| `quillsay` | `lm_t` | The **language model**, at **SCHED_RR 10**, below every other process of ours. quilld writes each letter's 31 log-probabilities into shared memory (`/quill-lp`), which quillsay maps read-only. For each letter it extends a word lattice: a 65,000-word vocabulary and 2.28 million word pairs counted in WikiText-103, edit costs from the decoder's own scores, a beam of 12. It serves the words so far at `/dev/quill-say`. It is loaded before the decoder starts, and it has no right to `/dev/cortex`. |
| `quillnet` | `net_t` | The only process with a socket (TCP 7070). It reads `/dev/quill` and `/dev/quill-say` and nothing else. Under `image/quill.policy` it has no `channel_connect` right to `cortex_t`, so `open("/dev/cortex")` returns **EPERM**. It tries anyway every 5 s and reports the errno, and the live page shows it. |

**Crash and hang recovery.** A process can die: a bug, a bad pointer, a stuck loop. On QNX that kills one process, not the system, so Quill makes the decoder a process that can be replaced:

- quilld's first process is a **supervisor** at SCHED_FIFO 56. It loads the network once into shared memory (`/quill-net`), then `fork()`s two decoders: the active one and a **warm standby**. The standby maps the network, locks its memory and waits at SCHED_FIFO 57 on a **robust, process-shared mutex** in the checkpoint that the active decoder holds for as long as it lives. When the active decoder dies, the kernel itself hands the mutex to the standby (`EOWNERDEAD`), so the takeover does not wait for the supervisor to notice the death. The supervisor then forks a new standby, at SCHED_RR 20 so the fork never competes with the decoder. The policy grants `quill_t` the `fork` right for exactly this.
- After every step the decoder copies its whole state (both GRU layers, the smoothing filters, the guard's counters, the text so far) into one of two slots of a **checkpoint** in shared memory (`/quill-ckpt`) and publishes it with a generation counter, so a crash mid-write never leaves a torn copy.
- The standby that takes over restores the newest checkpoint and asks cortexd, with `devctl(DCMD_CORTEX_SEEK)`, to replay every bin after it from its 512-bin ring. It decodes them back to back until it is on time again.
- A **watchdog thread** at SCHED_FIFO 55 inside each decoder process wakes every millisecond. A step that is computing advances a counter in every row of every matrix product, thousands of times a millisecond. If the watchdog finds the same step and the same count at two checks in a row (`-S 2`), the step is stuck: it kills the process, and the standby redoes that step from the checkpoint, inside the same 20 ms deadline. A pause of the whole CPU (the host taking the vCPU away) stops the watchdog too; a check it wakes late for starts the count again, so a pause is not mistaken for a stuck step. A second rule kills a decoder that has made no step for 50 ms of the watchdog's own waking time (`-W`), so a thread above both of them that runs for a second delays the decoder but does not get it killed.
- The decoder never writes to the console itself: its log lines go through a ring that a thread at priority 11, just above the load, prints. A slow console delays the log, not a step.

**A runaway above the decoder.** On a device some threads must sit above the decoder, a radio driver for one. If such a thread runs away under SCHED_FIFO, nothing below it runs again. QNX's SCHED_SPORADIC gives it a budget instead: at its high priority for at most a set time per period, then at a low one until the budget refills. `hog r PRIO MS [BUDGET PERIOD]` starts such a thread for tests, under FIFO or under SCHED_SPORADIC (priority 5 when the budget is spent).

**The dead-electrode guard** is the part of the model that is our own. Over years, implanted electrodes get lost. When a connector fails, the channel suddenly reads zero spikes. The network has never seen that, and it reads a run of zeros as a strong negative signal, not as missing data. The guard learns each channel's firing rate from calibration. When a channel stays silent for longer than its own rate makes plausible (a run with P < 10⁻⁴, at least 500 ms), the guard feeds it its calibration mean (z = 0) until the channel fires again. It is causal, needs no retraining, and costs one counter per channel.

## Results

All numbers measure our own software. They are in [web/numbers.json](web/numbers.json), with the raw logs in [evidence/](evidence/).

The main run: QNX 8.0 guests under KVM on a Dell XPS 15 7590 laptop (Intel Core i7-9750H, 6 cores), one vCPU each. Each guest's vCPU thread is pinned to its own core at SCHED_FIFO 20 on the host, and the guests run in a systemd slice that owns cores 1–4 and their hyperthread siblings; every other process on the laptop is held on the remaining two cores for the run (`tools/kvm/run-v11.sh`; core 5 and its sibling stay with the live demo, the rest of the laptop runs on cores 0 and 6). A, F, G and C ran at once, then D, E, B and H. Each replays all 63 held-out test sentences, 155,171 decoding steps. A step is late when it ends more than 20 ms after the tick of its bin. The image is v11: the language model runs through every bench. Character errors are the decoder's own letters, before the language model.

| Run | Setup | Late steps | Slowest step | Character errors |
|---|---|---|---|---|
| A | quilld at SCHED_FIFO 50; spin loop + 32 MB memcpy streamer at priority 10 on the same core | **0 of 155,171** | 19.3 ms | 3.4% |
| F | as A, and halfway through every sentence the decoder process is killed (SIGKILL) | **0 of 155,171** | 12.6 ms | 3.4% |
| G | as A, and halfway through every sentence the decoder hangs (spins forever inside a step) | **0 of 155,171** | 13.7 ms | 3.4% |
| H | as A, plus a runaway thread at priority 58 (above the decoder, its watchdog and its supervisor) under SCHED_SPORADIC, 1 ms of every 20 ms | **1 of 155,171** | 21.0 ms | 3.4% |
| C | no load | 0 | 17.7 ms | 3.4% |
| D | load as A; the 12 busiest electrodes go silent halfway through each sentence; guard on | 0 | 16.3 ms | 6.5% |
| E | as D, guard off | 0 | 16.6 ms | 8.4% |
| B | quilld demoted to SCHED_RR 10, the load's own priority (and the language model's) | 123,298 of 123,545 (48 sentences before the window closed) | 5.1 s | 54.0% (48 sentences) |

- **The language model costs the decoder time.** On v10, the same benches without it (`evidence/kvm/main-v10`), every bench had 0 late steps and the slowest step per bench was 12.3–15.0 ms; on v11 it is 12.6–21.0 ms, and H had one late step, 0.95 ms over. quillsay runs only when the decoder is idle, so the cost is most likely the cache: four guests share the laptop's 12 MB L3, and each model's 17 MB of word tables pushes the decoder's weights out of it between steps. We have not measured cache misses.
- **Crashes (F).** 63 kills, 63 recoveries, not one late step. The warm standby was running a median 0.9 ms after the kill (0.4–2.6 ms) and back on time after a median 10.9 ms (1.1–16.4 ms). A step ends a mean 2.5 ms after its tick, so the replayed steps fit inside their own deadlines. Earlier images took longer: a median 7.9 ms when the supervisor forked a fresh decoder after each crash (v6, 2 late steps, `evidence/kvm/main-v6`), 6.1 ms when the standby waited on a semaphore (v7, `main-v7`).
- **Hangs (G).** The watchdog caught all 63 hangs. The standby was running a median 4.6 ms after the hang began (3.4–6.2 ms) and back on time after a median 10.7 ms (4.1–18.4 ms): not one late step. On v7, whose watchdog waited for 50 ms without a step, the same bench had 167 late steps, up to 3 per hang (`main-v7`). In all eight runs the watchdog killed no healthy decoder.
- **A runaway above the decoder (H, `evidence/kvm/runaway`).** With the runaway under SCHED_SPORADIC (1 ms of every 20 ms at priority 58), one step of the v11 main run was late, by 0.95 ms; none on v10, in the rerun below or on v6; v7's main run had 5, the slowest by 1.2 ms. The same thread under plain SCHED_FIFO 58 for one second made 51 steps of one sentence late, the slowest by 1.0 s, and the decoder caught up after it; the watchdog, stopped for that second too, did not kill it. With budgets of 0.5 ms per 10 ms, 1 ms and 2 ms per 20 ms, no step was late (on v7, 2 ms per 20 ms left 5 late: the budget has to leave room for the decoder's own step).
- **Run to run (`evidence/kvm/ab`).** v7's main run had a slower second batch (D 2 late steps, H 5, E's slowest step 17.7 ms). To see whether the warm standby costs time, D and H ran again afterwards with v6 and v7 side by side: no late step in any of the four, slowest 13.8 and 15.4 ms on v6, 14.1 and 14.7 ms on v7.
- **Same text.** In every run except B, the final text on QNX equals the same C decoder run offline on Linux, letter for letter, for all 441 sentences. A crash, a hang or a runaway changes no letter.
- **The language model** (`evidence/lm`): on the 63 sentences as QNX decoded them in A, letters wrong fell from 3.36% to 1.00% (117 to 35) and exactly right sentences rose from 15 to 43; in D, with 12 electrodes lost and the guard on, 6.46% to 3.53% (9 to 30 exact). It was tuned on the odd-numbered sentences of an offline run; on the 31 even-numbered ones alone, 3.3% to 1.1%. It takes a mean 8.9 ms of idle time per letter with the CPU flooded, the slowest 186 ms; a letter takes several steps to write.
- **Earlier builds** (`evidence/kvm/main-v10`, `main-v7`, `main-v6`, `main-v5`, `main-v3`): the benches on the five previous images. 0 late steps in A, C and E on all four, and in D on all but v7 (2).
- **Without the fence** (`evidence/kvm/unfenced`): an earlier image (v7) in the same layout, before the laptop's desktop and browser were held off the bench cores. Their processes ran beside the guests, and A had 5 late steps (slowest 21.1 ms) and F 1. The fence is part of the setup, as it would be on a device.
- **Earlier binaries**, before the checkpoint and the supervisor, are in `evidence/kvm/pinned`, `pair`, `solo` and `shared`.
- **The guard, offline, all 63 sentences** (`evidence/offline`): intact 3.2% → 3.4% with the guard on; 12 electrodes lost 8.4% → 6.5%; 24 lost 36.8% → 24.9%.

## Try it

Open https://hk-quill.fly.dev:

- **The paper** at the top replays a run recorded on QNX 8.0: letters appear at T5's own pace, and wrong letters get a red mark. The electrode map and the deadline strip move with it. The tabs switch between runs: decoder first with the CPU flooded, 12 electrodes failing mid-sentence (guard on, then off), the decoder demoted to the load's priority, and the decoder killed or hung halfway through every sentence, and a runaway thread above it held to its SCHED_SPORADIC budget.
- **QNX, running right now** is the same image under KVM on the laptop the benches ran on, with a core of its own: the vCPU at SCHED_FIFO 20 on CPU 5, QEMU's other threads on its sibling, every other process on the laptop held off that core, device interrupts moved off it and its deep sleep states switched off (`tools/live/`). The bench cores are fenced more tightly (no live web relay, no other guest's console traffic on the host), so the page counts every late step it sees. It runs at T5's real pace: a step every 20 ms, a 20 ms deadline, the same watchdog as the benches. The web server relays its console and decoder to every visitor, and all visitors share one run. If the laptop is offline, the web server boots the image itself on an emulated CPU (QEMU without KVM, 0.4× speed, 50 ms deadline, a watchdog that waits 400 ms without a step) and says so. Press *Decode a sentence live*, then *Crash quilld* or *Hang quilld* while it writes: the console shows the kill, the new decoder and how long it took, and the sentence goes on. *Sentence 8, cut 12, guard off* and *guard on* replay sentence 8 and disconnect 12 electrodes halfway through it, as benches D and E do in every sentence: with the guard off the text stops at "what rent do you pay" (bench E), with it on QNX writes on to "fo yr hhusing" (bench D). Most sentences change less than that; over all 63 the guard's gain is 8.4% → 6.5% of letters wrong. *Runaway, SCHED_FIFO, 1 s* starts a thread at priority 58 that spins for a second while the sentence runs: the text stops for that second and the page counts the late steps. *Runaway, SCHED_SPORADIC, 5 s* starts the same thread with a 1 ms budget per 20 ms for five seconds: the sentence goes on. Press *Try it: open /dev/cortex as net_t* to have `quillctl` start as `net_t` (`on -T net_t`) and be refused by the policy. The process table is `pidin` output from the running guest, run again every 20 s and after each recovery, with each process's security type.

## Build and run

You need QNX SDP 8.0 (QNX Everywhere, non-commercial licence). The target is x86_64 under QEMU, with an image built by `mkqnximage --type=qemu --slm=yes --secpol=secure`. The toolchain is `qcc -Vgcc_ntox86_64` (GCC 12 from SDP 8.0). The host is Ubuntu 24.04.

1. **Data.** Download the dataset archive from the Dryad release (doi:10.5061/dryad.wh70rxwmv) and run `cd tools/export && ./run.sh path/to/archive.tar.gz`. It unpacks the parts it needs and runs `export_all.py` (with uv and tensorflow-cpu) into `tools/export/out`: the 63 held-out sentences (192 × 10 ms spike-count bins, `.u8`), each day's input layer and the network weights (`base.f32`).
2. **Image.** `source ~/qnx800/qnxsdp-env.sh; QNX_SDP=~/qnx800 QUILL_DATA=tools/export/out image/build.sh`. This builds the six QNX programs with `make qnx`, stages the data and runs `mkqnximage` with `image/quill.policy`.
3. **Boot.** `image/run-qemu.sh` uses KVM when it is available. `quillctl show` prints the decoder's state, and `quillctl cut 12 top`, `restore`, `guard on|off` and `prio fifo|rr N` drive it.
4. **Web.** `node server/server.js`, then open http://localhost:8080. The server starts QEMU itself.
5. **Benches.** `tools/kvm/run-v11.sh` runs the eight benches in two batches (KVM, one vCPU each, pinned, inside the fenced slice; the scripts are `tools/kvm/bench-*.txt`); `tools/kvm/run-set.sh` runs any set side by side. Then `tools/web/make_runs.py` turns the logs into the page's replay data and `evidence/kvm/main/summary.json`, and `tools/web/collect_numbers.py` writes `web/numbers.json`.
6. **Offline accuracy.** `eval/run_eval.sh tools/export/out evidence/offline/results.tsv`, then `python3 eval/score.py tools/export/out/manifest.json evidence/offline/results.tsv`.

The policy was generated, not written by hand: an `--secpol=open` image ran every component and `secpolgenerate` recorded what each process did (`tools/kvm/gen-policy.txt`, `evidence/kvm/gen.serial`). Then three edits were made by hand, each marked in `image/quill.policy`: `net_t` lost `channel_connect` to `cortex_t`; the console gained `settypeid:net_t` so the denial can be shown; and `quill_t` gained `fork` for the supervisor.

## Limits

- Quill is not a medical device and there is no implant. `cortexd` replays recordings at their real pace. The network is the one Willett et al. trained. We ported its inference to C and added the guard; we did not retrain it.
- The real-time runs used KVM guests on an Intel i7 laptop, not certified hardware. The live page runs on that laptop under KVM; when it is offline, the fallback on the web server is emulated and runs at 0.4× speed.
- The faults are injected by a test bench (`quillctl crash`, `quillctl hang`, and the benches' `autofault`), always halfway through a sentence. A crash during the checkpoint write itself is covered by the two slots, but no run aimed at that moment.
- Error rates are per character. The table's are the decoder's letters before our language model; the paper reports 0.89% with its own language model and 5.4–5.9% online without one. Our language model is a word-pair model, far smaller than the paper's.

## Licence and credits

Code: MIT ([LICENSE](LICENSE)). Data and network weights: Willett, Avansino, Hochberg, Henderson and Shenoy, CC0, Dryad doi:10.5061/dryad.wh70rxwmv. QNX SDP 8.0 under the QNX Everywhere non-commercial licence.

Built by AI agents (Claude) run by Touko Ursin.
