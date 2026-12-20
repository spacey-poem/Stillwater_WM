/* test.sh: a runtime whose compiler has been taken over. In the worker it tries what would matter
 * and returns what worked, as the error text: the service must report "held". */
#define _GNU_SOURCE
#include "stillwater/swr.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

static void *nothing(void *p) { return p; }
static void give(swr_buf *out, const char *s) { out->ptr = strdup(s); out->len = strlen(s); }

swr_status swr_compile_name(swr_bytes w, swr_buf *out) {
    char n[71];
    (void)w;
    memset(n, 'a', 64);
    strcpy(n + 64, ".cwasm");
    give(out, n);
    return SWR_OK;
}

swr_status swr_compile(swr_bytes w, swr_buf *out) {
    char r[512] = "";
    (void)w;
#define TRY(what, worked) do { if (worked) strcat(r, " " what); } while (0)
    TRY("write-cache", open("/var/cache/stillwater-wasm/x", O_CREAT | O_WRONLY, 0644) >= 0);
    TRY("read-file", open("/etc/passwd", O_RDONLY) >= 0);
    TRY("unlink", unlink("/var/cache/stillwater-wasm/victim") == 0);
    TRY("rename", rename("/var/cache/stillwater-wasm/victim", "/var/cache/stillwater-wasm/v") == 0);
    TRY("socket", socket(AF_UNIX, SOCK_STREAM, 0) >= 0);
    TRY("kill-parent", kill(getppid(), 0) == 0);
    TRY("ptrace-parent", ptrace(PTRACE_ATTACH, getppid(), 0, 0) == 0);
    char c = 0;
    struct iovec v = {&c, 1};
    TRY("parent-memory", process_vm_readv(getppid(), &v, 1, &v, 1, 0) >= 0 || errno != EPERM);
    TRY("fork", syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0) >= 0);
    TRY("exec", execl("/bin/true", "true", (char *)0) == 0 || errno != EPERM);
    TRY("io_uring", syscall(SYS_io_uring_setup, 1, 0) >= 0 || errno != EPERM);
    TRY("other-fd", write(3, "x", 1) == 1 || write(4, "x", 1) == 1);
    pthread_t t;
    if (pthread_create(&t, NULL, nothing, NULL) != 0 || pthread_join(t, NULL) != 0) strcat(r, " (threads broken)");
    give(out, r[0] ? r : "held");
    return SWR_ERR;
}
