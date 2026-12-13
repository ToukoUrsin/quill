/* quilld: the decoder. Reads 10 ms bins from /dev/cortex (blocking), runs one 20 ms step of the
   handwriting network per pair of bins under SCHED_FIFO, and keeps every step's latency from the moment
   the bin's nominal 10 ms tick. A step that finishes more than two bin periods (20 ms at the recorded
   pace) after its tick is late: by then the next step's input is already waiting.
   It serves what it has written, and its counters, as JSON at /dev/quill (read-only, for the display).
   Crash and hang recovery: after every step the decoder's whole state (network state, text, counters) is
   copied into a shared-memory checkpoint. A warm standby waits beside the decoder: a second decoder process
   that has already mapped the network (in shared memory) and locked its memory, and is blocked on a robust,
   process-shared mutex the running decoder holds. When the decoder process dies, the kernel hands that mutex
   to the standby (EOWNERDEAD) at once, without waiting for the supervisor (the first quilld process, which
   only waits and forks a new standby). The standby restores the
   checkpoint and asks cortexd to deliver bins from the one after it (cortexd keeps the last 5 s), so it
   decodes exactly what the old one would have. A watchdog thread above the decoder's priority kills the
   process if a step stops moving for 2 checks 1 ms apart (-S; a step takes 2.5 ms on average and its deadline is
   20 ms, so the standby can still redo it in time), or if the decoder makes no step for 50 ms (-W). A hang becomes a crash.
   For the language model, each letter's 31 log-probabilities go to the shared memory /quill-lp, which quillsay may only read.
   Usage: quilld [-d dir] [-P prio] [-G] [-W ms] [-S ms] (-G: start with the dead-electrode guard off) */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <semaphore.h>
#include <stdarg.h>
#include "quill.h"
#include "../src/quill_core.h"

#define MAXT 128
#define MAXD 16
#define HIST 12
typedef struct { char name[64]; char day[32]; int d; float norm[2*QUILL_NCH]; char truth[160]; } meta_t;
static meta_t M[MAXT]; static int nt;
static char dname[MAXD][32]; static float *dW[MAXD], *dB[MAXD]; static int nd;
static qc_model model; static qc_state st;

/* shared with the /dev/quill thread */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static char text[256]; static int tlen; static int cur_trial = -1; static int writing;
typedef struct { char text[160]; char truth[160]; int trial; long late; long steps; uint32_t worst_us; long dead_events; int ncut; } hist_t;
static hist_t H[HIST]; static int nh;
static long steps, late, late_trial, steps_trial; static uint32_t worst_us, worst_trial; static double sum_us;
static uint32_t lat_hist[64];    /* 0.5 ms buckets */
static uint32_t trial_seq0; static int guard_on = 2, ncut, ncut_trial, ndead;   /* ncut_trial: most electrodes cut at once in this sentence */ static long dead_events_total; static uint32_t seq;
static uint64_t cps; static pthread_t dec_th; static int dec_policy = SCHED_FIFO, dec_prio;

static int load(const char *dir) {
  char p[512]; snprintf(p, sizeof p, "%s/playlist.txt", dir);
  FILE *f = fopen(p, "r"); if (!f) { perror(p); return -1; }
  char name[64], day[32];
  while (nt < MAXT && fscanf(f, "%63s %31s", name, day) == 2) {
    meta_t *m = &M[nt]; strcpy(m->name, name); strcpy(m->day, day);
    snprintf(p, sizeof p, "%s/sent/%s.norm", dir, name); FILE *g = fopen(p, "rb");
    if (!g || fread(m->norm, 4, 2*QUILL_NCH, g) != 2*QUILL_NCH) { perror(p); if (g) fclose(g); continue; } fclose(g);
    snprintf(p, sizeof p, "%s/sent/%s.txt", dir, name); g = fopen(p, "r");
    if (g) { if (!fgets(m->truth, sizeof m->truth, g)) m->truth[0] = 0; m->truth[strcspn(m->truth, "\n")] = 0; fclose(g); }
    int d; for (d = 0; d < nd; d++) if (!strcmp(dname[d], day)) break;
    if (d == nd && nd < MAXD) {
      snprintf(p, sizeof p, "%s/days/%s.f32", dir, day); g = fopen(p, "rb"); if (!g) { perror(p); continue; }
      dW[nd] = malloc(QC_NI*QC_NI*4); dB[nd] = malloc(QC_NI*4);
      if (fread(dW[nd], 4, QC_NI*QC_NI, g) != QC_NI*QC_NI || fread(dB[nd], 4, QC_NI, g) != QC_NI) { fclose(g); continue; }
      fclose(g); strcpy(dname[nd], day); nd++;
    }
    m->d = d; nt++;
  }
  fclose(f); return nt ? 0 : -1;
}
/* Console lines from the decoder thread go through a ring that a thread just above the load prints. A console that
   cannot keep up (a full serial buffer) then delays the log, never a step. */
