// Stands in for stillwater-app and stillwater-files-neo (by its name) in identity.sh: the real client code,
// then what the arguments say: list | open ID [KEY] | sleep SECONDS | env.
#include "plugins/storage_client.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <string>
namespace sto = stillwater::storage;
int main(int c, char **v) {
    sto::becomeTrusted(strstr(v[0], "files") ? "files" : "app", c, v);
    std::string why, verb = c > 1 ? v[1] : "list";
    if (verb == "env") { for (char **e = environ; *e; ++e) puts(*e); return 0; }
    if (verb == "sleep") { sleep(atoi(v[2])); verb = "list"; }
    if (c > 3) sto::setPublisher(v[3]);
    if (verb == "open") { int fd = sto::openApp(v[2], why); printf("%s\n", fd >= 0 ? "OK" : why.c_str()); return 0; }
    auto l = sto::listApps(why); printf("%s\n", why.empty() ? "OK" : why.c_str()); fflush(stdout);
}
