/* Quill: shared definitions for the QNX 8.0 processes. */
#ifndef QUILL_H
#define QUILL_H
#include <stdint.h>
#include <devctl.h>
#define QUILL_NCH 192
/* one 10 ms bin as /dev/cortex delivers it */
typedef struct {
  uint32_t seq;        /* bin number since cortexd started */
  uint16_t trial;      /* index in the playlist */
  uint8_t  flags;      /* QB_* */
  uint8_t  ncut;       /* electrodes currently disconnected by the test bench */
  uint64_t t_rel;      /* ClockCycles() when the bin was released (the 10 ms tick) */
  uint32_t pace_us;    /* bin period */
  uint32_t lag_us;     /* how long after its nominal time (start + seq x period, CLOCK_MONOTONIC) the bin was released */
  uint8_t  ch[QUILL_NCH]; /* threshold crossings per electrode in this bin */
} quill_bin_t;
#define QB_START 1     /* first bin of a sentence */
#define QB_END   2     /* last bin of a sentence */
#define QB_REST  4     /* between sentences: no handwriting */
#define QB_CRASH 8     /* bench: the decoder kills itself (SIGKILL) on reading this bin */
#define QB_HANG  16    /* bench: the decoder's thread spins forever on reading this bin */

typedef struct { int32_t k; int32_t mode; int32_t seed; } quill_cut_t;   /* mode 1 = busiest first, 0 = random */
typedef struct {
  uint32_t seq, trial, ntrials, readers, ncut, overruns, pace_us, pad;
} quill_cortex_stats_t;
#define DCMD_CORTEX_CUT     __DIOT(_DCMD_MISC, 0x51, quill_cut_t)
#define DCMD_CORTEX_RESTORE __DION(_DCMD_MISC, 0x52)
#define DCMD_CORTEX_STATS   __DIOF(_DCMD_MISC, 0x53, quill_cortex_stats_t)
#define DCMD_CORTEX_GOTO    __DIOT(_DCMD_MISC, 0x54, int32_t)
typedef struct { int32_t k; int32_t mode; int32_t seed; int32_t permille; } quill_autocut_t;  /* bench: cut K electrodes at permille/1000 of every sentence */
#define DCMD_CORTEX_AUTOCUT __DIOT(_DCMD_MISC, 0x55, quill_autocut_t)
/* a restarted decoder continues from its checkpoint: deliver bins from this seq on (it must still be in the ring) */
#define DCMD_CORTEX_SEEK    __DIOT(_DCMD_MISC, 0x56, uint32_t)
typedef struct { int32_t mode; int32_t permille; } quill_autofault_t;  /* bench: mode 1 crash, 2 hang, 0 off, at permille/1000 of every sentence */
#define DCMD_CORTEX_AUTOFAULT __DIOT(_DCMD_MISC, 0x57, quill_autofault_t)
#define DCMD_CORTEX_PLAY    __DIOT(_DCMD_MISC, 0x58, int32_t)   /* play this sentence now (GOTO waits for the current one to end) */
#define DCMD_QUILL_GUARD    __DIOT(_DCMD_MISC, 0x61, int32_t)
#define DCMD_QUILL_RESET    __DION(_DCMD_MISC, 0x62)
typedef struct { int32_t policy; int32_t prio; } quill_prio_t;   /* policy: SCHED_FIFO or SCHED_RR */
#define DCMD_QUILL_PRIO     __DIOT(_DCMD_MISC, 0x63, quill_prio_t)
#define DCMD_QUILL_FAULT    __DIOT(_DCMD_MISC, 0x64, int32_t)   /* 1: crash (SIGKILL) at the next bin, 2: hang there */
/* /quill-lp: shared memory the decoder writes and the language model (quillsay) only reads: for the sentence being
   written, the 31 log-probabilities behind each letter. n counts letters; a new sentence sets n to 0 first, then seq0. */
#define QLP_MAX 256
#define QLP_MAGIC 0x514c5031u
typedef struct {
  uint32_t magic; volatile uint32_t seq0; volatile int32_t trial, n, done; float lp[QLP_MAX][31];
} quill_lp_t;
#endif
