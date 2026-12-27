// In the interface layer's place (identity.sh): says whether the process that loads it came with a pass, and ends it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
__attribute__((constructor)) static void say(void) {
    const char *v = getenv("STILLWATER_STORAGE_PASS_FD");
    char b[64] = "";
    if (v && atoi(v) > 2 && read(atoi(v), b, sizeof b - 1) > 0 && !strncmp(b, "interface:", 10)) puts("the pass is here");
    else puts("no pass");
    fflush(stdout);
    _exit(0);
}
