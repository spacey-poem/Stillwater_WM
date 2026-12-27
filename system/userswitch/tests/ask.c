// For daemon.sh. ask LINE: a request to myshell-userswitchd, its first line back and how many
// descriptors came. ask stay LINE: the same, then it lives on, as a core does. ask person FILE: a person's process: on each USR1 it
// asks AGAIN, keeps what it gets and adds the answer to FILE ("closed" once the other end of that goes).
// ask hold N SOCKET: N connections that say nothing, for 20 s. ask race PATH TARGET: keeps swapping PATH for a link to TARGET.
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int request(const char *line, int *fds, int *kept) {
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = "/run/myshell/user-switch.sock"};
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) return perror("connect"), 1;
    dprintf(s, "%s\n", line);
    char buf[4096], control[256];
    struct iovec iov = {buf, sizeof buf - 1};
    struct msghdr m = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof control};
    ssize_t n = recvmsg(s, &m, 0);
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); n > 0 && c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_type == SCM_RIGHTS) *fds = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int)), memcpy(kept, CMSG_DATA(c), sizeof *kept);
    buf[n > 0 ? n : 0] = 0;
    buf[strcspn(buf, "\n")] = 0;
    printf("%s%s\n", buf, *fds == 2 ? " fds=2" : *fds == 1 ? " fds=1" : "");
    fflush(stdout);
    close(s);
    return 0;
}
static volatile sig_atomic_t asked;
static void ask_again(int s) { (void)s, asked = 1; }

int main(int argc, char **argv) {
    int fds = 0, kept = -1;
    if (argc == 3 && !strcmp(argv[1], "stay")) return request(argv[2], &fds, &kept), pause(), 0;
    if (argc == 3 && !strcmp(argv[1], "person")) {
        if (!freopen(argv[2], "a", stdout)) return 1;
        struct sigaction on = {.sa_handler = ask_again};
        sigaction(SIGUSR1, &on, NULL);
        for (;;) {
            struct pollfd p = {kept, POLLIN, 0};
            if (poll(&p, 1, 100) > 0) close(kept), kept = -1, puts("closed"), fflush(stdout);
            if (asked) asked = 0, close(kept), fds = 0, kept = -1, request("AGAIN", &fds, &kept);
        }
    }
    if (argc == 4 && !strcmp(argv[1], "race"))
        for (;;) {
            unlink(argv[2]);
            (void)!symlink(argv[3], argv[2]);
        }
    if (argc == 4 && !strcmp(argv[1], "hold")) {
        struct sockaddr_un h = {.sun_family = AF_UNIX};
        strncpy(h.sun_path, argv[3], sizeof h.sun_path - 1);
        for (int i = atoi(argv[2]); i > 0; i--)
            if (connect(socket(AF_UNIX, SOCK_STREAM, 0), (struct sockaddr *)&h, sizeof h) != 0) return perror("connect"), 1;
        return sleep(20), 0;
    }
    if (argc != 2) return 2;
    const int all = !strcmp(argv[1], "LIST-all");  // LIST, every line of its answer
    if (!all) return request(argv[1], &fds, &kept);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = "/run/myshell/user-switch.sock"};
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) return perror("connect"), 1;
    dprintf(s, "LIST\n");
    for (char c; read(s, &c, 1) == 1;) putchar(c);
    return 0;
}
