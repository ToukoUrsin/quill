# Quill

**Brain-to-text decoding on QNX 8.0.** Quill turns the recorded brain signals of a paralysed man into text, one decoding step every 20 ms, on QNX 8.0. The decoder never misses its deadline, even when the CPU is flooded. If electrodes fail in the middle of a sentence, it keeps writing. The network side of the system has no right to touch the raw neural data, and the kernel enforces that.

- Live: **https://hk-quill.fly.dev** (QNX 8.0 boots in an emulated CPU on the web server, with recorded real-time runs next to it)
- Video: {{VIDEO}}
- Tutorial: [docs/CODELAB.md](docs/CODELAB.md), a blocking resource manager fed by a timer pulse, plus a security policy that locks one process out of it

## T5

T5 is a man with a high-level spinal cord injury. He is "paralyzed from the neck down; his hand movements were entirely non-functional and limited to twitching and micromotion". He is a participant in the BrainGate clinical trial. Two arrays of 96 electrodes each (192 in all) sit in the "hand 'knob' area of precentral gyrus", the part of the motor cortex that moves the hand. In sessions in 2019 and 2020 he looked at sentences on a screen and copied them by hand, "imagining that he was holding a pen on a piece of ruled paper". A recurrent neural network read his neurons and wrote the letters as he went, at up to 90 characters per minute (Willett et al., *High-performance brain-to-text communication via handwriting*, Nature 593:249–254, 2021, doi:10.1038/s41586-021-03506-2).

The team published the recordings and the trained network under CC0 (Dryad, doi:10.5061/dryad.wh70rxwmv). Quill takes those real recordings and that network and builds what a device needs around them: the computer that runs the decoder.

## The problem

In every one of these systems, decoding happens on a computer outside the skull. Neuralink's implant sends its signals to "the Neuralink Application, which decodes the data stream into actions and intents". Paradromics decodes on "a compact external computing system". Blackrock sells "a neural signal processor". That computer has two jobs that pull against each other:

1. **A deadline.** T5's network takes one step every 20 ms. A step that runs late delays every letter after it. Meanwhile the same computer runs a radio, a display and software updates.
2. **A wall.** Raw neural data is about as private as data gets. In the US, a BCI with a network connection is a "cyber device" under section 524B of the FD&C Act, and FDA's 2026 cybersecurity guidance asks for a security architecture. The part of the system that talks to the network should not be able to read the electrodes.

QNX was built for exactly this pair: a priority scheduler that is predictable, and a microkernel in which every service is a separate process whose rights the kernel checks.

## What runs on QNX

Three processes, started by SLM in order. Each runs under its own security policy type.

| Process | Type | What it does |
|---|---|---|
| `cortexd` | `cortex_t` | A **resource manager** at `/dev/cortex`. It plays the electrode front end. A 10 ms CLOCK_MONOTONIC timer sends a **pulse**, and each pulse releases one 10 ms bin of T5's recorded spike counts (192 channels) into a 512-bin ring. `read()` blocks (`_RESMGR_NOREPLY`, answered by `MsgReply` from the tick). Each bin carries its release time and how late its tick was. If ticks are missed, it releases every overdue bin, the way an amplifier's buffer would. A test bench uses `devctl` to disconnect electrodes. |
| `quilld` | `quill_t` | The decoder. It runs at **SCHED_FIFO 50** with its memory locked (`mlockall`) and blocks on `/dev/cortex`. Every second bin it runs one 20 ms step of the published network, ported to C: z-scoring, Gaussian smoothing, a per-day input layer, two GRU-512 layers and a character readout. As in the paper, the second layer and the readout run on every fifth step (every 100 ms). It times each step against the bin's tick (`ClockCycles`) and counts every step that ends more than 20 ms after its tick. It serves text and counters as JSON at `/dev/quill`. |
| `quillnet` | `net_t` | The only process with a socket (TCP 7070). It reads `/dev/quill` and nothing else. Under `image/quill.policy` it has no `channel_connect` right to `cortex_t`, so `open("/dev/cortex")` returns **EPERM**. It tries anyway every 5 s and reports the errno, and the live page shows it. |

**The dead-electrode guard** is the part of the model that is our own. Over years, implanted electrodes get lost. When a connector fails, the channel suddenly reads zero spikes. The network has never seen that, and it reads a run of zeros as a strong negative signal, not as missing data. The guard learns each channel's firing rate from calibration. When a channel stays silent for longer than its own rate makes plausible (a run with P < 10⁻⁴, at least 500 ms), the guard feeds it its calibration mean (z = 0) until the channel fires again. It is causal, needs no retraining, and costs one counter per channel.

## Results

All numbers measure our own software. They are in [web/numbers.json](web/numbers.json), with the raw logs in [evidence/](evidence/).

The main run: five QNX 8.0 guests under KVM on a Dell XPS 15 7590 laptop (Intel Core i7-9750H), one vCPU each, every vCPU thread pinned to its own core at SCHED_FIFO 20 on the host, all five at once (`tools/kvm/run-pinned.sh`). Each replays all 63 held-out test sentences, 155,171 decoding steps. A step is late when it ends more than 20 ms after the tick of its bin.

