/* hog: competing load.
     hog c                 spin at the shell's priority (10)
     hog m                 stream 32 MB through memcpy forever (evicts the decoder's caches)
     hog r PRIO MS [B P]   a runaway above the decoder: spin at priority PRIO for MS ms of wall time (0: forever).
                           With B and P (microseconds) it runs under SCHED_SPORADIC: at PRIO for at most B of every P,
                           at priority 5 the rest of the time, so it can never take more than that share from the
                           threads below PRIO (the decoder at 50, its watchdog at 55, the supervisor at 56). */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static unsigned long long now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
static void ts(struct timespec *t, long us) { t->tv_sec = us / 1000000; t->tv_nsec = (us % 1000000) * 1000; }
int main(int argc, char **argv) {
  if (argc > 1 && argv[1][0] == 'm') { size_t n = 32u << 20; char *a = malloc(n), *b = malloc(n); memset(a, 1, n); for (;;) { memcpy(b, a, n); memcpy(a, b, n); } }
  if (argc > 1 && argv[1][0] == 'r') {
    int prio = argc > 2 ? atoi(argv[2]) : 58; long ms = argc > 3 ? atol(argv[3]) : 1000;
    long b = argc > 4 ? atol(argv[4]) : 0, p = argc > 5 ? atol(argv[5]) : 20000;
    struct sched_param sp; memset(&sp, 0, sizeof sp); sp.sched_priority = prio; int pol = SCHED_FIFO;
    if (b > 0) { pol = SCHED_SPORADIC; sp.sched_ss_low_priority = 5; sp.sched_ss_max_repl = 8; ts(&sp.sched_ss_repl_period, p); ts(&sp.sched_ss_init_budget, b); }
    int e = pthread_setschedparam(pthread_self(), pol, &sp);
    if (e) { printf("hog: runaway: pthread_setschedparam: %s\n", strerror(e)); return 1; }
    if (b > 0) printf("hog: runaway at SCHED_SPORADIC %d (%ld us of every %ld us, else priority 5) for %ld ms\n", prio, b, p, ms);
    else printf("hog: runaway at SCHED_FIFO %d for %ld ms\n", prio, ms);
    fflush(stdout);
    unsigned long long end = now_ns() + (unsigned long long)ms * 1000000ull; volatile unsigned long x = 0;
    while (!ms || now_ns() < end) x++;
    printf("hog: runaway done\n"); fflush(stdout); return 0;
  }
  volatile unsigned long x = 0; for (;;) x++;
}
