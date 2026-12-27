/* test.sh's client: loads an app's wasm as stillwater-app does, with the service's folder named.
 *   load_probe WASM DATA_DIR   ->   "compiled here|compiled ahead <ms>" */
#include "stillwater/swr.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
static swr_str S(const char *s) { swr_str r = {s, strlen(s)}; return r; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    swr_set_compiled_dir(S("/var/cache/stillwater-wasm"));
    swr_plugin_config c = {0};
    c.struct_size = sizeof c, c.id = S("probe"), c.world = strstr(argv[1], "-lock.wasm") ? SWR_WORLD_LOCK : SWR_WORLD_STANDALONE;
    c.wasm_path = S(argv[1]), c.data_dir = S(argv[2]), c.assets_dir = S(argv[2]), c.memory_mib = 256;
    swr_host h = {0};
    h.struct_size = sizeof h;
    swr_buf err = {0};
    const double t = now();
    swr_plugin *p = swr_plugin_load(&c, &h, NULL, &err);
    if (!p) { printf("not loaded: %s\n", err.ptr ? err.ptr : "?"); return 1; }
    printf("%s %.1f ms\n", swr_plugin_compiled(p) ? "compiled here" : "compiled ahead", now() - t);
    swr_plugin_free(p);
    return 0;
}