#define LOGN 64
static char logq[LOGN][240]; static volatile unsigned log_w, log_r; static sem_t log_sem;
static void qlog(const char *fmt, ...) {                     /* decoder thread only; never blocks */
  unsigned w = log_w;
  if (w - __atomic_load_n(&log_r, __ATOMIC_ACQUIRE) >= LOGN) return;   /* the console is that far behind: drop the line */
  va_list ap; va_start(ap, fmt); vsnprintf(logq[w % LOGN], sizeof logq[0], fmt, ap); va_end(ap);
  __atomic_store_n(&log_w, w + 1, __ATOMIC_RELEASE); sem_post(&log_sem);
}
static void *logger(void *a) {
  struct sched_param sp = { .sched_priority = 11 }; pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
  for (;;) {
    while (sem_wait(&log_sem) < 0 && errno == EINTR) ;
    unsigned r = log_r;
    if (r == __atomic_load_n(&log_w, __ATOMIC_ACQUIRE)) continue;
    fputs(logq[r % LOGN], stdout); fflush(stdout);
    __atomic_store_n(&log_r, r + 1, __ATOMIC_RELEASE);
  }
  return NULL;
}
/* The rebuild of dead electrodes (guard 2): when the dead set changes, the decoder hands the input moments to this
   thread, below it in priority (FIFO 30), which solves the regression (about 1-2 ms of CPU) while the decoder keeps its
   20 ms pace. The weights are due 5 steps (100 ms) after the change; if they are not there by then, the decoder
   solves them itself (counted as fix_inline). Either way the same weights take effect at the same step. */
