/* quill_eval: run the Quill core over one recorded sentence, offline, with optional electrode loss.
   Usage: quill_eval base.f32 day.f32 sentence_prefix [K sel(0 rand,1 top) seed guard frac]
   Prints: prefix TAB decoded TAB dead_events */
#include "../src/quill_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) {
  if (argc < 4) { fprintf(stderr, "quill_eval base.f32 day.f32 prefix [K sel seed guard frac]\n"); return 1; }
  static qc_model m; if (qc_load(&m, argv[1], argv[2])) { fprintf(stderr, "load failed\n"); return 1; }
  char p[600]; float norm[2*QC_NI];
  snprintf(p, sizeof p, "%s.norm", argv[3]); FILE *f = fopen(p, "rb"); if (!f || fread(norm, 4, 2*QC_NI, f) != 2*QC_NI) { perror(p); return 1; } fclose(f);
  snprintf(p, sizeof p, "%s.u8", argv[3]); f = fopen(p, "rb"); if (!f) { perror(p); return 1; }
  fseek(f, 0, SEEK_END); long nb = ftell(f) / QC_NI; rewind(f);
  uint8_t *bins = malloc(nb * QC_NI); if (fread(bins, 1, nb * QC_NI, f) != (size_t)(nb * QC_NI)) return 1; fclose(f);
  int K = argc > 4 ? atoi(argv[4]) : 0, sel = argc > 5 ? atoi(argv[5]) : 0; unsigned seed = argc > 6 ? atoi(argv[6]) : 1;
  int guard = argc > 7 ? atoi(argv[7]) : 0; double frac = argc > 8 ? atof(argv[8]) : 0.5;
  int idx[QC_NI], drop[QC_NI] = {0}; for (int c = 0; c < QC_NI; c++) idx[c] = c;
  if (sel == 1) { for (int i = 0; i < QC_NI; i++) for (int j = i + 1; j < QC_NI; j++) if (norm[idx[j]] > norm[idx[i]]) { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; } }
  else { srand(seed); for (int i = QC_NI - 1; i > 0; i--) { int j = rand() % (i + 1); int t = idx[i]; idx[i] = idx[j]; idx[j] = t; } }
  for (int i = 0; i < K; i++) drop[idx[i]] = 1;
  long dropat = (long)(nb * frac);
  static qc_state s; qc_begin(&s, &m, norm, guard);
  char out[4096]; int no = 0; uint8_t a[QC_NI], b[QC_NI];
  FILE *lpf = NULL; const char *lpd = getenv("QE_LP");   /* QE_LP=dir: also write each character's 31 log-probabilities */
  if (lpd) { const char *bn = strrchr(argv[3], '/'); snprintf(p, sizeof p, "%s/%s.lp", lpd, bn ? bn + 1 : argv[3]); lpf = fopen(p, "wb"); }
#define LPW(w) do { if (lpf) for (long k = s.nemit - (w); k < s.nemit; k++) fwrite(s.lp[k % QC_LPN], 4, 31, lpf); } while (0)
  long T = nb / 2;
  for (long n = 0; n < T; n++) {
    memcpy(a, bins + (2*n) * QC_NI, QC_NI); memcpy(b, bins + (2*n+1) * QC_NI, QC_NI);
    if (K) for (int c = 0; c < QC_NI; c++) if (drop[c]) { if (2*n >= dropat) a[c] = 0; if (2*n+1 >= dropat) b[c] = 0; }
    int w1 = qc_push(&s, a, b, out + no); no += w1; LPW(w1);
  }
  qc_end(&s); int w; while ((w = qc_flush(&s, out + no)) >= 0) { no += w; LPW(w); }
  if (lpf) fclose(lpf);
  out[no] = 0; printf("%s\t%s\t%ld\n", argv[3], out, s.dead_events);
  return 0;
}
