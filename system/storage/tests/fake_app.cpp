// Stands in for stillwater-app and stillwater-files-neo (by its name) in identity.sh: the real client code,
// then what the arguments say: list | open ID [KEY] | kv ID KEY connected|confined | sleep SECONDS | env |
// conf read|write|begin|add|drop|list NAME [TEXT] (sealed settings; old plain ones in $HOME) | exe PID |
// net HOST:PORT ID RULE (a CONNECT to the network broker with the pass: system/net/tests/accounts.sh).
#include "plugins/sealed_settings.hpp"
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
    sto::becomeTrusted(strstr(v[0], "files") ? "files" : strstr(v[0], "interface") ? "interface" : strstr(v[0], "settings") ? "settings" : strstr(v[0], "agent") ? "agent" : "app", c, v);
    std::string why, verb = c > 1 ? v[1] : "list";
    if (verb == "env") { for (char **e = environ; *e; ++e) puts(*e); return 0; }
    if (verb == "sleep") { sleep(atoi(v[2])); verb = "list"; }
    if (verb == "exe") return printf("%s\n", stillwater::sealed::exeOf(uint32_t(atoi(v[2]))).c_str()), 0;
    if (verb == "conf") {
        namespace se = stillwater::sealed;
        const std::string what = v[2], name = v[3], text = c > 4 ? std::string(v[4]) + "\n" : "", home = getenv("HOME");
        const se::Shelf past{"agent-history/", home + "/past", ".jsonl", "agent-history"};
        std::string got;
        bool ok = true;
        if (what == "read") {
            const se::Got g = se::read(name, home + "/" + name + ".conf", got, why);
            return printf("%s%s\n", g == se::Got::Ok ? "is " : g == se::Got::None ? "none" : "shut: ", (g == se::Got::Shut ? why : got).c_str()), 0;
        }
        if (what == "write") ok = se::write(name, home + "/" + name + ".conf", text, why);
        else if (what == "begin") ok = past.begin(name, text);
        else if (what == "add") ok = past.add(name, text);
        else if (what == "drop") ok = past.drop(name);
        else if (what == "past") return ok = past.read(name, got) == se::Got::Ok, printf("%s%s\n", ok ? "is " : "no ", got.c_str()), 0;
        else for (const auto &[n, size] : past.list(why)) got += n + " ";
        return printf("%s%s\n", why.empty() && ok ? "OK " : ("no " + why).c_str(), got.c_str()), 0;
    }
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
