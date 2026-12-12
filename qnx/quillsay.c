/* quillsay: Quill's language model, a separate process far below the decoder. It reads each letter's 31
   probabilities from the shared memory /quill-lp (it may not write there, and the policy gives its type, lm_t, no
   connection to the electrodes or to the decoder), finds the likeliest English words for the letters so far
   (src/quill_lm.c: a 65,000-word vocabulary and 2.3 million word pairs from WikiText-103), and serves the corrected
   text as JSON at /dev/quill-say for quillnet. It runs at round-robin priority 10 (-P), with the network process:
   when the CPU is short, the decoder at FIFO 50 still makes every step, and the corrected text only arrives later.
   Usage: quillsay [-d dir] [-P prio] */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include "quill.h"
#include "../src/quill_lm.h"

#define HIST 12
static qlm_model model; static qlm_state S;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
typedef struct { int trial; char text[QLM_MAXC]; } done_t;
static done_t D[HIST]; static int nd;
static char cur[QLM_MAXC]; static int cur_trial = -1, letters_cur, prio = 10;
static long letters; static double sum_us; static uint32_t worst_us; static uint64_t cps;

static int jstr(char *p, int cap, const char *s) {
  int n = 0; p[n++] = '"';
  for (; *s && n < cap - 8; s++) { char c = *s == '>' ? ' ' : *s == '~' ? '.' : *s; if (c == '"' || c == '\\') p[n++] = '\\'; p[n++] = c; }
  p[n++] = '"'; p[n] = 0; return n;
}
static int snapshot(char *p, int cap) {
  int n = 0; pthread_mutex_lock(&mu);
  n += snprintf(p + n, cap - n, "{\"trial\":%d,\"letters\":%d,\"text\":", cur_trial, letters_cur); n += jstr(p + n, cap - n, cur);
  n += snprintf(p + n, cap - n, ",\"words\":%d,\"pairs\":%u,\"prio\":%d,\"policy\":\"RR\",\"total_letters\":%ld,\"mean_us\":%.0f,\"worst_us\":%u,\"done\":[",
                model.nv - 1, model.nb, prio, letters, letters ? sum_us / letters : 0.0, worst_us);
  for (int i = 0; i < nd && n < cap - 600; i++) { n += snprintf(p + n, cap - n, "%s{\"trial\":%d,\"text\":", i ? "," : "", D[i].trial); n += jstr(p + n, cap - n, D[i].text); n += snprintf(p + n, cap - n, "}"); }
  n += snprintf(p + n, cap - n, "]}\n");
  pthread_mutex_unlock(&mu); return n;
}
static void finish(int trial) {             /* mu held */
  if (trial < 0) return;
  memmove(&D[1], &D[0], sizeof D[0] * (HIST - 1)); if (nd < HIST) nd++;
  D[0].trial = trial; strcpy(D[0].text, cur);
  printf("QUILLSAY trial=%d letters=%d mean_us=%.0f worst_us=%u text=%s\n", trial, letters_cur, letters ? sum_us / letters : 0.0, worst_us, cur); fflush(stdout);
}
/* the reader: every 20 ms, take the letters the decoder has added and extend the word lattice */
static void *reader(void *a) {
  struct sched_param sp = { .sched_priority = prio }; pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
  const quill_lp_t *L = MAP_FAILED;
  while (L == MAP_FAILED) {
    int fd = shm_open("/quill-lp", O_RDONLY, 0);
    if (fd >= 0) { L = mmap(NULL, sizeof(quill_lp_t), PROT_READ, MAP_SHARED, fd, 0); close(fd); }
    if (L == MAP_FAILED) sleep(1);
  }
  uint32_t seq0 = 0; int pushed = 0, trial = -1, finished = 1; float row[31];
  for (;;) {
    usleep(20000);
    if (L->magic != QLP_MAGIC) continue;
    uint32_t s0 = __atomic_load_n(&L->seq0, __ATOMIC_ACQUIRE);
    if (s0 != seq0) {                        /* a new sentence */
      pthread_mutex_lock(&mu); if (!finished) finish(trial); pthread_mutex_unlock(&mu);
      seq0 = s0; pushed = 0; finished = 0; trial = L->trial; qlm_begin(&S, &model);
      pthread_mutex_lock(&mu); cur[0] = 0; cur_trial = trial; letters_cur = 0; pthread_mutex_unlock(&mu);
    }
    int n = __atomic_load_n(&L->n, __ATOMIC_ACQUIRE), done = __atomic_load_n(&L->done, __ATOMIC_ACQUIRE);
    if (n > QLP_MAX) n = QLP_MAX;
    int changed = 0;
    while (pushed < n) {
      memcpy(row, L->lp[pushed], sizeof row);
      if (__atomic_load_n(&L->seq0, __ATOMIC_ACQUIRE) != seq0) break;   /* the decoder moved on while we read */
      uint64_t t0 = ClockCycles(); qlm_push(&S, row); uint64_t t1 = ClockCycles();
      uint32_t us = (uint32_t)((t1 - t0) * 1000000ULL / cps);
      pthread_mutex_lock(&mu); letters++; sum_us += us; if (us > worst_us) worst_us = us; pthread_mutex_unlock(&mu);
      pushed++; changed = 1;
    }
    if (changed) { char t[QLM_MAXC]; qlm_text(&S, t, sizeof t); pthread_mutex_lock(&mu); strcpy(cur, t); letters_cur = pushed; pthread_mutex_unlock(&mu); }
    if (done && !finished && pushed >= n && __atomic_load_n(&L->seq0, __ATOMIC_ACQUIRE) == seq0) {
      pthread_mutex_lock(&mu); finish(trial); pthread_mutex_unlock(&mu); finished = 1;
    }
  }
  return NULL;
}
typedef struct { iofunc_ocb_t o; char *buf; int len; } socb_t;
static IOFUNC_OCB_T *socb_calloc(resmgr_context_t *ctp, IOFUNC_ATTR_T *attr) {
  socb_t *o = calloc(1, sizeof *o); if (!o) return NULL;
  o->buf = malloc(8192); o->len = snapshot(o->buf, 8192); return (IOFUNC_OCB_T *)o;
}
static void socb_free(IOFUNC_OCB_T *ocb) { socb_t *o = (socb_t *)ocb; free(o->buf); free(o); }
static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
  int e = iofunc_read_verify(ctp, msg, ocb, NULL); if (e != EOK) return e;
  socb_t *o = (socb_t *)ocb; long off = o->o.offset; int n = 0;
  if (off < o->len) { n = o->len - off; if (n > (int)msg->i.nbytes) n = msg->i.nbytes; }
  o->o.offset += n; _IO_SET_READ_NBYTES(ctp, n);
  return _RESMGR_PTR(ctp, o->buf + off, n);
}
static resmgr_connect_funcs_t cf; static resmgr_io_funcs_t iof; static iofunc_attr_t attr;
static iofunc_funcs_t ocb_funcs = { _IOFUNC_NFUNCS, socb_calloc, socb_free };
static iofunc_mount_t mnt = { .funcs = &ocb_funcs };
int main(int argc, char **argv) {
  const char *dir = "/data/quill"; int opt;
  while ((opt = getopt(argc, argv, "d:P:")) != -1) switch (opt) { case 'd': dir = optarg; break; case 'P': prio = atoi(optarg); break; }
  struct sched_param sp = { .sched_priority = prio }; sched_setscheduler(0, SCHED_RR, &sp);
  cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
  char p[512]; snprintf(p, sizeof p, "%s/lm.bin", dir);
  if (qlm_load(&model, p)) { fprintf(stderr, "quillsay: cannot load %s\n", p); return 1; }
  printf("quillsay: language model loaded (%d words, %u word pairs), at RR %d\n", model.nv - 1, model.nb, prio); fflush(stdout);
  dispatch_t *dpp = dispatch_create(); resmgr_attr_t ra; memset(&ra, 0, sizeof ra); ra.nparts_max = 1; ra.msg_max_size = 2048;
  iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof); iof.read = io_read;
  iofunc_attr_init(&attr, S_IFCHR | 0444, NULL, NULL); attr.mount = &mnt;
  if (resmgr_attach(dpp, &ra, "/dev/quill-say", _FTYPE_ANY, 0, &cf, &iof, &attr) == -1) { perror("quillsay: resmgr_attach /dev/quill-say"); return 1; }
  pthread_t th; pthread_create(&th, NULL, reader, NULL);
  dispatch_context_t *ctp = dispatch_context_alloc(dpp);
  for (;;) { ctp = dispatch_block(ctp); dispatch_handler(ctp); }
}
