/* Quill decoder core: a streaming, allocation-free C implementation of the inference path of the published
   (CC0) handwriting brain-to-text network of Willett et al., Nature 2021 (participant T5, BrainGate).
   Input: raw 10 ms threshold-crossing counts from 192 electrodes. Output: characters.
   Written from scratch from the paper's Methods and the checkpoint's stored hyper-parameters.
   The same file builds for QNX 8.0 (qcc) and for a Linux host (gcc). */
#ifndef QUILL_CORE_H
#define QUILL_CORE_H
#include <stdint.h>
#include <stddef.h>
#define QC_NI 192      /* electrodes (two 96-channel Utah arrays) */
#define QC_NH 512      /* GRU units per layer */
#define QC_NO 32       /* 31 characters + new-character signal */
#define QC_RAD 8       /* Gaussian smoothing radius, in 20 ms steps */
#define QC_DELAY 50    /* the network was trained to answer 1 s late */
#define QC_SKIP 5      /* layer 2 runs every 5th step (100 ms) */
#define QC_OFF 5       /* a character's identity is read 5 steps after its onset */
#define QC_ZR (2*QC_RAD+1)
#define QC_FLUSH (QC_RAD+QC_DELAY) /* steps after the last bin until the last character is out */
#define QC_LPN 16

typedef struct { float *Wg,*bg,*Wx,*bx,*Wh,*bh; int ni; } qc_cell;
typedef struct {
  qc_cell L1, L2; float *st, *Wo, *bo;   /* shared network */
  float *Wd, *bd;                        /* day-specific input layer */
} qc_model;

typedef struct {
  const qc_model *m;
  float mean[QC_NI], sd[QC_NI];          /* per-block z-score parameters */
  float gk[2*QC_RAD+1];
  float z[QC_ZR][QC_NI];                 /* ring of z-scored 20 ms bins */
  float h1[QC_NH], h2[QC_NH];
  long n;                                /* 20 ms steps of input pushed this trial */
  long T;                                /* steps in the trial, known once it ends (-1 before) */
  long step;                             /* RNN steps run this trial */
  float ns[QC_OFF+3]; float cp[QC_OFF+3][31]; /* rings of the new-character signal and char logits by d */
  /* dead-electrode guard (our addition): a channel silent for far longer than its own firing rate makes
     plausible is treated as disconnected and fed its calibration mean (z = 0) until it fires again */
  int guard; long run[QC_NI]; long thr[QC_NI]; uint8_t dead[QC_NI]; int ndead; long dead_events;
  int done;
  long nemit;                            /* characters emitted this trial */
  float lp[QC_LPN][31];                  /* log-probabilities of the last QC_LPN emitted characters, by nemit % QC_LPN,
                                            for a language model in another process */
} qc_state;

int  qc_load(qc_model *m, const char *base_path, const char *day_path);
/* point the shared network at weights already in memory, laid out as in base_path; returns the floats used */
size_t qc_map(qc_model *m, const float *base);
void qc_begin(qc_state *s, const qc_model *m, const float *norm /* mean[192], sd[192] */, int guard);
/* one 20 ms step with two new 10 ms bins; writes 0 or 1 characters to out, returns the count */
int  qc_push(qc_state *s, const uint8_t *bin_a, const uint8_t *bin_b, char *out);
/* call once after the last bin of the trial */
void qc_end(qc_state *s);
/* one flush step (no new input); returns characters written to out (may be several at the very end), -1 when the trial is complete */
int  qc_flush(qc_state *s, char *out);
extern const char QC_CHARS[];
extern volatile unsigned qc_beat;   /* advances while a step computes */
#endif
