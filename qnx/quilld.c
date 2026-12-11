/* quilld: the decoder. Reads 10 ms bins from /dev/cortex (blocking), runs one 20 ms step of the
   handwriting network per pair of bins under SCHED_FIFO, and keeps every step's latency from the moment
   the bin's nominal 10 ms tick. A step that finishes more than two bin periods (20 ms at the recorded
   pace) after its tick is late: by then the next step's input is already waiting.
   It serves what it has written, and its counters, as JSON at /dev/quill (read-only, for the display).
   Usage: quilld [-d dir] [-P prio] [-G] (-G: start with the dead-electrode guard off) */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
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
static struct { char text[160]; char truth[160]; int trial; long late; long steps; uint32_t worst_us; long dead_events; int ncut; } H[HIST]; static int nh;
static long steps, late, late_trial, steps_trial; static uint32_t worst_us, worst_trial; static double sum_us;
static uint32_t lat_hist[64];    /* 0.5 ms buckets */
static uint32_t trial_seq0; static int guard_on = 1, ncut, ndead; static long dead_events_total; static uint32_t seq;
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
static void emit(const char *out, int n) {   /* mu held */
  for (int i = 0; i < n && tlen < (int)sizeof text - 1; i++) text[tlen++] = out[i];
  text[tlen] = 0;
}
static void finish_trial(void) {             /* mu held */
  if (cur_trial < 0) return;
  memmove(&H[1], &H[0], sizeof H[0] * (HIST - 1)); if (nh < HIST) nh++;
  strncpy(H[0].text, text, sizeof H[0].text - 1); H[0].text[sizeof H[0].text - 1] = 0;
  strcpy(H[0].truth, M[cur_trial].truth); H[0].trial = cur_trial; H[0].late = late_trial; H[0].steps = steps_trial;
  H[0].worst_us = worst_trial; H[0].dead_events = st.dead_events; H[0].ncut = ncut;
  printf("QUILL trial=%d name=%s steps=%ld late=%ld worst_us=%u guard=%d cut=%d dead_events=%ld text=%s\n",
         cur_trial, M[cur_trial].name, steps_trial, late_trial, worst_trial, st.guard, ncut, st.dead_events, text);
  fflush(stdout); dead_events_total += st.dead_events; st.dead_events = 0;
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
static void *decoder(void *a) {
  int prio = (int)(intptr_t)a;
  struct sched_param sp = { .sched_priority = prio }; pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
  int fd = open("/dev/cortex", O_RDONLY);
  if (fd < 0) { perror("quilld: open /dev/cortex"); exit(1); }
  quill_bin_t A, B; int have = 0; char out[64]; int flushing = 0;
  for (;;) {
    quill_bin_t *x = have ? &B : &A;
    if (read(fd, x, sizeof *x) != sizeof *x) { perror("quilld: read /dev/cortex"); exit(1); }
    if (x->flags & QB_START) {               /* a new sentence: align pairs to its first bin */
      if (have) { have = 0; A = B; x = &A; }
      pthread_mutex_lock(&mu);
      if (flushing && writing) { while (qc_flush(&st, out) >= 0) ; finish_trial(); }
      flushing = 0;
      if (x->trial == 0) { steps = late = late_dec = 0; worst_us = worst_lag = 0; sum_us = 0; memset(lat_hist, 0, sizeof lat_hist); dead_events_total = 0; }  /* counters cover one pass of the playlist */
      cur_trial = x->trial; trial_seq0 = x->seq; tlen = 0; text[0] = 0; writing = 1; late_trial = steps_trial = 0; worst_trial = 0;
      model.Wd = dW[M[cur_trial].d]; model.bd = dB[M[cur_trial].d];
      qc_begin(&st, &model, M[cur_trial].norm, guard_on);
      pthread_mutex_unlock(&mu);
    }
    if (!have) { have = 1; continue; }
    have = 0;
    pthread_mutex_lock(&mu);
    seq = B.seq; ncut = B.ncut; deadline_us = 2 * B.pace_us;
    if (writing && !flushing && !(A.flags & QB_REST)) {
      int n = qc_push(&st, A.ch, B.ch, out); emit(out, n); ndead = st.ndead;
      if (B.flags & QB_END || A.flags & QB_END) { qc_end(&st); flushing = 1; }
      account(B.t_rel, B.lag_us);
    } else if (writing && flushing) {
      int n = qc_flush(&st, out);
      if (n > 0) emit(out, n);
      account(B.t_rel, B.lag_us);
      if (n < 0) { finish_trial(); writing = 0; flushing = 0; }
    }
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
  n += snprintf(p + n, cap - n, ",\"steps\":%ld,\"late\":%ld,\"worst_us\":%u,\"mean_us\":%.0f,\"deadline_us\":%u,\"worst_lag_us\":%u,\"late_decode_only\":%ld,\"guard\":%d,\"cut\":%d,\"dead\":%d,\"dead_events\":%ld,\"trial_late\":%ld,\"trial_worst_us\":%u,\"hist\":[",
    steps, late, worst_us, steps ? sum_us / steps : 0.0, deadline_us, worst_lag, late_dec, guard_on, ncut, ndead, dead_events_total + st.dead_events, late_trial, worst_trial);
  for (int i = 0; i < 64; i++) n += snprintf(p + n, cap - n, "%s%u", i ? "," : "", lat_hist[i]);
  n += snprintf(p + n, cap - n, "],\"dead_ch\":[");
  int first = 1; for (int c = 0; c < QUILL_NCH; c++) if (writing && st.dead[c]) { n += snprintf(p + n, cap - n, "%s%d", first ? "" : ",", c); first = 0; }
  n += snprintf(p + n, cap - n, "],\"policy\":\"%s\",\"prio\":%d,\"done\":[", dec_policy == SCHED_FIFO ? "FIFO" : "RR", dec_prio);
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
  pthread_mutex_lock(&mu);
  switch (msg->i.dcmd) {
  case DCMD_QUILL_GUARD: guard_on = *(int32_t *)_DEVCTL_DATA(msg->i) ? 1 : 0; st.guard = guard_on;
    printf("quilld: dead-electrode guard %s\n", guard_on ? "on" : "off"); break;
  case DCMD_QUILL_PRIO: { quill_prio_t *q = _DEVCTL_DATA(msg->i); struct sched_param sp = { .sched_priority = q->prio };
    if (pthread_setschedparam(dec_th, q->policy, &sp) == EOK) { dec_policy = q->policy; dec_prio = q->prio;
      printf("quilld: decoder now %s %d\n", q->policy == SCHED_FIFO ? "FIFO" : "RR", q->prio); }
    break; }
  case DCMD_QUILL_RESET: steps = late = late_dec = 0; worst_us = worst_lag = 0; sum_us = 0; memset(lat_hist, 0, sizeof lat_hist); nh = 0; break;
  default: pthread_mutex_unlock(&mu); return ENOSYS;
  }
  pthread_mutex_unlock(&mu); fflush(stdout);
  memset(&msg->o, 0, sizeof msg->o);
  return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o);
}
static resmgr_connect_funcs_t cf; static resmgr_io_funcs_t iof; static iofunc_attr_t attr;
static iofunc_funcs_t ocb_funcs = { _IOFUNC_NFUNCS, qocb_calloc, qocb_free };
static iofunc_mount_t mnt = { .funcs = &ocb_funcs };
int main(int argc, char **argv) {
  const char *dir = "/data/quill"; int prio = 50, opt;
  while ((opt = getopt(argc, argv, "d:P:G")) != -1) switch (opt) {
    case 'd': dir = optarg; break; case 'P': prio = atoi(optarg); break; case 'G': guard_on = 0; break; }
  cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
  char b[512], d0[512]; snprintf(b, sizeof b, "%s/base.f32", dir);
  if (load(dir)) { fprintf(stderr, "quilld: nothing to decode in %s\n", dir); return 1; }
  snprintf(d0, sizeof d0, "%s/days/%s.f32", dir, dname[0]);
  if (qc_load(&model, b, d0)) { fprintf(stderr, "quilld: cannot load the network from %s\n", b); return 1; }
  if (mlockall(MCL_CURRENT | MCL_FUTURE)) perror("quilld: mlockall");
  dispatch_t *dpp = dispatch_create(); resmgr_attr_t ra; memset(&ra, 0, sizeof ra); ra.nparts_max = 1; ra.msg_max_size = 2048;
  iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof); iof.read = io_read; iof.devctl = io_devctl;
  iofunc_attr_init(&attr, S_IFCHR | 0444, NULL, NULL); attr.mount = &mnt;
  if (resmgr_attach(dpp, &ra, "/dev/quill", _FTYPE_ANY, 0, &cf, &iof, &attr) == -1) { perror("quilld: resmgr_attach /dev/quill"); return 1; }
  printf("quilld: network loaded (%d sessions, %d sentences), guard %s, decoding at FIFO %d\n", nd, nt, guard_on ? "on" : "off", prio); fflush(stdout);
  dec_prio = prio; pthread_create(&dec_th, NULL, decoder, (void *)(intptr_t)prio);
  struct sched_param sp = { .sched_priority = 10 }; pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
  dispatch_context_t *ctp = dispatch_context_alloc(dpp);
  for (;;) { ctp = dispatch_block(ctp); dispatch_handler(ctp); }
}
