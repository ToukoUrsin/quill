/* cortexd: the neural front end, as a QNX resource manager at /dev/cortex.
   It plays real recorded Utah-array activity (participant T5, Willett et al. 2021, CC0) one 10 ms bin per
   tick of a periodic timer, sentence by sentence with rest between, exactly at the pace it was recorded.
   A reader's read() blocks until the next bin exists, so a decoder is paced by the data, as by a headstage.
   devctl() lets the test bench disconnect electrodes (their counts drop to zero from the next bin on).
   Usage: cortexd [-d dir] [-p pace_us] [-g rest_bins] [-P prio] [-o]   (-o: play the playlist once, then rest) */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <sched.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include "quill.h"

#define RING 512
#define MAXW 32
#define MAXT 128
typedef struct { char name[64]; char day[32]; long nb, nb_rec; uint8_t *bins; float norm[2*QUILL_NCH]; } trial_t;
static trial_t T[MAXT]; static int ntr;
static quill_bin_t ring[RING]; static volatile uint32_t cur;          /* newest released seq (0 = none yet) */
static uint8_t cut[QUILL_NCH]; static int ncut; static uint32_t overruns, stalls; static int goto_trial = -1, play_trial = -1;
static quill_autocut_t ac; static uint8_t acut[QUILL_NCH]; static long acut_at = -1;
static quill_autofault_t af; static long afault_at = -1;
static uint32_t pace_us = 10000; static int rest_bins = 150; static int once = 0;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
typedef struct { iofunc_ocb_t o; uint32_t next; } ocb_t;
static struct { int rcvid; ocb_t *ocb; } W[MAXW]; static int nw;
static int nreaders;