| Run | Setup | Late steps | Slowest step | Character errors |
|---|---|---|---|---|
| A | quilld at SCHED_FIFO 50; spin loop + 32 MB memcpy streamer at priority 10 on the same core | **0 of 155,171** | 14.5 ms | 3.4% |
| B | quilld demoted to SCHED_RR 10, the load's own priority | 135,813 of 135,915 (55 sentences before the window closed) | 5.1 s | 22% |
| C | no load | 0 | 16.3 ms | 3.4% |
| D | load as A; the 12 busiest electrodes go silent halfway through each sentence; guard on | 20, in 9 sentences | 27.6 ms | 6.5% |
| E | as D, guard off | 0 | 15.6 ms | 8.4% |

- **Same text as offline.** In A, C, D and E, the final text on QNX equals the same C decoder run offline on Linux, letter for letter, for all 252 sentences.
- **D's late steps** come late in the run (sentences 39–62). In each, the step started late; the decode itself never took longer than the deadline. Rerun with only two guests (`tools/kvm/run-pair.sh`), D had 0 late steps (slowest 19.8 ms) and A had 0 (16.6 ms).
- **Earlier runs** without pinning are in `evidence/kvm/solo` (each guest alone) and `evidence/kvm/shared` (guests sharing the laptop). There, even the run with no load had late steps (4 and 53): the host's scheduler, not the load inside the guest.
- **The guard, offline, all 63 sentences** (`evidence/offline`): intact 3.2% → 3.4% with the guard on; 12 electrodes lost 8.4% → 6.5%; 24 lost 36.8% → 24.9%.

## Try it

Open https://hk-quill.fly.dev:

- **The paper** at the top replays a run recorded on QNX 8.0: letters appear at T5's own pace, and wrong letters get a red mark. The electrode map and the deadline strip move with it. The tabs switch between runs: decoder first with the CPU flooded, 12 electrodes failing mid-sentence (guard on, then off), and the decoder demoted to the load's priority.
- **QNX, running right now** is the same image booting on the web server under QEMU without KVM. That CPU is emulated and several times slower than real hardware, so cortexd plays at 0.4× speed and the deadline stretches to match. Press *Disconnect 12 electrodes* and watch the text, the guard and the console. Press *Try it: open /dev/cortex as net_t* to have `quillctl` start as `net_t` (`on -T net_t`) and be refused by the policy. The process table is live `pidin` output with each process's security type.

## Build and run

You need QNX SDP 8.0 (QNX Everywhere, non-commercial licence). The target is x86_64 under QEMU, with an image built by `mkqnximage --type=qemu --slm=yes --secpol=secure`. The toolchain is `qcc -Vgcc_ntox86_64` (GCC 12 from SDP 8.0). The host is Ubuntu 24.04.

1. **Data.** Download the dataset archive from the Dryad release (doi:10.5061/dryad.wh70rxwmv) and run `cd tools/export && ./run.sh path/to/archive.tar.gz`. It unpacks the parts it needs and runs `export_all.py` (with uv and tensorflow-cpu) into `tools/export/out`: the 63 held-out sentences (192 × 10 ms spike-count bins, `.u8`), each day's input layer and the network weights (`base.f32`).
2. **Image.** `source ~/qnx800/qnxsdp-env.sh; QNX_SDP=~/qnx800 QUILL_DATA=tools/export/out image/build.sh`. This builds the five QNX programs with `make qnx`, stages the data and runs `mkqnximage` with `image/quill.policy`.
3. **Boot.** `image/run-qemu.sh` uses KVM when it is available. `quillctl show` prints the decoder's state, and `quillctl cut 12 top`, `restore`, `guard on|off` and `prio fifo|rr N` drive it.
4. **Web.** `node server/server.js`, then open http://localhost:8080. The server starts QEMU itself.
5. **Benches.** `tools/kvm/run-pinned.sh` runs all five benches at once (KVM, one vCPU each, pinned, see `tools/kvm/bench-*.txt`); `tools/kvm/run-pair.sh` runs any two. Then `tools/web/make_runs.py` turns the logs into the page's replay data and `evidence/kvm/pinned/summary.json`, and `tools/web/collect_numbers.py` writes `web/numbers.json`.
6. **Offline accuracy.** `eval/run_eval.sh tools/export/out evidence/offline/results.tsv`, then `python3 eval/score.py tools/export/out/manifest.json evidence/offline/results.tsv`.

The policy was generated, not written by hand: an `--secpol=open` image ran every component and `secpolgenerate` recorded what each process did (`tools/kvm/gen-policy.txt`, `evidence/kvm/gen.serial`). Then two rights were removed by hand: `net_t` lost `channel_connect` to `cortex_t`, and the console gained `settypeid:net_t` so the denial can be shown.

## Limits

- Quill is not a medical device and there is no implant. `cortexd` replays recordings at their real pace. The network is the one Willett et al. trained. We ported its inference to C and added the guard; we did not retrain it.
- The real-time runs used KVM guests on an Intel i7 laptop, not certified hardware. The live page is emulated and runs at 0.4× speed.
- Error rates are per character, with no language model. The paper reports 0.89% with a language model and 5.4–5.9% online without one.

## Licence and credits

Code: MIT ([LICENSE](LICENSE)). Data and network weights: Willett, Avansino, Hochberg, Henderson and Shenoy, CC0, Dryad doi:10.5061/dryad.wh70rxwmv. QNX SDP 8.0 under the QNX Everywhere non-commercial licence.

Built by AI agents (Claude) run by Touko Ursin.
