// One myshell-thumbnailer process, kept running between files and restarted after a crash or a hang
// (a port of the MyShell repo's core/thumbnailer/client.*). Blocking: one per worker thread. The
// file's bytes come from read() (the vault decrypts them), so the helper never opens the file.
//
// The wire format, both ends: a 4-byte big-endian length and a CBOR map with an "op".
//   client -> helper   {op: "job", name, size}
//   helper -> client   {op: "read", off, len}      (any number of these)
//   client -> helper   {op: "data", b: <bytes>}    or {op: "data", err: 1}
//   helper -> client   {op: "done", rec: <thumbnail record>} or {op: "fail", why}
#pragma once

#include "format.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <sys/types.h>

namespace vault {

class ThumbnailerClient {
public:
    using Reader = std::function<int64_t(int64_t offset, char *buf, int64_t len)>;
    enum class Failure { None, File, Helper };

    ThumbnailerClient() = default;
    ~ThumbnailerClient() { stop(); }
    ThumbnailerClient(const ThumbnailerClient &) = delete;
    ThumbnailerClient &operator=(const ThumbnailerClient &) = delete;

    bool make(const std::string &name, int64_t size, const Reader &read, thumb::Record *out, std::string *why = nullptr,
              Failure *failure = nullptr, int quietMs = 20000);
    void stop();
    // Beside this executable, else on PATH; "" when there's none.
    static std::string helperPath();

private:
    bool start();
    pid_t pid_ = -1;
    int fd_ = -1;
};

}  // namespace vault
