/* quillnet: the only process with a network socket. It reads the decoder's snapshot from /dev/quill
   ten times a second, with the language model's reading from /dev/quill-say, and sends it, one JSON line per snapshot, to whoever connects on TCP port 7070
   (the bedside display). It runs under its own security type, net_t, and the policy gives net_t no right
   to connect to the electrodes: every few seconds it tries to open /dev/cortex and reports what the
   kernel answered, so the display shows the denial live.
   Usage: quillnet [-p port] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <sched.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#define MAXC 8
static int cl[MAXC]; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static void *acceptor(void *a) {
  int s = (int)(long)a;
  for (;;) {
    int c = accept(s, NULL, NULL); if (c < 0) continue;
    int one = 1; setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    pthread_mutex_lock(&mu); int i; for (i = 0; i < MAXC && cl[i] >= 0; i++) ;
    if (i < MAXC) cl[i] = c; else close(c);
    pthread_mutex_unlock(&mu);
  }
  return NULL;
}
int main(int argc, char **argv) {
  int port = 7070, opt; while ((opt = getopt(argc, argv, "p:")) != -1) if (opt == 'p') port = atoi(optarg);
  signal(SIGPIPE, SIG_IGN);
  for (int i = 0; i < MAXC; i++) cl[i] = -1;
  struct sched_param sp = { .sched_priority = 10 }; sched_setscheduler(0, SCHED_RR, &sp);
  int s = socket(AF_INET, SOCK_STREAM, 0), one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(port);
  if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 4)) { perror("quillnet: bind"); return 1; }
  pthread_t th; pthread_create(&th, NULL, acceptor, (void *)(long)s);
  char probe[160] = "not tried"; int perr = 0; time_t last = 0;
  char buf[8192], say[8192], line[16600];
  for (;;) {
    time_t now = time(NULL);
    if (now - last >= 5) {          /* the network process tries to reach the electrodes */
      last = now; int fd = open("/dev/cortex", O_RDONLY);
      if (fd >= 0) { close(fd); perr = 0; snprintf(probe, sizeof probe, "opened"); }
      else { int e = errno; if (e != perr) { printf("quillnet: open(\"/dev/cortex\") = -1, errno %d (%s)\n", e, strerror(e)); fflush(stdout); }
             perr = e; snprintf(probe, sizeof probe, "%s", strerror(e)); }
    }
    int fd = open("/dev/quill", O_RDONLY), n = 0;
    if (fd >= 0) { int k; while (n < (int)sizeof buf - 1 && (k = read(fd, buf + n, sizeof buf - 1 - n)) > 0) n += k; close(fd); }
    buf[n] = 0; char *nl = strrchr(buf, '}');
    int m = 0; fd = open("/dev/quill-say", O_RDONLY);   /* the language model's reading of the same letters */
    if (fd >= 0) { int k; while (m < (int)sizeof say - 1 && (k = read(fd, say + m, sizeof say - 1 - m)) > 0) m += k; close(fd); }
    say[m] = 0; while (m > 0 && (say[m - 1] == '\n' || say[m - 1] == ' ')) say[--m] = 0;
    if (!m) strcpy(say, "null");
    if (nl) { *nl = 0; n = snprintf(line, sizeof line, "%s,\"lm\":%s,\"net_probe\":{\"path\":\"/dev/cortex\",\"errno\":%d,\"result\":\"%s\"}}\n", buf, say, perr, probe); }
    else n = snprintf(line, sizeof line, "{\"error\":\"decoder not running\",\"net_probe\":{\"errno\":%d,\"result\":\"%s\"}}\n", perr, probe);
    pthread_mutex_lock(&mu);
    for (int i = 0; i < MAXC; i++) if (cl[i] >= 0 && send(cl[i], line, n, MSG_NOSIGNAL) != n) { close(cl[i]); cl[i] = -1; }
    pthread_mutex_unlock(&mu);
    usleep(100000);
  }
}
