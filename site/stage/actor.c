// A stand-in program for the site's screenshots. The whole cast is in $CAST,
// one line each: depth|name|user|MB|cpu%|port|command. Each process starts those
// below it, takes its memory, listens on its port, and works its share of a core.
// The first of them is pid 1: it also runs the command it is given, and ends
// with it. syncthing makes the traffic.
#include <arpa/inet.h>
#include <linux/if_packet.h>
#include <math.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct one { int depth, uid, mb, cpu, port; char name[64], cmd[256]; };
static struct one cast[256];

static int wire(const char *name) {
    const int s = socket(AF_PACKET, SOCK_RAW, htons(0x88b5));
    struct sockaddr_ll at = {.sll_family = AF_PACKET, .sll_protocol = htons(0x88b5), .sll_ifindex = if_nametoindex(name)};
    bind(s, (void *)&at, sizeof at);   // bound to what is sent, it also takes it in: nothing is dropped
    return s;
}

static void traffic(void) {
    unsigned char frame[1414] = {255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0, 1, 0x88, 0xb5};
    const int far = wire("far"), near = wire("eth0");
    if (fork()) return;
    for (double t = 0;; t += 0.05) {
        for (int i = 0; i < 60 + 45 * sin(t / 3) + 30 * sin(t * 1.7); i++) send(far, frame, sizeof frame, 0);
        for (int i = 0; i < 9 + 7 * sin(t / 2); i++) send(near, frame, sizeof frame, 0);
        usleep(50000);
    }
}

int main(int argc, char **argv0) {
    char *text = strdup(getenv("CAST")), *save = 0;
    const char *dir = getenv("BIN");
    int n = 0, me = atoi(getenv("ME") ? getenv("ME") : "0");
    for (char *l = strtok_r(text, "\n", &save); l && n < 256; l = strtok_r(0, "\n", &save))
        if (sscanf(l, "%d|%63[^|]|%d|%d|%d|%d|%255[^\n]", &cast[n].depth, cast[n].name, &cast[n].uid, &cast[n].mb, &cast[n].cpu, &cast[n].port, cast[n].cmd) == 7) n++;
    const int depth = cast[me].depth;
    if (me == 0 && argc > 1) traffic();
    if (cast[me].uid) { setgid(cast[me].uid); setuid(cast[me].uid); }
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    for (int i = me + 1; i < n && cast[i].depth > depth; i++) {
        if (cast[i].depth != depth + 1) continue;
        if (fork() == 0) {
            char path[512], who[16], *argv[40], *s2 = 0; int a = 0;
            snprintf(path, sizeof path, "%s/%s", dir, cast[i].name);
            snprintf(who, sizeof who, "%d", i);
            setenv("ME", who, 1);
            for (char *w = strtok_r(cast[i].cmd, " ", &s2); w && a < 39; w = strtok_r(0, " ", &s2)) argv[a++] = w;
            argv[a] = 0;
            execv(path, argv);
            _exit(1);
        }
    }
    if (me == 0) {
        unsetenv("CAST"); unsetenv("ME"); unsetenv("BIN");
        const pid_t shown = fork();
        if (shown == 0) { execvp(argv0[1], argv0 + 1); _exit(127); }
        for (int how;;) if (wait(&how) == shown) return WIFEXITED(how) ? WEXITSTATUS(how) : 1;
    }
    const struct one my = cast[me];
    if (my.mb) {
        char *p = mmap(0, (size_t)my.mb << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) for (size_t i = 0; i < (size_t)my.mb << 20; i += 4096) p[i] = 1;
    }
    if (my.port) {
        int s = socket(AF_INET, SOCK_STREAM, 0), on = 1;
        struct sockaddr_in at = {.sin_family = AF_INET, .sin_port = htons(my.port), .sin_addr.s_addr = htonl(INADDR_ANY)};
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        if (bind(s, (void *)&at, sizeof at) == 0) listen(s, 8);
    }
    unsigned seed = getpid();
    for (;;) {   // 100 ms turns, a little uneven
        const double share = my.cpu / 100.0 * (0.75 + rand_r(&seed) % 50 / 100.0);
        struct timespec t0, t;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        const double busy = share > 1 ? 0.1 : share * 0.1;
        if (my.cpu) do clock_gettime(CLOCK_MONOTONIC, &t); while ((t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) / 1e9 < busy);
        struct timespec rest = {my.cpu ? 0 : 5, my.cpu ? (long)((0.1 - busy) * 1e9) : 0};
        nanosleep(&rest, 0);
    }
}
