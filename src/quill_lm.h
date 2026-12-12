/* Quill's language model: turns the decoder's per-character probabilities into words.
   A word lattice over the characters as they arrive: each word of a 40,000-word vocabulary can cover a span of
   written characters (with letters substituted, dropped or added, each priced by the network's own probabilities),
   words are joined by a space, a punctuation mark or a missing space, and a bigram model of English scores each
   word given the one before. A word the vocabulary lacks (a name) can stand as written. Built for a separate,
   lower-priority process: it reads the decoder's output and can never delay a decoding step. */
#ifndef QUILL_LM_H
#define QUILL_LM_H
#include <stdint.h>
#define QLM_MAXC 400   /* characters in one sentence */
#define QLM_MAXL 16    /* longest word span */
#define QLM_B 12       /* hypotheses kept at each character position */
#define QLM_K 10       /* candidate words kept for each span */
typedef struct {
  int nv; char *wbuf; uint32_t *woff; uint8_t *wlen; uint8_t *wch;   /* words, and their letters as character indices */
  float *lu;                     /* ln P(word) */
  uint32_t nb, *bstart; uint16_t *bb; float *lb;   /* bigrams of word a: bb[bstart[a]..bstart[a+1]) sorted, ln P(b|a) */
  int *byl, *bylen[QLM_MAXL + 3]; int nbylen[QLM_MAXL + 3];   /* word ids by length */
} qlm_model;
typedef struct { float cost; int32_t word; int16_t prev_pos, prev_h; uint8_t kind; uint8_t len; char tok; } qlm_hyp;
typedef struct {
  const qlm_model *m;
  int n; float lp[QLM_MAXC][31];
  int nh[QLM_MAXC + 1]; qlm_hyp h[QLM_MAXC + 1][QLM_B];
  /* tuning */
  float a_lm, del, ins, miss, oov, wpen, spc;
} qlm_state;
int  qlm_load(qlm_model *m, const char *path);
void qlm_begin(qlm_state *s, const qlm_model *m);
/* one written character: its 31 log-probabilities, in the decoder's character order */
void qlm_push(qlm_state *s, const float *lp);
/* the best reading so far, in the decoder's alphabet ('>' space, '~' period); returns its length */
int  qlm_text(const qlm_state *s, char *out, int cap);
#endif
