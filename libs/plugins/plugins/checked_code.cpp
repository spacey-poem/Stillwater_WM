#include "plugins/checked_code.hpp"

#include "plugins/image.hpp"
#include "plugins/signature.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::plugins {

std::string checkedCode(Package &pkg, std::string Manifest::*which, std::string &wasm, std::string &publisher) {
    namespace img = image;
    namespace sig = signature;
    constexpr size_t kMax = 512u << 20;
    const std::string part = pkg.manifest.*which;
    publisher.clear();
    if (pkg.system || (pkg.preinstalled && pkg.image.empty())) {
        for (const std::string &f : {std::string("manifest.json"), part}) {
            struct stat st{};
            if (::stat((pkg.dir + "/" + f).c_str(), &st) != 0 || st.st_uid != 0 || (st.st_mode & 022)) return {};  // a test's: nobody's
        }
        // A preinstalled one's storage is its signer's, as its updates' will be (they are signed by the same).
        publisher = pkg.system || pkg.publisher.empty() ? "system" : pkg.publisher;
        return {};
    }
    std::string err, text, manifest, code;
    img::Index idx;
    const bool image = !pkg.image.empty();
    if (image && !img::readIndex(pkg.image, idx, err)) return err;
    auto read = [&](const std::string &name, std::string &out) {
        return image ? img::readMember(pkg.image, idx, name, out, kMax, err) : readFile(pkg.dir + "/" + name, out, kMax);
    };
    if (image ? !idx.find(sig::kMember) : ::access((pkg.dir + "/" + sig::kMember).c_str(), F_OK) != 0) return {};  // not signed
    sig::Signed s;
    if (!read(sig::kMember, text)) return "can't read its signature";
    if (!sig::parse(text, s, err)) return err;
    auto signedAs = [&](const std::string &name, std::string &out) {
        const sig::File *f = s.find(name);
        return f && read(name, out) && out.size() == f->size && sig::sha256Hex(out.data(), out.size()) == f->sha256;
    };
    if (!signedAs("manifest.json", manifest)) return "its manifest isn't what was signed";
    Manifest m;
    if (!parseManifest(manifest, m, err)) return err;
    if (m.id != pkg.manifest.id || m.*which != part || !signedAs(part, code)) return "its code isn't what was signed";
    const int fd = ::memfd_create("plugin.wasm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    size_t off = 0;
    while (fd >= 0 && off < code.size()) {
        const ssize_t n = ::write(fd, code.data() + off, code.size() - off);
        if (n <= 0) break;
        off += size_t(n);
    }
    if (fd < 0 || off != code.size() || ::fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) return "no memory for its code";
    wasm = "/proc/self/fd/" + std::to_string(fd);  // open as long as the process
    pkg.manifest = std::move(m);
    publisher = s.key;
    return {};
}

}  // namespace stillwater::plugins
