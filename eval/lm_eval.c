/* lm_eval: the language model offline, on the per-letter probabilities quill_eval writes (QE_LP=dir).
   lm_eval lm.bin truths.tsv lpdir a_lm del ins miss oov wpen [half: 1 odd sentences, 2 even, 0 all]   (env SPC, V=1 prints each sentence) */
#include "../src/quill_lm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static int ed(const char *a, const char *b) { int n = strlen(a), m = strlen(b); int *P = malloc((m+1)*4), *D = malloc((m+1)*4);
  for (int j = 0; j <= m; j++) P[j] = j;
  for (int i = 1; i <= n; i++) { D[0] = i; for (int j = 1; j <= m; j++) { int c = P[j-1] + (a[i-1] != b[j-1]); if (P[j]+1 < c) c = P[j]+1; if (D[j-1]+1 < c) c = D[j-1]+1; D[j] = c; } memcpy(P, D, (m+1)*4); }
  int r = P[m]; free(P); free(D); return r; }
static const char AL[] = "abcdefghijklmnopqrstuvwxyz>,'~?";
static qlm_state S;
int main(int argc, char **argv) {
  /* lm_eval lm.bin truths.tsv lpdir a_lm del ins miss oov wpen [half] */
  qlm_model m; if (qlm_load(&m, argv[1])) { fprintf(stderr, "load\n"); return 1; }
  FILE *t = fopen(argv[2], "r"); char line[2048]; long er = 0, el = 0, tl = 0; double secs = 0; int half = argc > 10 ? atoi(argv[10]) : 0, k = 0;
  while (fgets(line, sizeof line, t)) {
    char *name = strtok(line, "\t"), *truth = strtok(0, "\t\n"); k++;
    if (half == 1 && k % 2 == 0) continue; if (half == 2 && k % 2 == 1) continue;
    char p[512]; snprintf(p, sizeof p, "%s/%s.lp", argv[3], name); FILE *f = fopen(p, "rb"); if (!f) continue;
    memset(&S, 0, sizeof S); S.a_lm = atof(argv[4]); S.del = atof(argv[5]); S.ins = atof(argv[6]); S.miss = atof(argv[7]); S.oov = atof(argv[8]); S.wpen = atof(argv[9]); S.spc = getenv("SPC") ? atof(getenv("SPC")) : -0.02f;
    qlm_begin(&S, &m); float lp[31]; char raw[512]; int nr = 0; clock_t c0 = clock();
    while (fread(lp, 4, 31, f) == 31) { int a = 0; for (int q = 1; q < 31; q++) if (lp[q] > lp[a]) a = q; raw[nr++] = AL[a]; qlm_push(&S, lp); }
    raw[nr] = 0; fclose(f); secs += (double)(clock() - c0) / CLOCKS_PER_SEC;
    char out[512]; qlm_text(&S, out, sizeof out);
    int e1 = ed(raw, truth), e2 = ed(out, truth); er += e1; el += e2; tl += strlen(truth);
    if (getenv("V")) printf("%s\t%d\t%d\t%s\t%s\t%s\n", name, e1, e2, truth, raw, out);
  }
  printf("RESULT raw %.4f lm %.4f chars %ld cpu %.1fs\n", (double)er/tl, (double)el/tl, tl, secs);
  return 0;
}
