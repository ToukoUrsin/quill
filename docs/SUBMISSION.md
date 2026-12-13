## Inspiration

T5 is a participant in the BrainGate trial. After a spinal cord injury he is "paralyzed from the neck down". In 2019 and 2020, with two 96-electrode arrays in his motor cortex, he copied sentences by "imagining that he was holding a pen on a piece of ruled paper", and a recurrent network turned his neurons into letters at 90 characters per minute (Willett et al., Nature 2021, doi:10.1038/s41586-021-03506-2). Recordings and network are public (CC0).

The implanted brain-computer interfaces we looked at run that decoder on a computer outside the skull (Neuralink's "decodes the data stream into actions and intents", neuralink.com/technology). That decoder has to take a step every 20 ms, survive its own bugs, and share its computer with whatever talks to the network, which should never read raw neural data. A connected device is a "cyber device" under section 524B of the FD&C Act, with its own FDA cybersecurity guidance (February 2026, fda.gov/media/119933/download). We built that computer on QNX.

## What it does

Quill is a brain-to-text decoder on QNX 8.0. It replays T5's recordings at their real pace through the published network, ported to C:

- **It writes through dead electrodes.** Electrodes fail in real arrays. When the 12 busiest go silent halfway through every sentence, the raw network reads silence as signal: 8.4% of letters wrong. Quill's guard spots each dead channel and rebuilds it from the live ones (a ridge regression on what they did together earlier in the sentence, solved by a thread below the decoder in a median 1.3 ms and used 100 ms after the failure): 4.8% wrong, against 3.4% with every electrode intact and 6.5% for the usual fix, the calibrated mean. On QNX, read through its language model: 2.1%, 34 of 63 sentences exactly right.
- **The network side can't touch the brain data.** Only one of Quill's processes has a socket, and the kernel's security policy refuses its attempt to open the electrodes with EPERM.
- **It met every deadline on a fenced bench core.** With its core flooded, it decoded all 63 held-out test sentences, 155,171 steps of 20 ms at real-time priority, and not one was late; the slowest took 14.1 ms.
- **It writes words, not just letters.** A language model runs as its own process at priority 10, below everything else, reading the decoder's letter scores read-only. On QNX it cut letters wrong from 3.36% to 0.98%: 44 of 63 sentences exactly right, up from 15. On the 31 sentences never used to tune it: 3.33% to 1.02%.
- **It survives its own crash and its own hang.** We killed the decoder process, or made it spin forever, halfway through every sentence. A warm standby decoder, already loaded and waiting, took over from the last checkpoint a median 1.2 ms after a kill and 4.6 ms after a hang began (a watchdog checks every millisecond that the step is still moving): 126 faults, no late step, same words.
- **A runaway above it can't starve it.** A thread at priority 58, above the decoder, its watchdog and its supervisor, spinning for one second under SCHED_FIFO makes about 50 steps late (51 in our recorded run, and the same live). Under QNX's SCHED_SPORADIC with 1 ms of every 20 ms, 3 of 155,171 steps were late, the slowest 24.3 ms; the idle run beside it, a separate guest, was late at the same moment. (A first batch on a busier laptop had 75 late steps; both batches are in evidence/kvm.)

The live site, https://hk-quill.fly.dev, runs the same QNX image under KVM on a core of its own and counts every late step. Start a sentence, then crash or hang the decoder, start a runaway, cut 12 electrodes, and watch the policy refuse the network process; while your sentence runs, only you can break it. If the laptop that hosts it is offline, the site boots the same image on an emulated CPU at 0.4x pace and says so. Codelab: github.com/ToukoUrsin/quill/blob/main/docs/CODELAB.md

## How we built it

Four processes in qnx/, started by SLM, each under its own security type:

- **cortexd** (cortexd.c) is a resource manager at /dev/cortex. A 10 ms timer pulse releases one bin of T5's spike counts (192 channels); read() blocks with _RESMGR_NOREPLY until the tick replies.
- **quilld** (quilld.c, network in src/quill_core.c) is the decoder at SCHED_FIFO 50, memory locked. Every second bin it runs one network step (two GRU-512 layers and a character readout), then copies its state into a checkpoint in shared memory. When electrodes go silent, a thread at FIFO 30 solves the rebuild weights from the live electrodes while the decoder keeps stepping. A supervisor at FIFO 56 fork()s the decoder and a warm standby, blocked on a robust mutex the decoder holds; when the decoder dies, the kernel hands the standby that mutex (EOWNERDEAD) and a new standby is forked. A watchdog thread at FIFO 55 kills a decoder whose step stops moving for two checks 1 ms apart.
- **quillsay** (quillsay.c, src/quill_lm.c) at SCHED_RR 10 searches a word lattice over the decoder's letter scores: 65,000 words and the 721,705 word pairs seen at least 10 times in WikiText-103, tuned on odd-numbered sentences offline.
- **quillnet** (quillnet.c) is the only process with a socket; it reads /dev/quill and /dev/quill-say only. The policy (secpolgenerate, edited by hand) denies net_t channel_connect to cortex_t.

We benchmarked under KVM on one laptop: single-vCPU guests, each on its own fenced core, loaded with a spin loop and a 32 MB memcpy streamer. Each configuration replays all 63 sentences (tools/kvm/run-v13.sh); serial logs are in evidence/kvm/.

## Challenges we ran into

- A new decoder must not lose a bin or decode one twice: the checkpoint records its last bin, and cortexd replays from there.
- Telling a hung step from a paused vCPU: a 10 ms step limit killed healthy decoders when the host paused the guest; watching the step's own progress fixed it.

## Accomplishments that we're proud of

- A security boundary the kernel enforces, shown live: `on -T net_t quillctl probe` fails with errno 1.

## What we learned

On QNX a crash costs one process, not the system: keep state you can hand over and a new process is back in milliseconds. Priority alone does not fence off the cache: our first language model, at the lowest priority, still pushed the decoder's slowest step from 15 to 21 ms; a third of its word pairs gave the same accuracy and the time back.

## What's next

Real target hardware with its own cache partitioning, and a live amplifier stream.

## Limits

Not a medical device. The guard also flags electrodes that are only quiet for a while (about 66 times a sentence in intact sentences); rebuilding those costs 0.1 points of letters wrong (3.2% to 3.4%). The network is Willett et al.'s; we ported its inference and added the guard and recovery. Timing is from KVM guests on an Intel laptop, not certified hardware; faults were injected by a test bench. In the film, shots captioned "Live site" are screen recordings of the live site, the console shots are a recorded QNX session, and the rest are 3D illustrations.

Built by AI agents (Claude) run by Touko Ursin. Code (MIT): https://github.com/ToukoUrsin/quill
