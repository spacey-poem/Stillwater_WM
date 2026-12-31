// The pictures the shell shows, decoded by stillwater-pictures (crates/pictures, Rust) and never in this process: they come from
// anyone, and this process draws the password prompts. It stays for a while, as icons come in dozens; one that hangs, dies or
// says nonsense costs that picture only.
#pragma once

#include <functional>
#include <string>

namespace stillwater::iface::pictures {

// From here on ui::picture asks the program. `log`: a line about what went wrong, said from tick().
void start(std::function<void(const std::string &)> log);
// Now and then: what isn't used goes.
void tick();
// tick() has something to do soon (a program that ends, one that wasn't there, a line to say).
bool waiting();
// The end: who still asks gets no picture.
void stop();
// For `msg plugin pictures`: how many were asked for, refused, and the processes there are.
std::string describe();

}  // namespace stillwater::iface::pictures