static int load(const char *dir) {
  char p[512]; snprintf(p, sizeof p, "%s/playlist.txt", dir);
  FILE *f = fopen(p, "r"); if (!f) { perror(p); return -1; }
  char name[64], day[32];
  while (ntr < MAXT && fscanf(f, "%63s %31s", name, day) == 2) {
    trial_t *t = &T[ntr]; strcpy(t->name, name); strcpy(t->day, day);
    snprintf(p, sizeof p, "%s/sent/%s.u8", dir, name); FILE *g = fopen(p, "rb"); if (!g) { perror(p); continue; }
    fseek(g, 0, SEEK_END); t->nb_rec = t->nb = ftell(g) / QUILL_NCH; rewind(g); t->nb &= ~1L;   /* whole 20 ms pairs */
    t->bins = malloc(t->nb * QUILL_NCH); if (fread(t->bins, 1, t->nb * QUILL_NCH, g) != (size_t)(t->nb * QUILL_NCH)) { fclose(g); continue; } fclose(g);
    snprintf(p, sizeof p, "%s/sent/%s.norm", dir, name); g = fopen(p, "rb");
    if (!g || fread(t->norm, 4, 2*QUILL_NCH, g) != 2*QUILL_NCH) { perror(p); if (g) fclose(g); continue; } fclose(g);
    ntr++;
  }
  fclose(f); return ntr ? 0 : -1;
}
static void reply_bin(int rcvid, ocb_t *o) {          /* called with mu held */
  if (cur - o->next >= RING - 8) { overruns += cur - o->next; o->next = cur; }
  quill_bin_t *b = &ring[o->next % RING]; o->next++;
  MsgReply(rcvid, sizeof *b, b, sizeof *b);
}
static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
  int st = iofunc_read_verify(ctp, msg, ocb, NULL); if (st != EOK) return st;
  if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
  if (msg->i.nbytes < sizeof(quill_bin_t)) return EMSGSIZE;
  ocb_t *o = (ocb_t *)ocb;
  pthread_mutex_lock(&mu);
  if (o->next <= cur && cur) reply_bin(ctp->rcvid, o);
  else if (nw < MAXW) { W[nw].rcvid = ctp->rcvid; W[nw].ocb = o; nw++; }
  else { pthread_mutex_unlock(&mu); return EAGAIN; }
  pthread_mutex_unlock(&mu);
  return _RESMGR_NOREPLY;
}
static int io_unblock(resmgr_context_t *ctp, io_pulse_t *msg, RESMGR_OCB_T *ocb) {
  pthread_mutex_lock(&mu);
  for (int i = 0; i < nw; i++) if (W[i].rcvid == ctp->rcvid) { MsgError(W[i].rcvid, EINTR); W[i] = W[--nw]; break; }
  pthread_mutex_unlock(&mu);
  return _RESMGR_NOREPLY;
}
static IOFUNC_OCB_T *ocb_calloc(resmgr_context_t *ctp, IOFUNC_ATTR_T *attr) {
  ocb_t *o = calloc(1, sizeof *o); if (!o) return NULL;
  pthread_mutex_lock(&mu); o->next = cur + 1; nreaders++; pthread_mutex_unlock(&mu);
  return (IOFUNC_OCB_T *)o;
}
static void ocb_free(IOFUNC_OCB_T *ocb) {
  pthread_mutex_lock(&mu);
  for (int i = 0; i < nw; i++) if (W[i].ocb == (ocb_t *)ocb) { W[i] = W[--nw]; i--; }
  nreaders--; pthread_mutex_unlock(&mu);
  free(ocb);
}
static int cur_trial = 0;
/* the K electrodes to disconnect: the busiest (by the sentence's calibration mean) or K at random */
static void pick(const float *mean, int k, int mode, int seed, uint8_t *sel) {
  int idx[QUILL_NCH]; for (int i = 0; i < QUILL_NCH; i++) idx[i] = i;
  if (mode == 1) { for (int i = 0; i < QUILL_NCH; i++) for (int j = i + 1; j < QUILL_NCH; j++) if (mean[idx[j]] > mean[idx[i]]) { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; } }
  else { srand(seed); for (int i = QUILL_NCH - 1; i > 0; i--) { int j = rand() % (i + 1); int t = idx[i]; idx[i] = idx[j]; idx[j] = t; } }
  memset(sel, 0, QUILL_NCH); for (int i = 0; i < k; i++) sel[idx[i]] = 1;
}
static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
  int st = iofunc_devctl_default(ctp, msg, ocb); if (st != _RESMGR_DEFAULT) return st;
  void *d = _DEVCTL_DATA(msg->i); int nbytes = 0;
  pthread_mutex_lock(&mu);
  switch (msg->i.dcmd) {
  case DCMD_CORTEX_CUT: {
    quill_cut_t c = *(quill_cut_t *)d; if (c.k < 0) c.k = 0; if (c.k > QUILL_NCH) c.k = QUILL_NCH;
    pick(T[cur_trial].norm, c.k, c.mode, c.seed, cut); ncut = c.k;
    printf("cortexd: test bench disconnected %d electrodes (%s)\n", c.k, c.mode == 1 ? "busiest first" : "random");
    break; }
  case DCMD_CORTEX_RESTORE: memset(cut, 0, sizeof cut); ncut = 0; printf("cortexd: all electrodes reconnected\n"); break;
  case DCMD_CORTEX_GOTO: goto_trial = *(int32_t *)d; break;
  case DCMD_CORTEX_PLAY: play_trial = *(int32_t *)d; break;   /* like GOTO, but now: the current sentence stops, a short rest, then this one */
  case DCMD_CORTEX_AUTOCUT: ac = *(quill_autocut_t *)d; if (ac.k < 0) ac.k = 0; if (ac.k > QUILL_NCH) ac.k = QUILL_NCH;
    printf("cortexd: bench mode: %d electrodes (%s) disconnected at %d/1000 of every sentence\n", ac.k, ac.mode == 1 ? "busiest first" : "random", ac.permille); break;
  case DCMD_CORTEX_SEEK: {     /* a restarted reader picks up where its checkpoint ends: nothing recorded is lost */
    uint32_t s = *(uint32_t *)d; ocb_t *o = (ocb_t *)ocb;
    if ((int32_t)(s - (cur + 1)) > 0 || cur + 1 - s >= RING - 8) { pthread_mutex_unlock(&mu); return ERANGE; }
    o->next = s; break; }
  case DCMD_CORTEX_AUTOFAULT: af = *(quill_autofault_t *)d;
    printf("cortexd: bench mode: the decoder %s at %d/1000 of every sentence\n", af.mode == 1 ? "crashes" : af.mode == 2 ? "hangs" : "runs normally", af.permille); break;
  case DCMD_CORTEX_STATS: {
    quill_cortex_stats_t *s = d; memset(s, 0, sizeof *s);
    s->seq = cur; s->trial = cur_trial; s->ntrials = ntr; s->readers = nreaders; s->ncut = ncut; s->overruns = overruns; s->pace_us = pace_us;
    nbytes = sizeof *s; break; }
  default: pthread_mutex_unlock(&mu); return ENOSYS;
  }
  pthread_mutex_unlock(&mu);
  fflush(stdout);
  memset(&msg->o, 0, sizeof msg->o); msg->o.nbytes = nbytes;
  return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + nbytes);
}
static void *ticker(void *a) {
  int prio = (int)(intptr_t)a;
  struct sched_param sp = { .sched_priority = prio }; pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
  int chid = ChannelCreate(0), coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
  struct sigevent ev; SIGEV_PULSE_INIT(&ev, coid, prio, 1, 0);
  timer_t tm; timer_create(CLOCK_MONOTONIC, &ev, &tm);
  struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
  struct itimerspec it; it.it_interval.tv_sec = 0; it.it_interval.tv_nsec = pace_us * 1000L;
  it.it_value = now; it.it_value.tv_nsec += pace_us * 1000L; if (it.it_value.tv_nsec >= 1000000000) { it.it_value.tv_sec++; it.it_value.tv_nsec -= 1000000000; }
  timer_settime(tm, TIMER_ABSTIME, &it, NULL);
  int64_t t0ns = (int64_t)it.it_value.tv_sec * 1000000000LL + it.it_value.tv_nsec; uint32_t s0 = cur + 1;
  int tr = 0; long pos = -rest_bins; int played = 0;  /* pos < 0: resting before trial tr */
  struct _pulse pl;
  for (;;) {
    MsgReceivePulse(chid, &pl, sizeof pl, NULL);
    pthread_mutex_lock(&mu);
    /* An amplifier keeps sampling while we are not running: if ticks were missed (a timer overrun, the
       hypervisor pausing the guest), release every bin that is already due, each stamped with how late it is.
       A gap longer than half a second is treated as a pause and the schedule restarts from now. */
    struct timespec tn; clock_gettime(CLOCK_MONOTONIC, &tn); int64_t nowns = (int64_t)tn.tv_sec * 1000000000LL + tn.tv_nsec;
    int64_t pace_ns = (int64_t)pace_us * 1000LL;
    uint32_t last = s0 + (uint32_t)((nowns - t0ns) / pace_ns);
    if ((int32_t)(last - cur) > 50) {
      printf("cortexd: %ld ms gap in the tick, schedule restarted\n", (long)((int64_t)(last - cur) * pace_us / 1000)); fflush(stdout);
      t0ns = nowns; s0 = cur + 1; last = s0; stalls++; }
    while ((int32_t)(last - cur) > 0) {
    if (play_trial >= 0 && play_trial < ntr) { tr = play_trial; play_trial = -1; pos = -10; played = 0; }
    uint32_t s = cur + 1; quill_bin_t *b = &ring[s % RING];
    b->seq = s; b->pace_us = pace_us; b->ncut = ncut; b->flags = 0;
    if (pos < 0 || (once && played)) { b->flags = QB_REST; b->trial = tr; memset(b->ch, 0, QUILL_NCH); if (pos < 0) pos++; }
    else {
      trial_t *t = &T[tr]; b->trial = tr; cur_trial = tr;
      if (pos == 0) { acut_at = -1; if (ac.k > 0) { pick(t->norm, ac.k, ac.mode, ac.seed, acut); acut_at = (long)(t->nb_rec * (ac.permille / 1000.0)); }
                      afault_at = af.mode ? (long)(t->nb_rec * (af.permille / 1000.0)) : -1; }
      memcpy(b->ch, t->bins + pos * QUILL_NCH, QUILL_NCH);
      for (int c = 0; c < QUILL_NCH; c++) if (cut[c] || (acut_at >= 0 && pos >= acut_at && acut[c])) b->ch[c] = 0;
      b->ncut = ncut + (acut_at >= 0 && pos >= acut_at ? ac.k : 0);
      if (pos == 0) b->flags |= QB_START;
      if (pos == t->nb - 1) b->flags |= QB_END;
      if (pos == afault_at) b->flags |= af.mode == 2 ? QB_HANG : QB_CRASH;
      if (++pos >= t->nb) {
        pos = -rest_bins;
        if (goto_trial >= 0 && goto_trial < ntr) { tr = goto_trial; goto_trial = -1; }
        else { tr = (tr + 1) % ntr; if (once && tr == 0) played = 1; }
      }
    }
    if (pos < 0 && goto_trial >= 0 && goto_trial < ntr) { tr = goto_trial; goto_trial = -1; }
    b->t_rel = ClockCycles();
    { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t late = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec - (t0ns + (int64_t)(s - s0) * pace_ns);
      b->lag_us = late > 0 ? (uint32_t)(late / 1000) : 0; }
    cur = s;
    }
    for (int i = 0; i < nw; ) { if (W[i].ocb->next <= cur) { reply_bin(W[i].rcvid, W[i].ocb); W[i] = W[--nw]; } else i++; }
    pthread_mutex_unlock(&mu);
  }
  return NULL;
}
static resmgr_connect_funcs_t cf; static resmgr_io_funcs_t iof; static iofunc_attr_t attr;
static iofunc_funcs_t ocb_funcs = { _IOFUNC_NFUNCS, ocb_calloc, ocb_free };
static iofunc_mount_t mnt = { .funcs = &ocb_funcs };
int main(int argc, char **argv) {
  const char *dir = "/data/quill"; int prio = 60, opt;
  while ((opt = getopt(argc, argv, "d:p:g:P:o")) != -1) switch (opt) {
    case 'd': dir = optarg; break; case 'p': pace_us = atoi(optarg); break; case 'g': rest_bins = atoi(optarg); break;
    case 'P': prio = atoi(optarg); break; case 'o': once = 1; break; }
  if (load(dir)) { fprintf(stderr, "cortexd: no recordings in %s\n", dir); return 1; }
  dispatch_t *dpp = dispatch_create(); resmgr_attr_t ra; memset(&ra, 0, sizeof ra); ra.nparts_max = 1; ra.msg_max_size = 2048;
  iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
  iof.read = io_read; iof.devctl = io_devctl; iof.unblock = io_unblock;
  iofunc_attr_init(&attr, S_IFCHR | 0444, NULL, NULL); attr.mount = &mnt;
  if (resmgr_attach(dpp, &ra, "/dev/cortex", _FTYPE_ANY, 0, &cf, &iof, &attr) == -1) { perror("cortexd: resmgr_attach /dev/cortex"); return 1; }
  long tot = 0; for (int i = 0; i < ntr; i++) tot += T[i].nb;
  printf("cortexd: /dev/cortex up, %d sentences, %.1f s of recorded activity, one bin every %u us\n", ntr, tot * pace_us / 1e6, pace_us); fflush(stdout);
  pthread_t th; pthread_attr_t pa; pthread_attr_init(&pa);
  pthread_create(&th, &pa, ticker, (void *)(intptr_t)prio);
  dispatch_context_t *ctp = dispatch_context_alloc(dpp);
  for (;;) { ctp = dispatch_block(ctp); dispatch_handler(ctp); }
}
