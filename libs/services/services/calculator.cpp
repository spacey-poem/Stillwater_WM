// A line-for-line port of the shell's core/calculator.cpp (MyShell repo):
// the same grammar, errors and forms, on code points instead of QString.

#include "services/calculator.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>

namespace stillwater::svc {
namespace {

constexpr double kPi = 3.14159265358979323846;
using u32 = std::u32string;

std::string u8(const u32 &s) { return utf8::encode(s); }

const std::map<std::string, double> &constants() {
    static const std::map<std::string, double> table = {
        {"pi", kPi},
        {"tau", 2 * kPi},
        {"e", 2.71828182845904523536},
        {"phi", 1.61803398874989484820},
    };
    return table;
}

double factorial(double n, std::string &error) {
    if (n < 0 || n != std::floor(n)) return std::tgamma(n + 1);
    if (n > 170) { error = "Too large"; return NAN; }
    double r = 1;
    for (int i = 2; i <= int(n); ++i) r *= i;
    return r;
}

double gcd(double a, double b) {
    a = std::fabs(std::round(a));
    b = std::fabs(std::round(b));
    while (b > 0) { const double t = std::fmod(a, b); a = b; b = t; }
    return a;
}

// Functions by name: the number of arguments they take (-1 = one or more)
// and how to compute them.
struct Function {
    int arity;
    std::function<double(const std::vector<double> &, std::string &)> apply;
};

const std::map<std::string, Function> &functions() {
    using Args = const std::vector<double> &;
    auto one = [](double (*f)(double)) {
        return Function{1, [f](Args a, std::string &) { return f(a[0]); }};
    };
    static const std::map<std::string, Function> table = {
        {"sqrt", one(std::sqrt)}, {"cbrt", one(std::cbrt)},
        {"sin", one(std::sin)}, {"cos", one(std::cos)}, {"tan", one(std::tan)},
        {"asin", one(std::asin)}, {"acos", one(std::acos)}, {"atan", one(std::atan)},
        {"sinh", one(std::sinh)}, {"cosh", one(std::cosh)}, {"tanh", one(std::tanh)},
        {"asinh", one(std::asinh)}, {"acosh", one(std::acosh)}, {"atanh", one(std::atanh)},
        {"ln", one(std::log)}, {"log2", one(std::log2)}, {"log10", one(std::log10)},
        {"exp", one(std::exp)}, {"abs", one(std::fabs)},
        {"floor", one(std::floor)}, {"ceil", one(std::ceil)},
        {"round", one(std::round)}, {"trunc", one(std::trunc)},
        {"sign", {1, [](Args a, std::string &) { return double((a[0] > 0) - (a[0] < 0)); }}},
        {"deg", {1, [](Args a, std::string &) { return a[0] * 180 / kPi; }}},
        {"rad", {1, [](Args a, std::string &) { return a[0] * kPi / 180; }}},
        {"fact", {1, [](Args a, std::string &err) { return factorial(a[0], err); }}},
        // log(x) is base 10, log(x, b) base b.
        {"log", {-1, [](Args a, std::string &err) {
            if (a.size() > 2) { err = "log takes one or two values"; return double(NAN); }
            return a.size() == 2 ? std::log(a[0]) / std::log(a[1]) : std::log10(a[0]);
        }}},
        {"pow", {2, [](Args a, std::string &) { return std::pow(a[0], a[1]); }}},
        {"root", {2, [](Args a, std::string &) {
            // Odd roots of negatives stay real.
            if (a[0] < 0 && std::fmod(a[1], 2) == 1) return -std::pow(-a[0], 1 / a[1]);
            return std::pow(a[0], 1 / a[1]);
        }}},
        {"atan2", {2, [](Args a, std::string &) { return std::atan2(a[0], a[1]); }}},
        {"hypot", {2, [](Args a, std::string &) { return std::hypot(a[0], a[1]); }}},
        {"mod", {2, [](Args a, std::string &err) {
            if (a[1] == 0) { err = "Division by zero"; return double(NAN); }
            return std::fmod(a[0], a[1]);
        }}},
        {"gcd", {2, [](Args a, std::string &) { return gcd(a[0], a[1]); }}},
        {"lcm", {2, [](Args a, std::string &) {
            const double g = gcd(a[0], a[1]);
            return g == 0 ? 0.0 : std::fabs(std::round(a[0]) * std::round(a[1])) / g;
        }}},
        {"ncr", {2, [](Args a, std::string &err) {
            return factorial(a[0], err) / (factorial(a[1], err) * factorial(a[0] - a[1], err));
        }}},
        {"npr", {2, [](Args a, std::string &err) { return factorial(a[0], err) / factorial(a[0] - a[1], err); }}},
        {"min", {-1, [](Args a, std::string &) { return *std::min_element(a.begin(), a.end()); }}},
        {"max", {-1, [](Args a, std::string &) { return *std::max_element(a.begin(), a.end()); }}},
        {"sum", {-1, [](Args a, std::string &) { double s = 0; for (double v : a) s += v; return s; }}},
        {"avg", {-1, [](Args a, std::string &) { double s = 0; for (double v : a) s += v; return s / a.size(); }}},
    };
    return table;
}

bool isName(const std::string &name) {
    return name == "ans" || constants().count(name) || functions().count(name);
}

std::string quoted(const std::string &s) { return "“" + s + "”"; }

// Recursive descent, lowest precedence first:
//   expr    = term (("+" | "-") term)*
//   term    = unary (("*" | "/" | "%" | <implicit>) unary)*
//   unary   = ("-" | "+") unary | power
//   power   = postfix ("^" unary)?           (right-associative, -2^2 = -4)
//   postfix = primary ("!" | "°" | "%")*     (% only when no operand follows)
//   primary = number | name | function args | "(" expr ")"
// The first problem found sticks in `error`; every level returns early
// once there is one.
struct Parser {
    u32 s;
    size_t pos = 0;
    double ans = 0;
    std::string error;
    bool incomplete = false;

