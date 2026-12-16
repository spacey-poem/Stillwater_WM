// The socket's line format: words separated by one space; a word escapes
// '\' '\n' '\r' and ' ' as \\ \n \r \s. The last argument of a command
// that takes "the rest" (a value, a JSON payload) is the rest of the line
// with only \\ \n \r escaped, so spaces stay readable.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace settingsd::wire {

std::string word(std::string_view s);  // escape a word (spaces too)
std::string tail(std::string_view s);  // escape a rest-of-line value
std::string unescape(std::string_view s);

// Up to `words` words, then (when `withTail`) everything after them as one
// more element, unescaped. A missing tail is "".
std::vector<std::string> split(std::string_view line, size_t words, bool withTail);

}  // namespace settingsd::wire