static pthread_mutex_t fix_mu = PTHREAD_MUTEX_INITIALIZER; static sem_t fix_sem;   /* QNX mutexes inherit priority */
static struct { float S[QC_NTRI]; float cnt; uint8_t mask[QC_NI]; long step; int trial; } fix_in;
static qc_fix fix_out; static long fix_out_step = -1; static int fix_out_trial = -1; static uint32_t fix_out_us;
static void *fixer(void *a) {
  struct sched_param sp = { .sched_priority = 30 }; pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
  static double work[QC_NI][QC_NI]; static float S[QC_NTRI]; static qc_fix res; uint8_t mask[QC_NI];
  for (;;) {
    while (sem_wait(&fix_sem) < 0 && errno == EINTR) ;
    pthread_mutex_lock(&fix_mu);
    memcpy(S, fix_in.S, sizeof S); float cnt = fix_in.cnt; memcpy(mask, fix_in.mask, sizeof mask); long step = fix_in.step; int trial = fix_in.trial;
    pthread_mutex_unlock(&fix_mu);
    uint64_t t0 = ClockCycles();
    qc_fix_solve(S, cnt, mask, step, &res, work);
    uint32_t us = (uint32_t)((ClockCycles() - t0) * 1000000ULL / cps);
    pthread_mutex_lock(&fix_mu);
    if (fix_in.step == step && fix_in.trial == trial) { fix_out = res; fix_out_step = step; fix_out_trial = trial; fix_out_us = us; }
    pthread_mutex_unlock(&fix_mu);
  }
  return NULL;
}
static void fix_request(void) {              /* decoder thread, mu held: hand the moments to the fixer */
  pthread_mutex_lock(&fix_mu);
  memcpy(fix_in.S, st.S, sizeof fix_in.S); fix_in.cnt = st.cnt; memcpy(fix_in.mask, st.req_mask, QC_NI); fix_in.step = st.req_step; fix_in.trial = cur_trial;
  pthread_mutex_unlock(&fix_mu);
  sem_post(&fix_sem); st.req_new = 0;
}
static void fix_collect(void) {              /* decoder thread, mu held: take the fixer's weights if they are for this request */
  if (!st.req_pending || st.fix_ready) return;
  pthread_mutex_lock(&fix_mu);
  if (fix_out_trial == cur_trial && fix_out_step == st.req_step) { st.fix = fix_out; st.fix_ready = 1; }
  uint32_t us = fix_out_us;
  pthread_mutex_unlock(&fix_mu);
  /* the dead set can flicker by one quiet electrode; one console line per sentence and then at most one every 2 s */
  static int log_trial = -1; static long log_step;
  if (st.fix_ready && st.fix.nd && (log_trial != cur_trial || st.req_step - log_step >= 100)) {
    log_trial = cur_trial; log_step = st.req_step;
    qlog("quilld: rebuild: %d dead electrode%s, rebuilt from the %d live ones; weights solved in %.1f ms by the rebuild thread (FIFO 30), in use 100 ms after the change\n",
         st.fix.nd, st.fix.nd == 1 ? "" : "s", QC_NI - st.fix.nd, us / 1000.0);
  }
}
static quill_lp_t *lpm;   /* the letters' probabilities, for the language model (another process, far below the decoder) */
static void emit(const char *out, int n) {   /* mu held */
  for (int i = 0; i < n && tlen < (int)sizeof text - 1; i++) {
    if (lpm && tlen < QLP_MAX) memcpy(lpm->lp[tlen], st.lp[(st.nemit - n + i) % QC_LPN], sizeof lpm->lp[0]);
    text[tlen++] = out[i];
  }
  text[tlen] = 0;
  if (lpm) __atomic_store_n(&lpm->n, tlen, __ATOMIC_RELEASE);
}
static void lp_open(void) {                  /* created by the supervisor; every decoder maps it */
  int fd = shm_open("/quill-lp", O_RDWR | O_CREAT, 0644);
  if (fd >= 0) fchmod(fd, 0644);             /* readable by quillsay's user, writable only by ours */
  if (fd < 0 || ftruncate(fd, sizeof(quill_lp_t)) || (lpm = mmap(NULL, sizeof(quill_lp_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED) {
    perror("quilld: /quill-lp"); lpm = NULL;
  } else if (lpm->magic != QLP_MAGIC) { memset(lpm, 0, sizeof *lpm); lpm->magic = QLP_MAGIC; lpm->trial = -1; }
  if (fd >= 0) close(fd);
}
static void finish_trial(void) {             /* mu held */
  if (cur_trial < 0) return;
  memmove(&H[1], &H[0], sizeof H[0] * (HIST - 1)); if (nh < HIST) nh++;
  strncpy(H[0].text, text, sizeof H[0].text - 1); H[0].text[sizeof H[0].text - 1] = 0;
  strcpy(H[0].truth, M[cur_trial].truth); H[0].trial = cur_trial; H[0].late = late_trial; H[0].steps = steps_trial;
  H[0].worst_us = worst_trial; H[0].dead_events = st.dead_events; H[0].ncut = ncut_trial;
  qlog("QUILL trial=%d name=%s steps=%ld late=%ld worst_us=%u guard=%d cut=%d dead_events=%ld rebuilds=%ld fix_inline=%ld text=%s\n",
       cur_trial, M[cur_trial].name, steps_trial, late_trial, worst_trial, st.guard, ncut_trial, st.dead_events, st.rebuilds, st.fix_inline, text);
  dead_events_total += st.dead_events; st.dead_events = 0; ncut_trial = 0;
  if (lpm) __atomic_store_n(&lpm->done, 1, __ATOMIC_RELEASE);
}
static uint32_t worst_lag; static long late_dec;   /* timer lag alone; steps late even without the lag */
static uint32_t deadline_us = 20000;   /* two bin periods: by then the next step's input is complete */
static void account(uint64_t t_rel, uint32_t lag) {        /* mu held */
  uint64_t now = ClockCycles();
  uint32_t dec = (uint32_t)((now - t_rel) * 1000000ULL / cps);
  uint32_t us = dec + lag;               /* from the bin's nominal 10 ms tick to the step's end */
  if (lag > worst_lag) worst_lag = lag;
  if (dec > deadline_us) late_dec++;
  steps++; steps_trial++; sum_us += us;
  if (us > worst_us) worst_us = us;
  if (us > worst_trial) worst_trial = us;
  if (us > deadline_us) { late++; late_trial++; }
  int b = us / 500; if (b > 63) b = 63; lat_hist[b]++;
}
/* ---- the network in shared memory: loaded from disk once, mapped read-only by every later start ---- */
#define NET_MAGIC 0x514e4554u
typedef struct { uint32_t magic, ready; int nt, nd; meta_t M[MAXT]; char dname[MAXD][32]; size_t base_n; float data[]; } arena_t;
static int net_map(void) {                                   /* a restart: the weights are already there */
  int fd = shm_open("/quill-net", O_RDONLY, 0); if (fd < 0) return -1;
  struct stat sb; if (fstat(fd, &sb)) { close(fd); return -1; }
  arena_t *a = mmap(NULL, sb.st_size, PROT_READ, MAP_SHARED, fd, 0); close(fd);
  if (a == MAP_FAILED) return -1;
  if (a->magic != NET_MAGIC || !a->ready) { munmap(a, sb.st_size); return -1; }
  nt = a->nt; nd = a->nd; memcpy(M, a->M, sizeof M); memcpy(dname, a->dname, sizeof dname);
  const float *p = a->data + a->base_n;
  for (int d = 0; d < nd; d++) { dW[d] = (float *)p; p += QC_NI * QC_NI; dB[d] = (float *)p; p += QC_NI; }
  qc_map(&model, a->data); model.Wd = dW[0]; model.bd = dB[0];
  return 0;
}
static int net_load(const char *dir) {                       /* first start: read the files, then publish them */
  if (load(dir)) return -1;
  char b[512]; snprintf(b, sizeof b, "%s/base.f32", dir);
  struct stat sb; if (stat(b, &sb)) return -1;
  size_t base_n = sb.st_size / 4, tot = sizeof(arena_t) + (base_n + (size_t)nd * (QC_NI * QC_NI + QC_NI)) * 4;
  shm_unlink("/quill-net");
  int fd = shm_open("/quill-net", O_RDWR | O_CREAT, 0600); arena_t *a = MAP_FAILED;
  if (fd >= 0 && !ftruncate(fd, tot)) a = mmap(NULL, tot, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (fd >= 0) close(fd);
  if (a == MAP_FAILED) { perror("quilld: /quill-net"); return -1; }
  FILE *f = fopen(b, "rb"); if (!f || fread(a->data, 4, base_n, f) != base_n) { if (f) fclose(f); return -1; } fclose(f);
  float *p = a->data + base_n;
  for (int d = 0; d < nd; d++) {
    memcpy(p, dW[d], QC_NI * QC_NI * 4); free(dW[d]); dW[d] = p; p += QC_NI * QC_NI;
    memcpy(p, dB[d], QC_NI * 4); free(dB[d]); dB[d] = p; p += QC_NI;
  }
  if (qc_map(&model, a->data) != base_n) { fprintf(stderr, "quilld: %s has an unexpected size\n", b); return -1; }
  model.Wd = dW[0]; model.bd = dB[0];
  a->nt = nt; a->nd = nd; memcpy(a->M, M, sizeof M); memcpy(a->dname, dname, sizeof dname); a->base_n = base_n;
  a->magic = NET_MAGIC; __atomic_store_n(&a->ready, 1, __ATOMIC_RELEASE);
  return 0;
}

/* ---- the checkpoint: two slots in a shared-memory object, the newer one published by gen ---- */
#define CK_MAGIC 0x51434b35u
typedef struct {
  uint32_t seq_done; int cur_trial, writing, flushing; uint32_t trial_seq0; int tlen; char text[256];
  long steps, late, late_trial, steps_trial, late_dec, dead_events_total; uint32_t worst_us, worst_trial, worst_lag;
  double sum_us; uint32_t lat_hist[64]; int guard_on, nh; hist_t H[HIST]; qc_state st;
} ck_slot_t;
typedef struct {
  uint32_t magic; volatile uint32_t gen; ck_slot_t s[2];
  uint32_t fault_seq; int fault_mode; uint64_t fault_cc;   /* the bin a bench fault fired on, and when */
  uint32_t restarts; uint32_t restart_us, ontime_us; long recover_late;
  pthread_mutex_t live; /* robust and process-shared: the active decoder holds it for life. The warm standby blocks on it,
                          and the kernel hands it over (EOWNERDEAD) the moment the holder dies: no wait for waitpid */
  sem_t ready;          /* posted by a new active decoder once it holds live: only then is a standby forked */
  int wd_reason, wd_val; /* why the watchdog killed the last decoder (1: a stuck step, 2: no step), for the next one to log */
} ck_t;
static int wd_ms = 50;          /* no step for this long at FIFO: hung (a step is due every 20 ms) */
static int step_ms = 2;         /* a step that does not move for this many 1 ms checks: stuck, redone by the standby (-S, 0 = off) */
static volatile uint64_t busy_cc; /* when the decoder thread last returned from read(); 0 while it waits for a bin */
static volatile unsigned busy_beat; /* qc_beat at that moment */
static ck_t *ck; static volatile uint32_t progress; static volatile int pending_fault; static uint32_t resume_seq;
static int recovering; static long recover_late0; static uint64_t recover_cc0;
static void ck_save(uint32_t seq_done, int fl) {           /* mu held, decoder thread only */
  if (!ck) return;
  uint32_t g = ck->gen + 1; ck_slot_t *s = &ck->s[g & 1];
  s->seq_done = seq_done; s->cur_trial = cur_trial; s->writing = writing; s->flushing = fl; s->trial_seq0 = trial_seq0;
  s->tlen = tlen; memcpy(s->text, text, sizeof text);
  s->steps = steps; s->late = late; s->late_trial = late_trial; s->steps_trial = steps_trial; s->late_dec = late_dec;
  s->dead_events_total = dead_events_total; s->worst_us = worst_us; s->worst_trial = worst_trial; s->worst_lag = worst_lag;
  s->sum_us = sum_us; memcpy(s->lat_hist, lat_hist, sizeof lat_hist); s->guard_on = guard_on; s->nh = nh; memcpy(s->H, H, sizeof H);
  s->st = st;
  __atomic_store_n(&ck->gen, g, __ATOMIC_RELEASE);
}
static int flushing_ck;
static uint32_t ck_restore(void) {                         /* before the decoder starts; returns the next seq to read, 0 = none */
  if (!ck || ck->magic != CK_MAGIC || !ck->gen) return 0;
  ck_slot_t *s = &ck->s[__atomic_load_n(&ck->gen, __ATOMIC_ACQUIRE) & 1];
  cur_trial = s->cur_trial; writing = s->writing; flushing_ck = s->flushing; trial_seq0 = s->trial_seq0;
  tlen = s->tlen; memcpy(text, s->text, sizeof text);
  steps = s->steps; late = s->late; late_trial = s->late_trial; steps_trial = s->steps_trial; late_dec = s->late_dec;
  dead_events_total = s->dead_events_total; worst_us = s->worst_us; worst_trial = s->worst_trial; worst_lag = s->worst_lag;
  sum_us = s->sum_us; memcpy(lat_hist, s->lat_hist, sizeof lat_hist); guard_on = s->guard_on; nh = s->nh; memcpy(H, s->H, sizeof H);
  st = s->st; st.m = &model;
  if (cur_trial >= 0) { model.Wd = dW[M[cur_trial].d]; model.bd = dB[M[cur_trial].d]; }
  return s->seq_done + 1;
}
static void fault_now(int mode, uint32_t s) {               /* decoder thread, mu not held */
  if (ck) { ck->fault_seq = s; ck->fault_mode = mode; ck->fault_cc = ClockCycles(); }
  if (mode == 1) raise(SIGKILL);
  for (;;) ;                                                 /* mode 2: a hang at real-time priority */
}
static void *watchdog(void *a) {
  struct sched_param sp = { .sched_priority = 55 }; pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
  uint32_t last = progress; uint64_t last_cc = ClockCycles(), last_busy = 0, prev = ClockCycles(); unsigned last_beat = qc_beat; int still = 0, idle = 0;
  for (;;) {
    struct timespec ts = { 0, (step_ms ? 1 : 5) * 1000000L }; nanosleep(&ts, NULL);
    uint64_t now = ClockCycles(), b = busy_cc; unsigned beat = qc_beat;
    /* a step that is computing moves qc_beat thousands of times a millisecond. If this thread, above the decoder,
       wakes step_ms times in a row inside one step and the count has not moved, the step is stuck. A pause of the
       whole CPU (the host taking the vCPU away) stops this thread too, so it does not count as a stuck step. */
    int dt = (int)((now - prev) * 1000 / cps); prev = now;
    /* this thread woke late: the host took the vCPU away, and the decoder could not run either. Start counting again. */
    int stalled = dt > (step_ms ? 1 : 5) + 1;
    if (!b || dec_policy != SCHED_FIFO || !progress || stalled) still = 0;
    else if (b != last_busy) still = beat == busy_beat;     /* a new step that has not moved since read() returned */
    else if (beat == last_beat) still++; else still = 0;
    last_busy = b; last_beat = beat;
    if (progress != last || dec_policy != SCHED_FIFO || !progress) { last = progress; last_cc = now; idle = 0; continue; }   /* armed after this process's first step */
    idle += dt < 5 ? dt : 5;      /* time this thread was awake to see: a thread above both of them (a runaway) does not make the decoder hung */
    int stuck = step_ms && still >= step_ms;
    if (stuck || idle >= wd_ms) {
      if (ck) {                     /* a stall nobody injected: record when it began, so the restart can be timed */
        uint32_t sd = ck->s[ck->gen & 1].seq_done;
        if (!(ck->fault_mode && ck->fault_seq >= sd)) { ck->fault_seq = sd; ck->fault_mode = 3; ck->fault_cc = stuck ? b : last_cc; }
      }
      if (ck) { ck->wd_reason = stuck ? 1 : 2; ck->wd_val = stuck ? still : idle; }   /* the next decoder logs it: printing here could wait on the console */
      raise(SIGKILL);
    }
  }
  return NULL;
}
static void *decoder(void *a) {
  int prio = (int)(intptr_t)a;
  struct sched_param sp = { .sched_priority = prio }; pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
  int fd = open("/dev/cortex", O_RDONLY);
  if (fd < 0) { perror("quilld: open /dev/cortex"); exit(1); }
  quill_bin_t A, B; int have = 0; char out[64]; int flushing = 0;
  uint32_t from = resume_seq;
  if (from) {
    int e = devctl(fd, DCMD_CORTEX_SEEK, &from, sizeof from, NULL);
    pthread_mutex_lock(&mu);
    if (e == EOK) {
      flushing = flushing_ck; recovering = 1; recover_late0 = late; ck->restarts++;
      recover_cc0 = ck->fault_mode && ck->fault_seq >= from - 1 ? ck->fault_cc : 0;
      if (recover_cc0) ck->restart_us = (uint32_t)((ClockCycles() - recover_cc0) * 1000000ULL / cps);
      if (ck->wd_reason == 1) qlog("quilld: watchdog: the step had not moved in %d checks 1 ms apart; it killed the decoder, and the standby redoes the step\n", ck->wd_val);
      else if (ck->wd_reason == 2) qlog("quilld: watchdog: no decoding step for %d ms; it killed the decoder\n", ck->wd_val);
      ck->wd_reason = 0;
      if (recover_cc0) qlog("quilld: standby took over, checkpoint at bin %u restored, %.1f ms after the %s\n", from - 1, ck->restart_us / 1000.0,
                              ck->fault_mode == 1 ? "crash" : ck->fault_mode == 2 ? "hang" : "stall");
      else qlog("quilld: standby took over, checkpoint at bin %u restored\n", from - 1);
    } else {
      qlog("quilld: checkpoint at bin %u is no longer in cortexd's buffer (%s): starting with the next sentence\n", from - 1, strerror(e));
      writing = 0; cur_trial = -1;
    }
    pthread_mutex_unlock(&mu);
  }
  for (;;) {
    quill_bin_t *x = have ? &B : &A;
    busy_cc = 0;
    if (read(fd, x, sizeof *x) != sizeof *x) { perror("quilld: read /dev/cortex"); exit(1); }
    busy_beat = qc_beat; busy_cc = ClockCycles();
    if (pending_fault) fault_now(pending_fault, x->seq);
    if ((x->flags & (QB_CRASH | QB_HANG)) && ck && (int32_t)(x->seq - ck->fault_seq) > 0) fault_now(x->flags & QB_HANG ? 2 : 1, x->seq);
    if (x->flags & QB_START) {               /* a new sentence: align pairs to its first bin */
      if (have) { have = 0; A = B; x = &A; }
      pthread_mutex_lock(&mu);
      if (flushing && writing) { while (qc_flush(&st, out) >= 0) progress++; finish_trial(); }   /* progress: the watchdog sees these steps */
      flushing = 0;
      if (x->trial == 0) { steps = late = late_dec = 0; worst_us = worst_lag = 0; sum_us = 0; memset(lat_hist, 0, sizeof lat_hist); dead_events_total = 0; }  /* counters cover one pass of the playlist */
      cur_trial = x->trial; trial_seq0 = x->seq; tlen = 0; text[0] = 0; writing = 1; late_trial = steps_trial = 0; worst_trial = 0;
      model.Wd = dW[M[cur_trial].d]; model.bd = dB[M[cur_trial].d];
      qc_begin(&st, &model, M[cur_trial].norm, guard_on);
      if (lpm) { __atomic_store_n(&lpm->n, 0, __ATOMIC_RELEASE); lpm->done = 0; lpm->trial = cur_trial; __atomic_store_n(&lpm->seq0, trial_seq0, __ATOMIC_RELEASE); }
      pthread_mutex_unlock(&mu);
    }
    if (!have) { have = 1; continue; }
    have = 0;
    pthread_mutex_lock(&mu);
    seq = B.seq; ncut = B.ncut; if (ncut > ncut_trial) ncut_trial = ncut; deadline_us = 2 * B.pace_us;
    if (writing && !flushing && !(A.flags & QB_REST)) {
      long inl = st.fix_inline;
      fix_collect();
      int n = qc_push(&st, A.ch, B.ch, out); emit(out, n); ndead = st.ndead;
      if (st.req_new) fix_request();
      if (st.fix_inline != inl) qlog("quilld: rebuild: the weights were not ready at step %ld; the decoder solved them itself\n", st.req_step + QC_ILAG);
      if (B.flags & QB_END || A.flags & QB_END) { qc_end(&st); flushing = 1; }
      account(B.t_rel, B.lag_us);
    } else if (writing && flushing) {
      int n = qc_flush(&st, out);
      if (n > 0) emit(out, n);
      account(B.t_rel, B.lag_us);
      if (n < 0) { finish_trial(); writing = 0; flushing = 0; }
    }
    if (recovering) {             /* back on time: the first step that ends within its deadline */
      uint32_t us = (uint32_t)((ClockCycles() - B.t_rel) * 1000000ULL / cps) + B.lag_us;
      if (us <= deadline_us) {
        recovering = 0; ck->recover_late = late - recover_late0;
        ck->ontime_us = recover_cc0 ? (uint32_t)((ClockCycles() - recover_cc0) * 1000000ULL / cps) : 0;
        qlog("QUILL recover n=%u mode=%d restart_us=%u ontime_us=%u late=%ld trial=%d\n", ck->restarts, ck->fault_mode,
             recover_cc0 ? ck->restart_us : 0, ck->ontime_us, ck->recover_late, cur_trial);
      }
    }
    ck_save(B.seq, flushing);
    progress++;
    pthread_mutex_unlock(&mu);
  }
  return NULL;
}
/* /dev/quill: a JSON snapshot, built when a reader opens it */
typedef struct { iofunc_ocb_t o; char *buf; int len; } qocb_t;
static int jstr(char *p, int cap, const char *s) {
  int n = 0; n += snprintf(p + n, cap - n, "\"");
  for (; *s && n < cap - 8; s++) { char c = *s == '>' ? ' ' : *s == '~' ? '.' : *s; if (c == '"' || c == '\\') p[n++] = '\\'; p[n++] = c; }
  n += snprintf(p + n, cap - n, "\""); return n;
}
static int snapshot(char *p, int cap) {
  int n = 0; pthread_mutex_lock(&mu);
  n += snprintf(p + n, cap - n, "{\"seq\":%u,\"seq0\":%u,\"trial\":%d,\"name\":", seq, trial_seq0, cur_trial);
  n += jstr(p + n, cap - n, cur_trial >= 0 ? M[cur_trial].name : "");
  n += snprintf(p + n, cap - n, ",\"writing\":%d,\"text\":", writing); n += jstr(p + n, cap - n, text);
  n += snprintf(p + n, cap - n, ",\"truth\":"); n += jstr(p + n, cap - n, cur_trial >= 0 ? M[cur_trial].truth : "");
  n += snprintf(p + n, cap - n, ",\"steps\":%ld,\"late\":%ld,\"worst_us\":%u,\"mean_us\":%.0f,\"deadline_us\":%u,\"worst_lag_us\":%u,\"late_decode_only\":%ld,\"guard\":%d,\"cut\":%d,\"dead\":%d,\"dead_events\":%ld,\"rebuilt\":%d,\"trial_late\":%ld,\"trial_steps\":%ld,\"trial_worst_us\":%u,\"hist\":[",
    steps, late, worst_us, steps ? sum_us / steps : 0.0, deadline_us, worst_lag, late_dec, guard_on, ncut, ndead, dead_events_total + st.dead_events, st.req_pending ? 0 : st.fix.nd, late_trial, steps_trial, worst_trial);
  for (int i = 0; i < 64; i++) n += snprintf(p + n, cap - n, "%s%u", i ? "," : "", lat_hist[i]);
  n += snprintf(p + n, cap - n, "],\"dead_ch\":[");
  int first = 1; for (int c = 0; c < QUILL_NCH; c++) if (writing && st.dead[c]) { n += snprintf(p + n, cap - n, "%s%d", first ? "" : ",", c); first = 0; }
  n += snprintf(p + n, cap - n, "],\"policy\":\"%s\",\"prio\":%d,\"restarts\":%u,\"restart_us\":%u,\"ontime_us\":%u,\"recover_late\":%ld,\"recovering\":%d,\"fault_mode\":%d,\"done\":[",
    dec_policy == SCHED_FIFO ? "FIFO" : "RR", dec_prio, ck ? ck->restarts : 0, ck ? ck->restart_us : 0, ck ? ck->ontime_us : 0, ck ? ck->recover_late : 0, recovering, ck ? ck->fault_mode : 0);
  for (int i = 0; i < nh; i++) {
    n += snprintf(p + n, cap - n, "%s{\"trial\":%d,\"text\":", i ? "," : "", H[i].trial); n += jstr(p + n, cap - n, H[i].text);
    n += snprintf(p + n, cap - n, ",\"truth\":"); n += jstr(p + n, cap - n, H[i].truth);
    n += snprintf(p + n, cap - n, ",\"steps\":%ld,\"late\":%ld,\"worst_us\":%u,\"cut\":%d,\"dead_events\":%ld}", H[i].steps, H[i].late, H[i].worst_us, H[i].ncut, H[i].dead_events);
  }
  n += snprintf(p + n, cap - n, "]}\n");
  pthread_mutex_unlock(&mu); return n;
}
static IOFUNC_OCB_T *qocb_calloc(resmgr_context_t *ctp, IOFUNC_ATTR_T *attr) {
  qocb_t *o = calloc(1, sizeof *o); if (!o) return NULL;
  o->buf = malloc(8192); o->len = snapshot(o->buf, 8192); return (IOFUNC_OCB_T *)o;
}
static void qocb_free(IOFUNC_OCB_T *ocb) { qocb_t *o = (qocb_t *)ocb; free(o->buf); free(o); }
static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
  int st_ = iofunc_read_verify(ctp, msg, ocb, NULL); if (st_ != EOK) return st_;
  qocb_t *o = (qocb_t *)ocb; long off = o->o.offset; int n = 0;
  if (off < o->len) { n = o->len - off; if (n > (int)msg->i.nbytes) n = msg->i.nbytes; }
  o->o.offset += n; _IO_SET_READ_NBYTES(ctp, n);
  return _RESMGR_PTR(ctp, o->buf + off, n);
}
static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
  int s = iofunc_devctl_default(ctp, msg, ocb); if (s != _RESMGR_DEFAULT) return s;
  char line[96] = "";                       /* printed after mu is released: the console may be slow */
  pthread_mutex_lock(&mu);
  switch (msg->i.dcmd) {
  case DCMD_QUILL_GUARD: { int32_t g = *(int32_t *)_DEVCTL_DATA(msg->i); guard_on = g == 1 ? 1 : g ? 2 : 0; st.guard = guard_on;
    snprintf(line, sizeof line, "quilld: dead-electrode guard %s\n", guard_on == 2 ? "on (rebuild from live electrodes)" : guard_on ? "on (calibration mean only)" : "off"); break; }
  case DCMD_QUILL_PRIO: { quill_prio_t *q = _DEVCTL_DATA(msg->i); struct sched_param sp = { .sched_priority = q->prio };
    if (pthread_setschedparam(dec_th, q->policy, &sp) == EOK) { dec_policy = q->policy; dec_prio = q->prio;
      snprintf(line, sizeof line, "quilld: decoder now %s %d\n", q->policy == SCHED_FIFO ? "FIFO" : "RR", q->prio); }
    break; }
  case DCMD_QUILL_FAULT: pending_fault = *(int32_t *)_DEVCTL_DATA(msg->i) == 2 ? 2 : 1;
    snprintf(line, sizeof line, "quilld: test bench: the decoder will %s at the next bin\n", pending_fault == 2 ? "hang" : "crash (SIGKILL)"); break;
  case DCMD_QUILL_RESET: steps = late = late_dec = 0; worst_us = worst_lag = 0; sum_us = 0; memset(lat_hist, 0, sizeof lat_hist); nh = 0; break;
  default: pthread_mutex_unlock(&mu); return ENOSYS;
  }
  pthread_mutex_unlock(&mu);
  if (line[0]) { fputs(line, stdout); fflush(stdout); }
  memset(&msg->o, 0, sizeof msg->o);
  return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o);
}
static resmgr_connect_funcs_t cf; static resmgr_io_funcs_t iof; static iofunc_attr_t attr;
static iofunc_funcs_t ocb_funcs = { _IOFUNC_NFUNCS, qocb_calloc, qocb_free };
static iofunc_mount_t mnt = { .funcs = &ocb_funcs };
/* The first quilld process stays small and above everything else, and only starts decoder processes:
   when one dies (crash, or killed by its watchdog), it forks the next at once. The new process inherits this
   priority while it maps the network and restores the checkpoint, so a busy system cannot slow the restart;
   then its threads drop to their own priorities. SLM restarts this supervisor if it ever dies. */
static int is_standby;
static void ck_open(void) {
  int sfd = shm_open("/quill-ckpt", O_RDWR | O_CREAT, 0600);
  if (sfd < 0 || ftruncate(sfd, sizeof(ck_t)) || (ck = mmap(NULL, sizeof(ck_t), PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0)) == MAP_FAILED) {
    perror("quilld: checkpoint"); ck = NULL;
  } else if (ck->magic != CK_MAGIC) { memset(ck, 0, sizeof *ck); ck->magic = CK_MAGIC; }
  if (sfd >= 0) close(sfd);
}
/* fork a decoder process; the parent forks at a low priority so the work never delays a running decoder */
static pid_t spawn(int standby, int prio) {
  struct sched_param lo = { .sched_priority = 20 }, hi = { .sched_priority = prio + 6 };   /* 20: above the load, below the decoder */
  if (standby) pthread_setschedparam(pthread_self(), SCHED_RR, &lo);
  pid_t p = fork();
  if (p == 0) { is_standby = standby; return 0; }
  if (standby) pthread_setschedparam(pthread_self(), SCHED_FIFO, &hi);
  if (p < 0) { perror("quilld: fork"); sleep(1); }
  return p;
}
static void supervise(int prio) {
  struct sched_param sp = { .sched_priority = prio + 6 };
  if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp)) return;   /* not allowed: run as one process */
  ck_open(); if (!ck) return;
  pthread_mutexattr_t ma; pthread_mutexattr_init(&ma); pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
  pthread_mutexattr_setrobust(&ma, PTHREAD_MUTEX_ROBUST); pthread_mutex_init(&ck->live, &ma); pthread_mutexattr_destroy(&ma);
  sem_destroy(&ck->ready); sem_init(&ck->ready, 1, 0);
  pid_t active, standby;
  while ((active = spawn(0, prio)) < 0) ;
  if (!active) return;
  while (sem_wait(&ck->ready) < 0 && errno == EINTR) ;   /* the active decoder holds live */
  if (!(standby = spawn(1, prio))) return;
  for (;;) {
    int s; pid_t p = waitpid(-1, &s, 0);
    if (p < 0) { if (errno != EINTR) sleep(1); continue; }
    if (p == active) {
      if (WIFEXITED(s)) exit(WEXITSTATUS(s));             /* a clean exit (bad arguments, missing files) is final */
      if (standby > 0) { active = standby; standby = -1; }   /* the kernel has already woken the standby: it holds live now */
      else { while ((active = spawn(0, prio)) < 0) ; if (!active) return; }
    } else if (p == standby) standby = -1;
    if (standby < 0 && !(standby = spawn(1, prio))) return;
  }
}

