// Stands in for stillwater-app and stillwater-files-neo (by its name) in identity.sh: the real client code,
// then what the arguments say: list | open ID [KEY] | kv ID KEY connected|confined | sleep SECONDS | env |
// net HOST:PORT ID RULE (a CONNECT to the network broker with the pass: system/net/tests/accounts.sh).
#include "plugins/storage_client.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <string>
namespace sto = stillwater::storage;
int main(int c, char **v) {
    sto::becomeTrusted(strstr(v[0], "files") ? "files" : strstr(v[0], "interface") ? "interface" : "app", c, v);
    std::string why, verb = c > 1 ? v[1] : "list";
    if (verb == "env") { for (char **e = environ; *e; ++e) puts(*e); return 0; }
    if (verb == "sleep") { sleep(atoi(v[2])); verb = "list"; }
    if (verb == "net") {
        sockaddr_un a{AF_UNIX, "/run/stillwater-net.sock"};
        const int s = socket(AF_UNIX, SOCK_STREAM, 0);
        if (connect(s, (sockaddr *)&a, sizeof a) != 0) return puts("no broker"), 0;
        dprintf(s, "CONNECT %s HTTP/1.1\r\nX-Stillwater-App: %s\r\nX-Stillwater-Rule: %s\r\nX-Stillwater-Pass: %s\r\n\r\n", v[2], v[3], v[4], sto::passText().c_str());
        char b[64] = "";
        (void)!read(s, b, sizeof b - 1);
        return printf("%.12s\n", b), 0;
    }
    if (c > 3) sto::setPublisher(v[3]);
    if (verb == "open") { int fd = sto::openApp(v[2], why); printf("%s\n", fd >= 0 ? "OK" : why.c_str()); return 0; }
    if (verb == "kv") {
        unsigned char key[32];
        if (!sto::kvKey(v[2], c > 4 && !strcmp(v[4], "confined"), key, why)) { printf("%s\n", why.c_str()); return 0; }
        printf("key ");
        for (unsigned char b : key) printf("%02x", b);
        puts("");
        return 0;
    }
    auto l = sto::listApps(why); printf("%s\n", why.empty() ? "OK" : why.c_str()); fflush(stdout);
}
