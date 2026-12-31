#pragma once

#include <string>

// Becomes the sandboxed browser at `url` (returns only if it can't). `test`: heeds the STILLWATER_WEB_AGENT_TEST_* variables.
int runBrowser(const std::string &url, bool test);
// Whether what it needs is installed.
bool runsBrowser(std::string &why);
