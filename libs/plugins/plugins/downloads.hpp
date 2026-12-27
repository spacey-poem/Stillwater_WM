// Files a language package lists for the person to fetch (manifest "downloads"; docs/plugins.md "Downloads"): a dictionary
// under a licence of its own, or too large to ship. The package never fetches anything: Settings does, when its Download
// button is pressed (plugins/fetch.hpp), and the package's corrector or input method reads the files through ime-assets.
//
//   $XDG_DATA_HOME/stillwater/plugin-downloads/<package>/<download>/<file>, and .source: the key of what was fetched
#pragma once

#include "plugins/package.hpp"

#include <string>
#include <vector>

namespace stillwater::plugins {

enum class DownloadState { Missing, Installed, Outdated };  // Outdated: the package lists other files now; the old ones are still read

std::string downloadsDir(const std::string &pkg);                          // "" without a home
std::string downloadDir(const std::string &pkg, const std::string &id);
std::string downloadKey(const DownloadDecl &d);                            // changes with any file it lists
DownloadState downloadState(const std::string &pkg, const DownloadDecl &d);
uint64_t downloadBytes(const DownloadDecl &d);                             // what is transferred
std::string downloadHost(const DownloadDecl &d);                           // "raw.githubusercontent.com", or two joined with ", "

// Puts files in place of what was there, all or nothing. `files`: one for each of d.files, in order, checked already.
bool downloadInstall(const std::string &pkg, const DownloadDecl &d, const std::vector<std::string> &files, std::string &err);
bool downloadRemove(const std::string &pkg, const std::string &id);        // id "": every one of the package's
// Changes when any of the package's downloads does: for who has them loaded.
std::string downloadsStamp(const std::string &pkg);

}  // namespace stillwater::plugins
