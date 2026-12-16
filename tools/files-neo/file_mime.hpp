#pragma once
// What a file is, beyond fs_model's short extension table: the system's shared-mime-info
// database (globs2 for names, generic-icons, the <comment> of each type's XML) and a small
// content sniffer for a local file whose name says nothing (README, Makefile, a script without
// an extension). The original Files app goes by name first and by content only then, and never
// reads on a slow mount (fsguard::slowReads) — callers here do the same.
#include <string>

namespace files::mime {

// By name, from globs2 (literal names, then the longest extension, then other patterns);
// "" when no pattern matches.
std::string byName(const std::string &name);

// By the first 4 KiB: signatures (PDF, PNG, JPEG, ZIP, ELF, …), a #! line, XML/HTML, and
// "text/plain" for anything that reads as UTF-8 text without NULs. "" when it can't be read.
std::string byContent(const std::string &path);

// "Python 3 script" for text/x-python3; "" when the database doesn't say.
std::string comment(const std::string &mime);

// The freedesktop icon name for the type ("text-x-script"), else <major>-x-generic.
std::string genericIcon(const std::string &mime);

// mime is parent or inherits from it (shared-mime-info's subclasses and aliases, transitively):
// text/x-csrc inherits text/plain.
bool inherits(const std::string &mime, const std::string &parent);

}  // namespace files::mime
