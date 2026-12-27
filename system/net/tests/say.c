// For accounts.sh: say SOCKET TEXT: writes it and a newline, shuts its side, prints what comes back.
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
int main(int c, char **v) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    char b[4096];
    ssize_t n;
    if (c != 3) return 2;
    strncpy(a.sun_path, v[1], sizeof a.sun_path - 1);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) return perror("connect"), 1;
    dprintf(s, "%s\n", v[2]);
    shutdown(s, SHUT_WR);
    while ((n = read(s, b, sizeof b)) > 0) fwrite(b, 1, (size_t)n, stdout);
    return 0;
}
