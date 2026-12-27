// Apps' compiled code, made ahead of time by the compile service (system/wasm-compiler). The service
// takes wasm only and keeps the result where this account can't write; the runtime reads it there
// (swr_set_compiled_dir). Without the service an app compiles in memory at each start.
#pragma once

#include <string>

namespace swapp {

// Before the first load: where the runtime may look.
void useCompiled();
// Asks the service to compile a wasm file; waits for it. "" once it's there, else why not.
std::string requestCompiled(const std::string &wasmPath);
// The same on a thread of its own, saying nothing.
void requestCompiledLater(const std::string &wasmPath);
// `stillwater-app --precompile`: every enabled package's app or lock part that isn't compiled yet. The
// interface layer runs it at sign-in and when packages change, so an app's first start (and the first
// after an update of the runtime) is quick too.
int precompileEnabled();

}  // namespace swapp
