#pragma once
// The command palette's calculator (`calc`): a copy, without Qt, of the
// shell's core/calculator.cpp (MyShell repo), so the answer is worked out in
// the compositor on every keystroke. Keep the two in step.
//
// Syntax: + - * / ^ (or ** × ÷ −), % as modulo between operands and as a
// percent after one ("15% * 80"), ! factorial, ° degrees, parentheses
// (closed for you at the end), implicit multiplication ("2pi", "3(4+1)"),
// 0x / 0b / 0o literals, constants pi, e, tau, phi, ans (the last copied
// answer), and the usual functions (sqrt, sin, ln, log, round, min, ...).
// Trigonometry is in radians unless a ° says otherwise.

#include <string>
#include <string_view>
#include <vector>

namespace stillwater::svc {

struct CalcForm {
    std::string label, text, copy;  // text is shown, copy is what Ctrl+C copies
    bool operator==(const CalcForm &) const = default;
};

struct CalcResult {
    bool ok = false;
    bool incomplete = false;  // the expression just isn't finished yet ("2 +")
    double value = 0;
    std::string text;         // the answer as copied
    std::string error;        // "" or why it failed
    std::vector<CalcForm> forms;  // the first is always the plain answer
};

class Calculator {
public:
    CalcResult evaluate(std::string_view expression) const;
    // Makes the answer `ans` for later expressions.
    void remember(double value);
    double ans() const { return ans_; }

private:
    double ans_ = 0;
};

}  // namespace stillwater::svc
