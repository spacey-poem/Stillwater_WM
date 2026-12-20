#pragma once
// What a Files plugin may do with cloud mounts (files-host in sdk/wit/files-provider.wit, the "mounts"
// permission): the accounts it signed in, each a FUSE mount made by a helper program of ours.
//
// Everything a plugin passes in is untrusted. Account ids become file names and mount points become
// folders, so both are checked to be one plain name; which accounts are whose is the host's record
// ("claims", <plugin-data>/<package>/mounts, a file no plugin can reach), never the plugin's word.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace files::cloud {

// "gdrive-" and then letters, digits, '.', '-', '_': a file name in the helper's folders, and never one
// of the files kept there under other names (accounts.json, client_secret.json).
bool validAccountId(std::string_view id);
// `mountpoint` is `base`/<one plain name>.
bool validMountpoint(std::string_view base, std::string_view mountpoint);
// A JSON object whose token_uri (where the helper sends the account's credentials) is Google's.
bool validToken(const std::string &json, std::string &why);

struct Claim {
    std::string account, mountpoint;
};

class Claims {
public:
    // dataRoot: the folder that holds every package's data folder.
    Claims(std::string dataRoot, std::string package);

    std::vector<Claim> all() const;  // read from disk: Files may run more than once
    std::optional<Claim> account(std::string_view id) const;
    bool owns(std::string_view mountpoint) const;
    // false when another package has the account or the mount point, or it can't be written.
    bool add(const Claim &c, std::string &why);
    void remove(std::string_view account);

private:
    static std::vector<Claim> read(const std::string &file);
    bool write(const std::vector<Claim> &claims) const;
    std::string root_, package_, file_;
};

// Up to `limit` bytes of a regular file under `mountpoint`; neither ".." nor a link leads out of it.
bool readBeneath(const std::string &mountpoint, const std::string &path, size_t limit, std::string &out);

// Written to a new file (mode 0600 from the start) renamed over `path`.
bool writePrivate(const std::string &path, const std::string &data);

}  // namespace files::cloud