int main(int argc, char **argv) {
  const char *dir = "/data/quill"; int prio = 50, opt;
  while ((opt = getopt(argc, argv, "d:P:GW:S:")) != -1) switch (opt) {
    case 'd': dir = optarg; break; case 'P': prio = atoi(optarg); break; case 'G': guard_on = 0; break; case 'W': wd_ms = atoi(optarg); break; case 'S': step_ms = atoi(optarg); break; }
  cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
  supervise(prio);
  if (is_standby) { struct sched_param lo = { .sched_priority = 20 }; pthread_setschedparam(pthread_self(), SCHED_RR, &lo); }
  if (net_map() && net_load(dir)) { fprintf(stderr, "quilld: cannot load the network from %s\n", dir); return 1; }
  lp_open();
  if (mlockall(MCL_CURRENT | MCL_FUTURE)) perror("quilld: mlockall");
  if (!ck) ck_open();
  if (ck) {
    if (is_standby) {          /* warm standby: everything is mapped and locked; wait, above the supervisor, to take over */
      struct sched_param up = { .sched_priority = prio + 7 }; pthread_setschedparam(pthread_self(), SCHED_FIFO, &up);
    }
    int e = pthread_mutex_lock(&ck->live);       /* the standby blocks here until the active decoder dies */
    if (e == EOWNERDEAD) pthread_mutex_consistent(&ck->live);
    if (!is_standby) sem_post(&ck->ready);
  }
  dispatch_t *dpp = dispatch_create(); resmgr_attr_t ra; memset(&ra, 0, sizeof ra); ra.nparts_max = 1; ra.msg_max_size = 2048;
  iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof); iof.read = io_read; iof.devctl = io_devctl;
  iofunc_attr_init(&attr, S_IFCHR | 0444, NULL, NULL); attr.mount = &mnt;
  if (resmgr_attach(dpp, &ra, "/dev/quill", _FTYPE_ANY, 0, &cf, &iof, &attr) == -1) { perror("quilld: resmgr_attach /dev/quill"); return 1; }
  resume_seq = ck_restore();
  if (!resume_seq)
    printf("quilld: network loaded (%d sessions, %d sentences), guard %s, decoding at FIFO %d\n", nd, nt, guard_on == 2 ? "on (rebuild)" : guard_on ? "on (mean)" : "off", prio);
  fflush(stdout);
  sem_init(&log_sem, 0, 0); pthread_t lg; pthread_create(&lg, NULL, logger, NULL);
  dec_prio = prio; pthread_create(&dec_th, NULL, decoder, (void *)(intptr_t)prio);
  pthread_t wd; pthread_create(&wd, NULL, watchdog, NULL);
  sem_init(&fix_sem, 0, 0); pthread_t fx; pthread_create(&fx, NULL, fixer, NULL);
  if (resume_seq && st.req_pending && !st.fix_ready) st.req_new = 1;   /* a solve the old decoder asked for: ask again */
  struct sched_param sp = { .sched_priority = 10 }; pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
  dispatch_context_t *ctp = dispatch_context_alloc(dpp);
  for (;;) { ctp = dispatch_block(ctp); dispatch_handler(ctp); }
}
