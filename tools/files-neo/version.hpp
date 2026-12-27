#pragma once

namespace files {

// The commit this was built from (git describe), or "dev". It is in a source file of its own
// (version.cpp.in), so that a new commit compiles that one file and not all of Files.
const char *version();

} // namespace files
