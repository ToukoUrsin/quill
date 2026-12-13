#include "quill_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
const char QC_CHARS[] = "abcdefghijklmnopqrstuvwxyz>,'~?";   /* '>' = space, '~' = period, as in the dataset */

static float *rd(FILE *f, size_t n) {
  float *p = malloc(n * 4);
  if (!p || fread(p, 4, n, f) != n) { free(p); return NULL; }
  return p;
}
static int rdcell(FILE *f, qc_cell *c, int ni) {
  c->ni = ni;
  return (c->Wg = rd(f, (size_t)(ni + QC_NH) * 2 * QC_NH)) && (c->bg = rd(f, 2 * QC_NH)) &&
         (c->Wx = rd(f, (size_t)ni * QC_NH)) && (c->bx = rd(f, QC_NH)) &&
         (c->Wh = rd(f, (size_t)QC_NH * QC_NH)) && (c->bh = rd(f, QC_NH));
}
int qc_load(qc_model *m, const char *base, const char *day) {
  FILE *f = fopen(base, "rb"); if (!f) return -1;
  int ok = rdcell(f, &m->L1, QC_NI) && rdcell(f, &m->L2, QC_NH) && (m->st = rd(f, QC_NH)) &&
           (m->Wo = rd(f, QC_NH * QC_NO)) && (m->bo = rd(f, QC_NO));
  fclose(f); if (!ok) return -2;
  f = fopen(day, "rb"); if (!f) return -3;
  ok = (m->Wd = rd(f, QC_NI * QC_NI)) && (m->bd = rd(f, QC_NI));
  fclose(f); return ok ? 0 : -4;
}
/* the same layout as qc_load reads, from a block of floats already in memory (e.g. shared memory) */
static const float *cur_; static float *take(size_t n) { const float *p = cur_; cur_ += n; return (float *)p; }
static void mapcell(qc_cell *c, int ni) {
  c->ni = ni; c->Wg = take((size_t)(ni + QC_NH) * 2 * QC_NH); c->bg = take(2 * QC_NH);
  c->Wx = take((size_t)ni * QC_NH); c->bx = take(QC_NH); c->Wh = take((size_t)QC_NH * QC_NH); c->bh = take(QC_NH);
}
size_t qc_map(qc_model *m, const float *base) {
  cur_ = base; mapcell(&m->L1, QC_NI); mapcell(&m->L2, QC_NH);
  m->st = take(QC_NH); m->Wo = take(QC_NH * QC_NO); m->bo = take(QC_NO);
  return (size_t)(cur_ - base);
}
volatile unsigned qc_beat;   /* counts rows of every matrix-vector product: a watchdog can tell a step that runs from one that is stuck */
static void matvec(const float *x, int n, const float *W, int m, float *y) {
  for (int i = 0; i < n; i++) { qc_beat++; float xi = x[i]; if (xi == 0.f) continue; const float *w = W + (size_t)i * m; for (int j = 0; j < m; j++) y[j] += xi * w[j]; }
}
static float sg(float x) { return 1.f / (1.f + expf(-x)); }
static void gru(const qc_cell *c, const float *x, float *h) {
  float g[2*QC_NH], a[QC_NH], b[QC_NH], xh[QC_NI + QC_NH > 2*QC_NH ? QC_NI + QC_NH : 2*QC_NH];
  memcpy(xh, x, c->ni * 4); memcpy(xh + c->ni, h, QC_NH * 4);
  memcpy(g, c->bg, 2*QC_NH*4); matvec(xh, c->ni + QC_NH, c->Wg, 2*QC_NH, g);
  memcpy(a, c->bx, QC_NH*4); matvec(x, c->ni, c->Wx, QC_NH, a);
  memcpy(b, c->bh, QC_NH*4); matvec(h, QC_NH, c->Wh, QC_NH, b);
  for (int j = 0; j < QC_NH; j++) { float r = sg(g[j]), u = sg(g[QC_NH + j]); float cc = tanhf(a[j] + r * b[j]); h[j] = u * h[j] + (1 - u) * cc; }
}
void qc_begin(qc_state *s, const qc_model *m, const float *norm, int guard) {
  memset(s, 0, sizeof *s); s->m = m; s->T = -1; s->guard = guard;
  for (int c = 0; c < QC_NI; c++) {
    s->mean[c] = norm[c]; s->sd[c] = norm[QC_NI + c];
    double lam = norm[c] > 1e-4 ? norm[c] : 1e-4;      /* mean count per 10 ms bin */
    long t = (long)ceil(log(1e4) / lam);               /* a silent run this long has P < 1e-4 */
    s->thr[c] = t < 50 ? 50 : t;                       /* and never shorter than 500 ms */
  }
  float gs = 0; for (int k = -QC_RAD; k <= QC_RAD; k++) { s->gk[k + QC_RAD] = expf(-0.5f * k * k / 4.f); gs += s->gk[k + QC_RAD]; }
  for (int k = 0; k < 2*QC_RAD+1; k++) s->gk[k] /= gs;
  memcpy(s->h1, m->st, QC_NH * 4);
}
static float in_val(qc_state *s, const uint8_t *bin, int c) {
  float v = bin[c];
  if (s->guard) {
    if (v > 0) { s->run[c] = 0; if (s->dead[c]) { s->dead[c] = 0; s->ndead--; } }
    else if (++s->run[c] >= s->thr[c]) {
      if (!s->dead[c]) { s->dead[c] = 1; s->ndead++; s->dead_events++; }
      return s->mean[c];
    }
  }
  return v;
}
static int emit(qc_state *s, long e, long dcp, char *out) {
  const float *q = s->cp[dcp % (QC_OFF+3)]; int b = 0;
  for (int k = 1; k < 31; k++) if (q[k] > q[b]) b = k;
  float *lp = s->lp[s->nemit++ % QC_LPN], z = 0;   /* log-softmax of the character logits, for the language model */
  for (int k = 0; k < 31; k++) z += expf(q[k] - q[b]);
  z = q[b] + logf(z);
  for (int k = 0; k < 31; k++) lp[k] = q[k] - z;
  *out = QC_CHARS[b]; return 1;
}
#define NS(i) s->ns[(i) % (QC_OFF+3)]
/* one RNN step at position n (input already in the ring if n < T) */
static int rnn_step(qc_state *s, char *out) {
  const qc_model *m = s->m; long n = s->step++; long t = n - QC_RAD; int w = 0;
  if (t < 0) return 0;
  float x[QC_NI];
  long T = s->T;
  if (T < 0 || t < T) {
    float sm[QC_NI]; memset(sm, 0, sizeof sm);
    for (int k = -QC_RAD; k <= QC_RAD; k++) {
      long q = t + k; if (q < 0) q = -q - 1; if (T >= 0 && q >= T) q = 2*T - q - 1;
      const float *zq = s->z[q % QC_ZR]; float g = s->gk[k + QC_RAD];
      for (int c = 0; c < QC_NI; c++) sm[c] += g * zq[c];
    }
    memcpy(x, m->bd, QC_NI * 4); matvec(sm, QC_NI, m->Wd, QC_NI, x);
  } else memset(x, 0, sizeof x);              /* zero input flushes the 1 s output delay, as in training */
  gru(&m->L1, x, s->h1); if (t % QC_SKIP == 0) gru(&m->L2, s->h1, s->h2);
  float o[QC_NO]; memcpy(o, m->bo, QC_NO * 4); matvec(s->h2, QC_NH, m->Wo, QC_NO, o);
  long d = t - QC_DELAY;
  if (d >= 0 && (T < 0 || d < T)) { NS(d) = sg(o[31]); memcpy(s->cp[d % (QC_OFF+3)], o, 31 * 4); }
  long e = d - QC_OFF;
  if (e >= 1 && (T < 0 || e < T) && NS(e) > 0.3f && NS(e - 1) <= 0.3f) w += emit(s, e, e + QC_OFF, out + w);
  if (T >= 0 && d == T - 1) {                 /* onsets in the last OFF steps: identity from the last step */
    for (long ee = (T - QC_OFF > 1 ? T - QC_OFF : 1); ee < T; ee++)
      if (NS(ee) > 0.3f && NS(ee - 1) <= 0.3f) w += emit(s, ee, T - 1, out + w);
    s->done = 1;
  }
  return w;
}
#define TRI(i, j) ((i) * ((i) + 1) / 2 + (j))   /* j <= i */
void qc_fix_solve(const float *S, float cnt, const uint8_t *mask, long step, qc_fix *out, double (*A)[QC_NI]) {
  double y[QC_NI]; int L[QC_NI], nl = 0;
  out->step = step; out->nd = 0;
  for (int c = 0; c < QC_NI; c++) if (mask[c]) { if (out->nd < QC_IMAXD) out->D[out->nd] = c; out->nd++; } else L[nl++] = c;
  if (out->nd > QC_IMAXD || cnt < 50 || nl < 1) { out->nd = 0; return; }   /* too many, or too little history: calibration mean */
  double tr = 0;
  for (int i = 0; i < nl; i++) { for (int j = 0; j <= i; j++) A[i][j] = S[TRI(L[i], L[j])] / cnt; tr += A[i][i]; }
  double r = 0.05 * tr / nl;                                   /* ridge: 5% of the mean variance, fixed in advance */
  for (int i = 0; i < nl; i++) A[i][i] += r;
  for (int j = 0; j < nl; j++) {                               /* Cholesky, lower triangle, in place */
    double d = A[j][j]; for (int k = 0; k < j; k++) d -= A[j][k] * A[j][k]; d = sqrt(d > 1e-12 ? d : 1e-12); A[j][j] = d;
    for (int i = j + 1; i < nl; i++) { double v = A[i][j]; for (int k = 0; k < j; k++) v -= A[i][k] * A[j][k]; A[i][j] = v / d; }
  }
  for (int q = 0; q < out->nd; q++) {
    int dq = out->D[q];
    for (int i = 0; i < nl; i++) y[i] = (L[i] > dq ? S[TRI(L[i], dq)] : S[TRI(dq, L[i])]) / cnt;
    for (int i = 0; i < nl; i++) { double v = y[i]; for (int k = 0; k < i; k++) v -= A[i][k] * y[k]; y[i] = v / A[i][i]; }
    for (int i = nl - 1; i >= 0; i--) { double v = y[i]; for (int k = i + 1; k < nl; k++) v -= A[k][i] * y[k]; y[i] = v / A[i][i]; }
    memset(out->beta[q], 0, sizeof out->beta[q]);
    for (int i = 0; i < nl; i++) out->beta[q][L[i]] = (float)y[i];
  }
}
static void rebuild(qc_state *s, float *z) {
  if (s->ndead == 0) {                                         /* all live: learn */
    for (int i = 0; i < QC_NI; i++) { float zi = z[i]; float *row = s->S + TRI(i, 0); for (int j = 0; j <= i; j++) row[j] += zi * z[j]; }
    s->cnt += 1; s->req_pending = 0; s->fix.nd = 0; memset(s->req_mask, 0, QC_NI); return;
  }
  long step = s->n;
  if (memcmp(s->req_mask, s->dead, QC_NI)) {                   /* the dead set changed: ask for new weights */
    memcpy(s->req_mask, s->dead, QC_NI); s->req_step = step; s->req_pending = 1; s->req_new = 1; s->fix_ready = 0; s->fix.nd = 0;
  }
  if (s->req_pending && step >= s->req_step + QC_ILAG) {      /* due: use the weights, solving here if nobody else did */
    if (!s->fix_ready || s->fix.step != s->req_step) { static double A[QC_NI][QC_NI]; qc_fix_solve(s->S, s->cnt, s->req_mask, s->req_step, &s->fix, A); s->fix_inline++; }
    s->req_pending = 0; s->fix_ready = 0; if (s->fix.nd) s->rebuilds++;
  }
  if (s->fix.nd && !s->req_pending) {
    float zz[QC_NI]; memcpy(zz, z, sizeof zz);
    for (int q = 0; q < s->fix.nd; q++) { const float *w = s->fix.beta[q]; float v = 0; for (int l = 0; l < QC_NI; l++) v += w[l] * zz[l]; z[s->fix.D[q]] = v; }
  }
}
int qc_push(qc_state *s, const uint8_t *a, const uint8_t *b, char *out) {
  float *z = s->z[s->n % QC_ZR];
  for (int c = 0; c < QC_NI; c++) z[c] = 0.5f * ((in_val(s, a, c) - s->mean[c]) / s->sd[c] + (in_val(s, b, c) - s->mean[c]) / s->sd[c]);
  if (s->guard == 2) rebuild(s, z);
  s->n++;
  return rnn_step(s, out);
}
void qc_end(qc_state *s) { s->T = s->n; }
int qc_flush(qc_state *s, char *out) {
  if (s->done) return -1;
  return rnn_step(s, out);
}
