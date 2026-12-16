#pragma once
// Records where the window's thread is stuck when it stops answering (the MyShell repo's
// core/stallreporter.h, without Qt).
//
// The loop calls tick() every turn; a plain thread watches the time. Once the loop has been
// silent for firstMs, the watcher runs eu-stack on that thread (and reads its kernel side from
// /proc: the syscall and the path or file it was given, which is what names a stuck mount); at
// secondMs it does every thread. If the loop comes back the report says after how long.
//
// Reports go to $XDG_STATE_HOME/myshell/stalls/<name>-<time>.txt, a line to stderr. The newest
// 30 are kept. Without eu-stack (elfutils) nothing is recorded.
#include <string>

namespace files::stall {

// Once, on the window's thread.
void start(const std::string &name, int firstMs, int secondMs);
// Each turn of the window's loop.
void tick();

}  // namespace files::stall
