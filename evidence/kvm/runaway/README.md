# Runaway smoke runs

One sentence (trial 7, "what rent do you pay for your housing?") replayed under KVM, with the CPU flooded (`hog c`, `hog m` at priority 10), while `hog r` starts a thread at priority 58 that spins without stopping. Driver scripts: `tools/kvm/runaway-smoke.txt`, `runaway-smoke2.txt`. The v10 columns are the current image (`runaway-smoke-v10.*`, `runaway-smoke2-v10.*`, both run at once inside the fenced bench slice by `tools/kvm/run-rs10.sh`); the v7 columns are the same scripts on the v7 image, on the live demo's core (`runaway-smoke.*`, `runaway-smoke2.*`).

| Runaway | v10: late steps | v10: slowest step | v7: late steps | v7: slowest step |
|---|---|---|---|---|
| SCHED_FIFO 58 for 1 s | 51 | 997.4 ms | 55 | 1001.8 ms |
| SCHED_SPORADIC 58, 2 ms of every 20 ms, for 3 s | 0 | 8.0 ms | 5 | 22.9 ms |
| SCHED_SPORADIC 58, 1 ms of every 20 ms, for 3 s | 0 | 5.5 ms | 0 | 16.0 ms |
| SCHED_SPORADIC 58, 0.5 ms of every 10 ms, for 3 s | 0 | 7.6 ms | 0 | 14.9 ms |
| SCHED_SPORADIC 58, 1 ms of every 20 ms, for 20 s | 0 | 10.1 ms | 0 | 12.5 ms |

Every run wrote the same final text. Under SCHED_FIFO the runaway also stops the decoder's watchdog (priority 55) for that second; on v10 the watchdog counts only the time it was awake to see, so it did not kill the healthy decoder afterwards. The full bench with the runaway in every sentence is bench H in `../main/`.