    bool failed() const { return !error.empty(); }

    char32_t peek() {
        while (pos < s.size() && utf8::isSpace(s[pos])) ++pos;
        return pos < s.size() ? s[pos] : 0;
    }

    bool atEnd() { return peek() == 0; }

    double fail(const std::string &why) {
        if (error.empty()) error = why;
        return NAN;
    }

    double failIncomplete() {
        incomplete = true;
        return fail("Incomplete");
    }

    static bool startsOperand(char32_t c) {
        return utf8::isDigit(c) || c == '.' || utf8::isLetter(c) || c == '(';
    }

    // Whether an operand starts after the character at `at` (so a % there
    // is modulo, not percent).
    bool operandAfter(size_t at) {
        size_t i = at + 1;
        while (i < s.size() && utf8::isSpace(s[i])) ++i;
        return i < s.size() && (startsOperand(s[i]) || s[i] == '-' || s[i] == '+');
    }

    double parseExpr() {
        double v = parseTerm();
        while (!failed()) {
            const char32_t c = peek();
            if (c == '+') { ++pos; v += parseTerm(); }
            else if (c == '-') { ++pos; v -= parseTerm(); }
            else break;
        }
        return v;
    }

    double parseTerm() {
        double v = parseUnary();
        while (!failed()) {
            const char32_t c = peek();
            if (c == '*') {
                ++pos;
                v *= parseUnary();
            } else if (c == '/' || c == '%') {
                ++pos;
                const double r = parseUnary();
                if (failed()) break;
                if (r == 0) return fail("Division by zero");
                v = c == '/' ? v / r : std::fmod(v, r);
            } else if (startsOperand(c)) {
                v *= parseUnary();
            } else {
                break;
            }
        }
        return v;
    }

