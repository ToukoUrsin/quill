/* Quill's language model (see quill_lm.h). Plain C, no allocation after qlm_load. */
#include "quill_lm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
enum { SP = 26, COMMA = 27, APOS = 28, PERIOD = 29, QMARK = 30 };
enum { K_START, K_WORD, K_SEP };
static int chidx(char c) { if (c >= 'a' && c <= 'z') return c - 'a'; if (c == '\'') return APOS; return -1; }
static const char ALPHA[] = "abcdefghijklmnopqrstuvwxyz>,'~?";

int qlm_load(qlm_model *m, const char *path) {
  FILE *f = fopen(path, "rb"); if (!f) return -1;
  char mg[4]; uint32_t h[3];
  if (fread(mg, 1, 4, f) != 4 || memcmp(mg, "QLM1", 4) || fread(h, 4, 3, f) != 3 || h[0] > 65535) { fclose(f); return -1; }
  int nv = m->nv = h[0] + 1; uint32_t nb = m->nb = h[1]; double ntok = h[2];
  m->woff = calloc(nv + 1, 4); m->wlen = calloc(nv, 1); m->lu = malloc(nv * 4);
  m->wbuf = malloc((size_t)nv * (QLM_MAXL + 2)); m->wch = malloc((size_t)nv * (QLM_MAXL + 2));
  m->bstart = calloc(nv + 1, 4); m->bb = malloc((size_t)nb * 2); m->lb = malloc((size_t)nb * 4);
  m->byl = malloc(nv * 4);
  uint32_t *cnt = malloc(nv * 4);
  if (!m->woff || !m->wlen || !m->lu || !m->wbuf || !m->wch || !m->bstart || !m->bb || !m->lb || !m->byl || !cnt) { fclose(f); return -1; }
  uint32_t o = 0;
  for (int i = 1; i < nv; i++) {               /* words longer than a span can be are kept out (their bytes are skipped) */
    uint8_t L; char w[256]; if (fread(&L, 1, 1, f) != 1 || fread(w, 1, L, f) != L) { fclose(f); return -1; }
    m->woff[i] = o; int ok = L <= QLM_MAXL + 2;
    for (int k = 0; ok && k < L; k++) { int c = chidx(w[k]); if (c < 0) ok = 0; else { m->wbuf[o + k] = w[k]; m->wch[o + k] = c; } }
    m->wlen[i] = ok ? L : 0; if (ok) o += L;   /* digits, dashes: never a candidate */
  }
  if (fread(cnt + 1, 4, nv - 1, f) != (size_t)(nv - 1)) { fclose(f); return -1; }
  for (int i = 1; i < nv; i++) m->lu[i] = logf(cnt[i] / ntok);
  m->lu[0] = logf(1.0 / ntok);
  /* bigrams arrive sorted by (a, b): keep b and the count, then turn counts into ln P(b|a) */
  for (uint32_t i = 0; i < nb; i++) {
    uint16_t ab[2]; uint32_t c;
    if (fread(ab, 2, 2, f) != 2 || fread(&c, 4, 1, f) != 1) { fclose(f); return -1; }
    m->bb[i] = ab[1]; m->lb[i] = c; m->bstart[ab[0] + 1] = i + 1;
  }
  fclose(f);
  for (int i = 1; i <= nv; i++) if (m->bstart[i] < m->bstart[i - 1]) m->bstart[i] = m->bstart[i - 1];
  for (int a = 0; a < nv; a++) {
    double ca = cnt[a];
    if (a == 0) { ca = 0; for (uint32_t i = m->bstart[0]; i < m->bstart[1]; i++) ca += m->lb[i]; }   /* the start of a sentence */
    for (uint32_t i = m->bstart[a]; i < m->bstart[a + 1]; i++) m->lb[i] = logf(m->lb[i] / ca);
  }
  free(cnt);
  int at = 0;                                  /* word ids grouped by length */
  for (int L = 0; L < QLM_MAXL + 3; L++) {
    m->bylen[L] = m->byl + at; m->nbylen[L] = 0;
    for (int i = 1; i < nv; i++) if (L && m->wlen[i] == L) m->bylen[L][m->nbylen[L]++] = i;
    at += m->nbylen[L];
  }
  return 0;
}
static float bigram(const qlm_model *m, int a, int b) {
  if (b <= 0) return m->lu[0];
  if (a < 0) return m->lu[b];   /* after a word the vocabulary lacks: the word's own frequency */
  uint32_t lo = m->bstart[a], hi = m->bstart[a + 1];
  while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (m->bb[mid] < b) lo = mid + 1; else hi = mid; }
  if (lo < m->bstart[a + 1] && m->bb[lo] == b) return m->lb[lo];
  return logf(0.4f) + m->lu[b];   /* back off to the word's own frequency */
}
void qlm_begin(qlm_state *s, const qlm_model *m) {
  memset(s->nh, 0, sizeof s->nh); s->m = m; s->n = 0;
  s->nh[0] = 1; s->h[0][0] = (qlm_hyp){ 0, 0, -1, -1, K_START, 0, 0 };
  if (!s->a_lm) { s->a_lm = 0.3f; s->del = 4.5f; s->ins = 4.5f; s->miss = 3.0f; s->oov = 9.0f; s->wpen = 0.0f; s->spc = -0.3f; }   /* tuned on the odd-numbered sentences */
}
static void add(qlm_state *s, int pos, qlm_hyp x) {
  int n = s->nh[pos]; qlm_hyp *H = s->h[pos];
  for (int i = 0; i < n; i++) if (H[i].kind == x.kind && H[i].word == x.word) { if (x.cost < H[i].cost) H[i] = x; return; }   /* recombine */
  if (n < QLM_B) { H[s->nh[pos]++] = x; return; }
  int w = 0; for (int i = 1; i < n; i++) if (H[i].cost > H[w].cost) w = i;
  if (x.cost < H[w].cost) H[w] = x;
}
/* cost of reading the span of written characters [i, j) as word v: letters priced by -ln p, drops and additions by fixed costs */
static float span_cost(const qlm_state *s, int i, int j, const uint8_t *v, int M, float bound) {
  int L = j - i; float D[QLM_MAXL + 4], P[QLM_MAXL + 4];
  for (int b = 0; b <= L; b++) P[b] = b * s->ins;
  for (int a = 1; a <= M; a++) {
    D[0] = a * s->del; float rowmin = D[0];
    for (int b = 1; b <= L; b++) {
      float c = P[b - 1] - s->lp[i + b - 1][v[a - 1]];
      float d = P[b] + s->del; if (d < c) c = d;
      float e = D[b - 1] + s->ins; if (e < c) c = e;
      D[b] = c; if (c < rowmin) rowmin = c;
    }
    if (rowmin > bound) return 1e9f;
    memcpy(P, D, (L + 1) * sizeof(float));
  }
  return P[L];
}
void qlm_push(qlm_state *s, const float *lp) {
  if (s->n >= QLM_MAXC) return;
  int j = s->n; memcpy(s->lp[j], lp, 31 * sizeof(float)); s->n = ++j; s->nh[j] = 0;
  const qlm_model *m = s->m;
  /* a separator: the last character read as a space or a punctuation mark, after a word */
  for (int hi = 0; hi < s->nh[j - 1]; hi++) {
    qlm_hyp h = s->h[j - 1][hi]; if (h.kind == K_START) continue;
    const float *l = s->lp[j - 1]; int best = -1; float cs = 1e9f;
    /* after a word: a space or a mark; after a mark: a space; after a space: a comma (as in "kitchen , got") */
    for (int k = SP; k <= QMARK; k++) {
      if (k == APOS) continue;
      if (h.kind == K_SEP && (h.tok == '>' ? k != COMMA : k != SP)) continue;
      if (-l[k] < cs) { cs = -l[k]; best = k; }
    }
    if (best < 0) continue;
    add(s, j, (qlm_hyp){ h.cost + cs, h.word, j - 1, hi, K_SEP, 1, ALPHA[best] });
  }
  /* a word ending here: every span [i, j) up to QLM_MAXL characters, from every position with hypotheses */
  for (int i = j - 1; i >= 0 && j - i <= QLM_MAXL; i--) {
    if (!s->nh[i]) continue;
    int L = j - i; float self = 0; int has_sp = 0, sure_sp = 0;
    for (int b = i; b < j; b++) { int a = 0; for (int k = 1; k < 31; k++) if (s->lp[b][k] > s->lp[b][a]) a = k; self += -s->lp[b][a]; if (a >= SP && a != APOS) has_sp = 1; if (s->lp[b][SP] > s->spc) sure_sp = 1; }
    if (sure_sp) continue;   /* a span never swallows a space the network is sure of */
    /* candidates: the QLM_K cheapest words of nearby length */
    int cw[QLM_K]; float cc[QLM_K]; int nc = 0; float worst = 1e9f;
    for (int M = L - 2 < 1 ? 1 : L - 2; M <= L + 2 && M < QLM_MAXL + 3; M++)
      for (int q = 0; q < m->nbylen[M]; q++) {
        int v = m->bylen[M][q];
        float c = span_cost(s, i, j, m->wch + m->woff[v], M, nc < QLM_K ? 1e8f : worst);
        if (c >= 1e8f) continue;
        if (nc < QLM_K) { cw[nc] = v; cc[nc++] = c; if (nc == QLM_K) { worst = cc[0]; for (int t = 1; t < nc; t++) if (cc[t] > worst) worst = cc[t]; } }
        else if (c < worst) { int w = 0; for (int t = 1; t < nc; t++) if (cc[t] > cc[w]) w = t; cw[w] = v; cc[w] = c; worst = cc[0]; for (int t = 1; t < nc; t++) if (cc[t] > worst) worst = cc[t]; }
      }
    for (int hi = 0; hi < s->nh[i]; hi++) {
      qlm_hyp h = s->h[i][hi]; float base = h.cost + (h.kind == K_WORD ? s->miss : 0);
      for (int t = 0; t < nc; t++)
        add(s, j, (qlm_hyp){ base + cc[t] - s->a_lm * bigram(m, h.word, cw[t]) + s->wpen, cw[t], i, hi, K_WORD, L, 0 });
      if (!has_sp) add(s, j, (qlm_hyp){ base + self + s->oov - s->a_lm * m->lu[0], -1 - i, i, hi, K_WORD, L, 0 });   /* as written */
    }
  }
}
int qlm_text(const qlm_state *s, char *out, int cap) {
  int j = s->n; if (!s->nh[j]) { out[0] = 0; return 0; }
  int b = 0; for (int i = 1; i < s->nh[j]; i++) if (s->h[j][i].cost < s->h[j][b].cost) b = i;
  /* walk back, then write forward */
  int pos[QLM_MAXC + 1], hix[QLM_MAXC + 1], n = 0;
  for (int p = j, hi = b; p > 0 && hi >= 0; ) { pos[n] = p; hix[n++] = hi; const qlm_hyp *h = &s->h[p][hi]; p = h->prev_pos; hi = h->prev_h; }
  int w = 0;
  for (int k = n - 1; k >= 0; k--) {
    const qlm_hyp *h = &s->h[pos[k]][hix[k]];
    if (h->kind == K_SEP) { if (w < cap - 1) out[w++] = h->tok; continue; }
    if (k < n - 1 && s->h[pos[k + 1]][hix[k + 1]].kind == K_WORD && w < cap - 1) out[w++] = '>';   /* a missing space */
    if (h->word > 0) { const qlm_model *m = s->m; for (int t = 0; t < m->wlen[h->word] && w < cap - 1; t++) out[w++] = m->wbuf[m->woff[h->word] + t]; }
    else { int i = -1 - h->word; for (int t = i; t < pos[k] && w < cap - 1; t++) { int a = 0; for (int q = 1; q < 31; q++) if (s->lp[t][q] > s->lp[t][a]) a = q; out[w++] = ALPHA[a]; } }
  }
  out[w] = 0; return w;
}
