# Runaway smoke runs

One sentence (trial 7, "what rent do you pay for your housing?") replayed on the live image under KVM, with the CPU flooded (`hog c`, `hog m` at priority 10), while `hog r` starts a thread at priority 58 that spins without stopping. Driver scripts: `tools/kvm/runaway-smoke.txt`, `runaway-smoke2.txt`.

| Runaway | Late steps in the sentence | Slowest step |
|---|---|---|
| SCHED_FIFO 58 for 1 s | 55 | 1001.8 ms |
| SCHED_SPORADIC 58, 2 ms of every 20 ms, for 3 s | 5 | 22.9 ms |
| SCHED_SPORADIC 58, 1 ms of every 20 ms, for 3 s | 0 | 16.0 ms |
| SCHED_SPORADIC 58, 0.5 ms of every 10 ms, for 3 s | 0 | 14.9 ms |
| SCHED_SPORADIC 58, 1 ms of every 20 ms, for 20 s | 0 | 12.5 ms |

Every run wrote the same final text. The full bench with the runaway in every sentence is bench H in `../main/`.
