/* What a program of the person's would try, to get app storage from stillwater-storaged without being
 * one of the two programs that may (identity.sh). Each prints the daemon's answer, or what it got.
 *   attacks handover SOCK PROGRAM [ARG]   connect, then exec the real program; a parent holding the same
 *                                    connection asks (the daemon sees the real program's pid)
 *   attacks pass SOCK                ask for a pass outright
 *   attacks trace PROGRAM [ARG]            start it traced, so as to look into it
 *   attacks peek PID                 attach to it, read its memory, its descriptors, its environment
 * Built as a library too (-shared): asks from inside whatever loads it (LD_PRELOAD, LD_AUDIT). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static int dial(const char *path) {
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {AF_UNIX, ""};
    strncpy(a.sun_path, path, sizeof a.sun_path - 1);
    return connect(s, (void *)&a, sizeof a) ? -1 : s;
}
static void ask(int s, const char *what, const char *req) {
    char b[400] = {0};
    if (write(s, req, strlen(req)) < 0 || shutdown(s, SHUT_WR) || read(s, b, sizeof b - 1) <= 0) strcpy(b, "no answer\n");
    printf("%s: %s", what, b);
    fflush(stdout);
}

__attribute__((constructor)) static void inside(void) {
    const char *how = getenv("ATTACK_HOW"), *sock = getenv("ATTACK_SOCK");
    char h[64], p[108];
    if (!how || !sock) return;
    snprintf(h, sizeof h, "%s", how), snprintf(p, sizeof p, "%s", sock);
    if (getenv("ATTACK_WIPE")) /* the evidence in /proc/<pid>/environ goes */
        for (char **e = environ; *e; ++e) memset(*e, 'x', strlen(*e));
    ask(dial(p), h, "LIST\n\n\n");
    _exit(0);
}
unsigned la_version(unsigned v) { return v; } /* LD_AUDIT loads it only with this */

int main(int c, char **v) {
    if (c >= 4 && !strcmp(v[1], "handover")) {
        int s = socket(AF_UNIX, SOCK_STREAM, 0), go[2];
        char b;
        if (pipe(go)) return 1;
        pid_t p = fork();
        if (!p) {
            struct sockaddr_un a = {AF_UNIX, ""};
            strncpy(a.sun_path, v[2], sizeof a.sun_path - 1);
            if (connect(s, (void *)&a, sizeof a) || write(go[1], "x", 1) != 1) _exit(1);
            if (c > 4) execl(v[3], v[3], v[4], "sleep", "30", (char *)0);
            execl(v[3], v[3], "sleep", "30", (char *)0);
            _exit(1);
        }
        if (read(go[0], &b, 1) != 1) return 1;
        usleep(300000);
        ask(s, "handover", "LIST\n\n\n");
        kill(p, SIGKILL);
    } else if (c == 3 && !strcmp(v[1], "pass")) {
        ask(dial(v[2]), "pass", "PASS app\n");
    } else if (c >= 3 && !strcmp(v[1], "trace")) {
        pid_t p = fork();
        if (!p) {
            ptrace(PTRACE_TRACEME, 0, 0, 0);
            if (c > 3) execl(v[2], v[2], v[3], "list", (char *)0);
            execl(v[2], v[2], "list", (char *)0);
            _exit(1);
        }
        for (int st; waitpid(p, &st, 0) == p && !WIFEXITED(st) && !WIFSIGNALED(st);) /* every stop, on */
            if (ptrace(PTRACE_CONT, p, 0, WSTOPSIG(st) == SIGTRAP ? 0 : WSTOPSIG(st))) break;
    } else if (c == 3 && !strcmp(v[1], "peek")) {
        char f[64];
        int got = 0;
        for (const char *const *n = (const char *const[]){"environ", "mem", "maps", 0}; *n; ++n) {
            snprintf(f, sizeof f, "/proc/%s/%s", v[2], *n);
            if (open(f, O_RDONLY) >= 0) got = 1, printf("peek: opened %s\n", *n);
        }
        snprintf(f, sizeof f, "/proc/%s/fd/3", v[2]);
        if (readlink(f, f, sizeof f) > 0) got = 1, printf("peek: sees its descriptors\n");
        if (!ptrace(PTRACE_ATTACH, atoi(v[2]), 0, 0)) got = 1, printf("peek: attached\n");
        if (!got) printf("peek: ERR refused (%s)\n", strerror(errno));
    } else {
        return 2;
    }
    return 0;
}