    double parseUnary() {
        const char32_t c = peek();
        if (c == '-') { ++pos; return -parseUnary(); }
        if (c == '+') { ++pos; return parseUnary(); }
        return parsePower();
    }

    double parsePower() {
        const double base = parsePostfix();
        if (failed() || peek() != '^') return base;
        ++pos;
        return std::pow(base, parseUnary());
    }

    double parsePostfix() {
        double v = parsePrimary();
        while (!failed()) {
            const char32_t c = peek();
            if (c == '!') { ++pos; v = factorial(v, error); }
            else if (c == 0x00B0) { ++pos; v = v * kPi / 180; }
            else if (c == '%' && !operandAfter(pos)) { ++pos; v /= 100; }
            else break;
        }
        return v;
    }

    double parseNumber() {
        const size_t start = pos;
        if (s[pos] == '0' && pos + 1 < s.size()) {
            const char32_t k = utf8::lower(s[pos + 1]);
            const int base = k == 'x' ? 16 : k == 'b' ? 2 : k == 'o' ? 8 : 0;
            if (base) {
                pos += 2;
                const size_t digits = pos;
                while (pos < s.size() && (utf8::isLetterOrNumber(s[pos]) || s[pos] == '_')) ++pos;
                if (pos == digits) return failIncomplete();
                std::string text;
                for (size_t i = digits; i < pos; ++i)
                    if (s[i] != '_') utf8::append(text, s[i]);
                // QString::toULongLong: every character a digit of the base, and it fits.
                bool ok = !text.empty() && text.size() <= 64;
                for (char ch : text) {
                    const int d = std::isdigit(static_cast<unsigned char>(ch)) ? ch - '0'
                                : std::isalpha(static_cast<unsigned char>(ch)) ? std::tolower(ch) - 'a' + 10 : 99;
                    if (d >= base) ok = false;
                }
                errno = 0;
                const unsigned long long n = ok ? std::strtoull(text.c_str(), nullptr, base) : 0;
                if (!ok || errno == ERANGE) return fail("Not a base-" + std::to_string(base) + " number");
                return double(n);
            }
        }
        while (pos < s.size() && (utf8::isDigit(s[pos]) || s[pos] == '_')) ++pos;
        if (pos < s.size() && s[pos] == '.') {
            ++pos;
            while (pos < s.size() && utf8::isDigit(s[pos])) ++pos;
        }
        // An exponent only when digits follow, so "2e" stays 2 × e.
        if (pos < s.size() && utf8::lower(s[pos]) == 'e') {
            size_t i = pos + 1;
            if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
            if (i < s.size() && utf8::isDigit(s[i])) {
                pos = i;
                while (pos < s.size() && utf8::isDigit(s[pos])) ++pos;
            }
        }
        std::string text;
        for (size_t i = start; i < pos; ++i)
            if (s[i] != '_') text += char(s[i]);
        if (text == ".") return fail("Expected a number");
        double value = 0;  // locale-free, like QLocale::c()
        std::from_chars(text.data(), text.data() + text.size(), value);
        return value;
    }

    // The longest known name at pos, so juxtaposed names multiply ("2pie"
    // = 2 × pi × e) and digits that belong to one stay with it ("log2").
    std::string takeName() {
        size_t end = pos;
        while (end < s.size() && utf8::isLetterOrNumber(s[end])) ++end;
        for (size_t len = end - pos; len > 0; --len) {
            u32 part = s.substr(pos, len);
            for (char32_t &c : part) c = utf8::lower(c);
            const std::string name = u8(part);
            if (isName(name)) { pos += len; return name; }
        }
        // Unknown: report the whole letter run.
        size_t letters = pos;
        while (letters < s.size() && utf8::isLetter(s[letters])) ++letters;
        fail("Unknown name " + quoted(u8(s.substr(pos, letters - pos))));
        return {};
    }

