/* quillctl: the test bench, used from the console.
     quillctl cut K [top|rand] [seed]   disconnect K electrodes at the front end (busiest first, or random)
     quillctl restore                   reconnect all
     quillctl autocut K top|rand SEED P bench: in every sentence, disconnect K electrodes at P/1000 of its length (K=0: off)
     quillctl goto N                    play sentence N next
     quillctl play N                    play sentence N now (the current one stops)
     quillctl guard on|mean|off         the decoder's dead-electrode guard (on: rebuild dead electrodes from live ones; mean: feed them their calibration mean)
     quillctl prio fifo|rr N            the decoder thread's scheduling
     quillctl reset                     zero the decoder's counters
     quillctl stats                     front-end counters
     quillctl show                      the decoder's snapshot (/dev/quill)
     quillctl probe                     try to open /dev/cortex and print the result (run it with on -T net_t)
     quillctl crash | hang              make the decoder kill itself (SIGKILL) or spin forever at the next bin
     quillctl autofault crash|hang|off P bench: the same at P/1000 of every sentence */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sched.h>
#include <devctl.h>
#include "quill.h"
static int dev(const char *p, int flags) { int fd = open(p, flags); if (fd < 0) { fprintf(stderr, "quillctl: open %s: %s\n", p, strerror(errno)); exit(1); } return fd; }
static void dc(int fd, int cmd, void *d, int n) { int e = devctl(fd, cmd, d, n, NULL); if (e != EOK) { fprintf(stderr, "quillctl: devctl: %s\n", strerror(e)); exit(1); } }
int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: quillctl cut|restore|goto|play|guard|prio|reset|stats|show|probe|crash|hang|autofault ...\n"); return 2; }
  const char *c = argv[1];
  if (!strcmp(c, "probe")) {
    int fd = open("/dev/cortex", O_RDONLY);
    if (fd >= 0) { printf("probe: open(\"/dev/cortex\") succeeded\n"); close(fd); return 0; }
    printf("probe: open(\"/dev/cortex\") = -1, errno %d (%s)\n", errno, strerror(errno)); return 1;
  }
  if (!strcmp(c, "show")) { int fd = dev("/dev/quill", O_RDONLY); char b[8192]; int n; while ((n = read(fd, b, sizeof b)) > 0) fwrite(b, 1, n, stdout); return 0; }
  if (!strcmp(c, "crash") || !strcmp(c, "hang")) {
    int fd = dev("/dev/quill", O_RDONLY); int32_t m = !strcmp(c, "crash") ? 1 : 2;
    int e = devctl(fd, DCMD_QUILL_FAULT, &m, sizeof m, NULL);   /* ESRCH: the decoder was already gone before it could reply */
    if (e != EOK && e != ESRCH) { fprintf(stderr, "quillctl: devctl: %s\n", strerror(e)); return 1; } return 0;
  }
  if (!strcmp(c, "guard") || !strcmp(c, "reset") || !strcmp(c, "prio")) {
    int fd = dev("/dev/quill", O_RDONLY);
    if (!strcmp(c, "reset")) dc(fd, DCMD_QUILL_RESET, NULL, 0);
    else if (!strcmp(c, "guard")) { int32_t on = argc > 2 && !strcmp(argv[2], "on") ? 2 : argc > 2 && !strcmp(argv[2], "mean") ? 1 : 0; dc(fd, DCMD_QUILL_GUARD, &on, sizeof on); }
    else { quill_prio_t q = { argc > 2 && !strcmp(argv[2], "rr") ? SCHED_RR : SCHED_FIFO, argc > 3 ? atoi(argv[3]) : 50 }; dc(fd, DCMD_QUILL_PRIO, &q, sizeof q); }
    return 0;
  }
  int fd = dev("/dev/cortex", O_RDONLY);
  if (!strcmp(c, "cut")) { quill_cut_t q = { argc > 2 ? atoi(argv[2]) : 12, !(argc > 3 && !strcmp(argv[3], "rand")), argc > 4 ? atoi(argv[4]) : 1 }; dc(fd, DCMD_CORTEX_CUT, &q, sizeof q); }
  else if (!strcmp(c, "autocut")) { quill_autocut_t q = { argc > 2 ? atoi(argv[2]) : 0, !(argc > 3 && !strcmp(argv[3], "rand")), argc > 4 ? atoi(argv[4]) : 1, argc > 5 ? atoi(argv[5]) : 500 }; dc(fd, DCMD_CORTEX_AUTOCUT, &q, sizeof q); }
  else if (!strcmp(c, "restore")) dc(fd, DCMD_CORTEX_RESTORE, NULL, 0);
  else if (!strcmp(c, "autofault")) { quill_autofault_t q = { argc > 2 && !strcmp(argv[2], "crash") ? 1 : argc > 2 && !strcmp(argv[2], "hang") ? 2 : 0, argc > 3 ? atoi(argv[3]) : 500 }; dc(fd, DCMD_CORTEX_AUTOFAULT, &q, sizeof q); }
  else if (!strcmp(c, "goto")) { int32_t n = argc > 2 ? atoi(argv[2]) : 0; dc(fd, DCMD_CORTEX_GOTO, &n, sizeof n); }
  else if (!strcmp(c, "play")) { int32_t n = argc > 2 ? atoi(argv[2]) : 0; dc(fd, DCMD_CORTEX_PLAY, &n, sizeof n); }
  else if (!strcmp(c, "stats")) { quill_cortex_stats_t s; dc(fd, DCMD_CORTEX_STATS, &s, sizeof s);
    printf("seq %u trial %u/%u readers %u cut %u overruns %u pace %u us\n", s.seq, s.trial, s.ntrials, s.readers, s.ncut, s.overruns, s.pace_us); }
  else { fprintf(stderr, "quillctl: unknown command %s\n", c); return 2; }
  return 0;
}