    double parseFunction(const std::string &name, const Function &fn) {
        std::vector<double> args;
        if (peek() == '(') {
            ++pos;
            if (peek() == ')') return fail(name + " needs a value");
            while (!failed()) {
                args.push_back(parseExpr());
                if (failed()) return NAN;
                const char32_t c = peek();
                if (c == ',' || c == ';') { ++pos; continue; }
                if (c == ')') { ++pos; break; }
                if (c == 0) break;  // closed for you
                return fail("Expected " + quoted(")"));
            }
        } else {
            // "sqrt 2", "sin 30°": one operand, without parentheses.
            if (atEnd()) return failIncomplete();
            args.push_back(parsePower());
        }
        if (failed()) return NAN;
        if (fn.arity > 0 && int(args.size()) != fn.arity) {
            return fail(fn.arity == 1 ? name + " takes one value" : name + " takes " + std::to_string(fn.arity) + " values");
        }
        return fn.apply(args, error);
    }

    double parsePrimary() {
        const char32_t c = peek();
        if (c == 0) return failIncomplete();
        if (c == '(') {
            ++pos;
            const double v = parseExpr();
            if (failed()) return v;
            if (peek() == ')') ++pos;
            else if (!atEnd()) return fail("Expected " + quoted(")"));
            return v;
        }
        if (utf8::isDigit(c) || c == '.') return parseNumber();
        if (utf8::isLetter(c)) {
            const std::string name = takeName();
            if (failed()) return NAN;
            if (name == "ans") return ans;
            if (auto it = constants().find(name); it != constants().end()) return it->second;
            return parseFunction(name, functions().at(name));
        }
        return fail("Unexpected " + quoted(u8(u32(1, c))));
    }
};

void replaceAll(u32 &s, const u32 &from, const u32 &to) {
    for (size_t i = s.find(from); i != u32::npos; i = s.find(from, i + to.size())) s.replace(i, from.size(), to);
}

u32 normalize(std::string_view text) {
    u32 s = utf8::decode(text);
    for (char32_t &c : s) {
        if (c == 0x00D7 || c == 0x00B7 || c == 0x2217) c = '*';
        else if (c == 0x00F7) c = '/';
        else if (c == 0x2212) c = '-';
    }
    replaceAll(s, U"**", U"^");
    replaceAll(s, U"π", U"pi");
    replaceAll(s, U"√", U"sqrt");
    return s;
}

std::string format(const char *fmt, double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, fmt, v);
    return buf;
}

void replaceAll(std::string &s, const std::string &from, const std::string &to) {
    for (size_t i = s.find(from); i != std::string::npos; i = s.find(from, i + to.size())) s.replace(i, from.size(), to);
}

// The answer as copied: integers in full, the rest to 12 significant
// digits (so 0.1 + 0.2 is 0.3), exponents without the "+".
std::string plain(double v) {
    if (v == 0) return "0";
    if (v == std::trunc(v) && std::fabs(v) < 1e15) return std::to_string(int64_t(v));
    std::string text = format("%.12g", v);
    replaceAll(text, "e+", "e");
    return text;
}

// Thousands separators on the integer part; plain() when it's in
// scientific notation or too short to need them.
std::string grouped(double v) {
    const std::string text = plain(v);
    if (std::fabs(v) < 10000 || text.find('e') != std::string::npos) return text;
    const bool negative = text[0] == '-';
    const size_t dot = text.find('.');
    const size_t from = negative ? 1 : 0;
    std::string whole = text.substr(from, (dot == std::string::npos ? text.size() : dot) - from);
    for (int i = int(whole.size()) - 3; i > 0; i -= 3) whole.insert(size_t(i), ",");
    return (negative ? "-" : "") + whole + (dot == std::string::npos ? "" : text.substr(dot));
}

std::string superscript(int n) {
    static const char *digits[] = {"⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹"};
    std::string out = n < 0 ? "⁻" : "";
    for (char d : std::to_string(std::abs(n))) out += digits[d - '0'];
    return out;
}

// The closest fraction with a denominator up to 10000, if it is exact to
// about 12 digits (continued fractions).
bool fraction(double v, int64_t &num, int64_t &den) {
    if (v == std::trunc(v) || std::fabs(v) >= 1e9) return false;
    int64_t h0 = 1, h1 = 0, k0 = 0, k1 = 1;
    double x = v;
    for (int i = 0; i < 32; ++i) {
        const double a = std::floor(x);
        const int64_t h = int64_t(a) * h0 + h1, k = int64_t(a) * k0 + k1;
        if (k > 10000) break;
        h1 = h0; h0 = h; k1 = k0; k0 = k;
        if (std::fabs(v - double(h0) / double(k0)) <= 1e-12 * std::max(1.0, std::fabs(v))) {
            num = h0; den = k0;
            return true;
        }
        if (x - a < 1e-15) break;
        x = 1 / (x - a);
    }
    return false;
}

std::string inBase(unsigned long long n, int base) {
    if (n == 0) return "0";
    std::string out;
    while (n) out.insert(out.begin(), "0123456789ABCDEF"[n % unsigned(base)]), n /= unsigned(base);
    return out;
}

std::string baseDigits(unsigned long long n, int base, int group) {
    std::string digits = inBase(n, base);
    for (int i = int(digits.size()) - group; i > 0; i -= group) digits.insert(size_t(i), " ");
    return digits;
}

}  // namespace

void Calculator::remember(double value) {
    if (std::isfinite(value)) ans_ = value;
}

CalcResult Calculator::evaluate(std::string_view expression) const {
    CalcResult result;
    Parser p;
    p.s = normalize(expression);
    p.ans = ans_;
    if (p.atEnd()) {
        result.incomplete = true;
        return result;
    }
    double v = p.parseExpr();
    if (!p.failed() && !p.atEnd()) {
        p.fail(p.peek() == ')' ? "Unmatched " + quoted(")") : "Unexpected " + quoted(utf8::encode(u32(1, p.peek()))));
    }
    if (!p.failed() && !std::isfinite(v)) p.fail(std::isnan(v) ? "Not a real number" : "Too large");
    if (p.failed()) {
        result.error = p.error;
        result.incomplete = p.incomplete;
        return result;
    }
    if (v == 0) v = 0;  // no "-0"

    const std::string text = plain(v);
    result.ok = true;
    result.value = v;
    result.text = text;

    result.forms.push_back({"Answer", grouped(v), text});
    if (grouped(v) != text) result.forms.push_back({"Plain", text, text});
    int64_t num = 0, den = 1;
    if (fraction(v, num, den)) {
        const std::string f = std::to_string(num) + "/" + std::to_string(den);
        std::string shown = f;
        if (std::llabs(num) > den) {
            shown += "  =  " + std::string(num < 0 ? "-" : "") + std::to_string(std::llabs(num) / den) + " "
                   + std::to_string(std::llabs(num) % den) + "/" + std::to_string(den);
        }
        result.forms.push_back({"Fraction", shown, f});
    }
    const int exponent = int(std::floor(std::log10(std::fabs(v))));
    if (v != 0 && std::abs(exponent) >= 4) {
        const std::string mantissa = format("%.10g", v / std::pow(10.0, exponent));
        result.forms.push_back({"Scientific", mantissa + " × 10" + superscript(exponent), mantissa + "e" + std::to_string(exponent)});
    }
    if (v == std::trunc(v) && std::fabs(v) < 9007199254740992.0) {
        const std::string sign = v < 0 ? "-" : "";
        const auto n = static_cast<unsigned long long>(std::fabs(v));
        result.forms.push_back({"Hex", sign + "0x" + baseDigits(n, 16, 4), sign + "0x" + inBase(n, 16)});
        if (n <= 0xFFFFFFFFull) result.forms.push_back({"Binary", sign + "0b" + baseDigits(n, 2, 4), sign + "0b" + inBase(n, 2)});
    }
    return result;
}

}  // namespace stillwater::svc
