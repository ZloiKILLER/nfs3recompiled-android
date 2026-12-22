/* Whether a race at 64 bits (include/game_extended.h, src/nfs3hp/game_extended.cpp) computes as a PC does: every
 * operation is done by the port's code and by this computer's own x87, and the answers are compared to the bit.
 * To run before a change of that arithmetic goes to the phone.  Nothing of this is in the game.
 *
 * It needs a PC with an Intel or AMD processor and clang or gcc (LLVM's for Windows is in C:/Program Files/LLVM/bin).
 * From the repository's folder, in Git Bash:
 *
 *   clang++ -std=c++17 -O2 -ffp-contract=off -Iinclude tools/check_x87.cpp -o "$TEMP/check_x87.exe"
 *   "$TEMP/check_x87.exe" [million steps, 20] [seed, 1]
 *
 * A line for each part says how many answers were compared and how many are not the processor's, with the first of
 * those.  A zero of the other sign is counted apart: the port does not follow the sign through every step where a
 * value is known only to be near 0.  Exit 0 when all the rest are alike. */

#include <game_extended.h>

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>

// game_extended.cpp takes two functions of the game's C library, for arguments out of the x87's range only.
#define NFS3HP_CRT_H
namespace nfs
{
class App;
}
namespace nfs3hp
{
namespace crt
{
inline double exponent(nfs::App*, double power) { return std::exp(power); }
inline double arcCosine(double cosine) { return std::acos(cosine); }
}  // namespace crt
}  // namespace nfs3hp
#include "../src/nfs3hp/game_extended.cpp"

namespace
{

/* ---- the processor's x87 ---- */

struct Real80
{
    alignas(16) std::uint64_t significand = 0;
    std::uint16_t head = 0;  // the sign and the exponent
};

constexpr std::uint16_t kNearest64 = 0x37f, kChopped64 = 0xf7f;  // control words, all exceptions masked

void setControl(std::uint16_t word)
{
    __asm__ volatile("fninit\n\tfldcw %0" : : "m"(word));
}

Real80 loaded(double value)
{
    Real80 r;
    __asm__ volatile("fldl %1\n\tfstpt %0" : "=m"(r) : "m"(value));
    return r;
}

/* `code` with a on top of the stack and b under it; the answer is what it leaves on top. */
#define X87_OF_TWO(name, code)                                                                              \
    Real80 name(const Real80& a, const Real80& b)                                                           \
    {                                                                                                       \
        Real80 r;                                                                                           \
        __asm__ volatile("fldt %2\n\tfldt %1\n\t" code "\n\tfstpt %0\n\tfninit" : "=m"(r) : "m"(a), "m"(b)); \
        return r;                                                                                           \
    }
#define X87_OF_ONE(name, code)                                                          \
    Real80 name(const Real80& a)                                                        \
    {                                                                                   \
        Real80 r;                                                                       \
        __asm__ volatile("fldt %1\n\t" code "\n\tfstpt %0\n\tfninit" : "=m"(r) : "m"(a)); \
        return r;                                                                       \
    }
// fninit leaves the control word at 64 bits, to nearest: kNearest64.
X87_OF_TWO(sum, "fadd %%st(1), %%st")
X87_OF_TWO(difference, "fsub %%st(1), %%st")
X87_OF_TWO(product, "fmul %%st(1), %%st")
X87_OF_TWO(quotient, "fdiv %%st(1), %%st")
X87_OF_TWO(angleOf, "fpatan")  // of b by a
X87_OF_TWO(scaled, "fscale")
X87_OF_ONE(root, "fsqrt")
X87_OF_ONE(opposite, "fchs")
X87_OF_ONE(magnitude, "fabs")
X87_OF_ONE(sine, "fsin")
X87_OF_ONE(cosine, "fcos")
X87_OF_ONE(powerLessOne, "f2xm1")
#undef X87_OF_TWO
#undef X87_OF_ONE

float asFloat(const Real80& a)
{
    float r;
    __asm__ volatile("fldt %1\n\tfstps %0" : "=m"(r) : "m"(a));
    return r;
}

double asDouble(const Real80& a)
{
    double r;
    __asm__ volatile("fldt %1\n\tfstpl %0" : "=m"(r) : "m"(a));
    return r;
}

/* frndint, towards zero or to nearest. */
Real80 whole(const Real80& a, bool chopped)
{
    setControl(chopped ? kChopped64 : kNearest64);
    Real80 r;
    __asm__ volatile("fldt %1\n\tfrndint\n\tfstpt %0" : "=m"(r) : "m"(a));
    setControl(kNearest64);
    return r;
}

/* fcom: -1, 0 or 1 as a is below, equal to or above b, 2 for a NaN. */
int order(const Real80& a, const Real80& b)
{
    std::uint16_t word;
    __asm__ volatile("fldt %2\n\tfldt %1\n\tfcompp\n\tfnstsw %0" : "=a"(word) : "m"(a), "m"(b));
    word &= 0x4500;
    return word == 0x4500 ? 2 : word == 0x4000 ? 0 : word == 0x100 ? -1 : 1;
}

/* fldl2e's register. */
Real80 log2OfE()
{
    Real80 r;
    __asm__ volatile("fldl2e\n\tfstpt %0" : "=m"(r));
    return r;
}

/* ---- the comparing ---- */

using nfs::Extended;
using nfs::Register;
using nfs::Tape;

std::string text(double value)
{
    char line[64];
    std::snprintf(line, sizeof line, "%a", value);
    return line;
}

std::string text(const Real80& a)
{
    char line[64];
    std::snprintf(line, sizeof line, "%04x:%016" PRIx64, unsigned(a.head), a.significand);
    return line;
}

bool same(double a, double b)
{
    return std::memcmp(&a, &b, sizeof a) == 0;
}

bool same(const Real80& a, const Real80& b)
{
    return a.significand == b.significand && a.head == b.head;
}

bool zero(double a)
{
    return a == 0;
}

bool zero(const Real80& a)
{
    return a.significand == 0;
}

struct Part
{
    const char* name;
    std::uint64_t compared = 0, wrong = 0, zeros = 0;
    std::string first = {};

    /* The port's answer and the processor's to `what` of the numbers that `of` puts into words. */
    template <typename T, typename Of>
    void check(const char* what, const Of& of, const T& port, const T& pc)
    {
        ++compared;
        if (same(port, pc))
            return;
        if (zero(port) && zero(pc))
            ++zeros;
        else if (wrong++ == 0)
            first = std::string(what) + " of " + of() + ": port " + text(port) + ", x87 " + text(pc);
    }

    bool report() const
    {
        std::printf("%-22s %11" PRIu64 " answers, %" PRIu64 " wrong", name, compared, wrong);
        if (zeros != 0)
            std::printf(", %" PRIu64 " zeros of the other sign", zeros);
        std::printf("\n");
        if (wrong != 0)
            std::printf("    the first: %s\n", first.c_str());
        return wrong == 0;
    }
};

Real80 toReal80(const Register& a)
{
    Real80 r;
    r.significand = a.significand;
    r.head = std::uint16_t((a.significand != 0 ? a.exponent + 63 + 16383 : 0) | (a.negative ? 0x8000 : 0));
    return r;
}

/* ---- the numbers ---- */

std::mt19937_64 s_random;

std::uint64_t below(std::uint64_t limit)
{
    return s_random() % limit;
}

/* Numbers of the race's kinds, and those next to a rounding's edge. */
double number()
{
    const double sign = below(2) != 0 ? -1.0 : 1.0;
    const double any24 = double(0x800000 + below(0x800000));
    switch (below(10))
    {
    case 0:
        return sign * double(below(1000));  // a count
    case 1:
        return sign * double(below(2000)) / 64;  // a short fraction
    case 2:
        return sign * std::ldexp(1.0, int(below(40)) - 20);  // a power of two, and the floats next to it
    case 3:
        return sign * double(std::nextafterf(std::ldexp(1.0f, int(below(40)) - 20), below(2) != 0 ? 0.0f : 1e30f));
    case 4:
        return sign * std::ldexp(any24 * 2 + 1, int(below(24)) - 36);  // a double half way between two floats
    case 5:
        return sign * std::ldexp(double((std::uint64_t(1) << 52) + (s_random() >> 12)), int(below(24)) - 64);
    case 6:
        return sign * std::ldexp(any24, int(below(120)) - 80);  // floats far apart
    default:
        return sign * std::ldexp(any24, int(below(20)) - 32);  // the race's own: 24 bits, middling
    }
}

/* A register: bits at random, or few of them, or next to a tie of one of the roundings. */
Register anyRegister(int spread)
{
    std::uint64_t bits = s_random();
    const int kept = below(2) != 0 ? 24 : 53;
    switch (below(6))
    {
    case 0:
        bits = std::uint64_t(1) << below(64);
        break;
    case 1:
        bits = ~std::uint64_t(0) << below(64);
        break;
    case 2:
        bits = ~std::uint64_t(0) - below(4);
        break;
    case 3:  // on a tie, or one past or before it
        bits = ((bits >> (64 - kept) << 1 | 1) << (63 - kept)) + below(3) - 1;
        break;
    case 4:
        bits &= ~std::uint64_t(0) << below(64);
        break;
    default:
        break;
    }
    Register r;
    r.significand = bits | Register::kTop;
    r.exponent = int(below(2 * spread)) - spread - 63;
    r.negative = below(2) != 0;
    if (below(64) == 0)
        r.significand = 0;
    return r;
}

/* ---- the parts ---- */

/* The register's own operations, in whole numbers. */
bool registers(std::uint64_t steps)
{
    Part part{"whole-number registers"};
    for (std::uint64_t i = 0; i < steps; ++i)
    {
        Register a = anyRegister(160), b = anyRegister(160);
        // Near enough to meet in a sum, at every distance up to one past both registers' ends.
        if (a.significand != 0 && b.significand != 0 && below(4) != 0)
            b.exponent = a.exponent + int(below(262)) - 131;
        if (a.significand != 0 && below(16) == 0)  // near equals
        {
            b.significand = (a.significand + below(3) - 1) | Register::kTop;
            b.exponent = a.exponent;
        }
        if (below(16) == 0)  // a power of two, and what is about half of its last place or of the one below
        {
            a.significand = Register::kTop;
            b.significand = Register::kTop + below(3);
            b.exponent = a.exponent - 62 - int(below(5));
        }
        const Real80 x = toReal80(a), y = toReal80(b);
        const auto of = [&] { return text(x) + " and " + text(y); };
        part.check("the sum", of, toReal80(Register::add(a, b)), sum(x, y));
        part.check("the product", of, toReal80(Register::multiply(a, b)), product(x, y));
        if (b.significand != 0)
            part.check("the quotient", of, toReal80(Register::divide(a, b)), quotient(x, y));
        if (!a.negative)
            part.check("the root", of, toReal80(Register::squareRoot(a)), root(x));
        part.check("the float", of, double(a.toFloat()), double(asFloat(x)));
        part.check("the double", of, a.toDouble(), asDouble(x));
        part.check("the comparison", of, double(Register::order(a, b)), double(order(x, y)));
        part.check("the whole number", of, a.whole(false), asDouble(whole(x, false)));
        part.check("the whole part", of, a.whole(true), asDouble(whole(x, true)));
    }
    return part.report();
}

/* A value as the race has it, and the register a PC has for it. */
struct Both
{
    Extended port;
    Real80 pc;
};

Both given(double value)
{
    const float single = float(value);
    return {double(single) == value ? Extended(single) : Extended(value), loaded(value)};
}

/* What the race does with a value: stores it, compares it, makes it an integer. */
template <typename Of>
void checkUses(Part& part, const char* what, const Of& of, const Both& v, const Both& other)
{
    part.check(what, of, double(float(v.port)), double(asFloat(v.pc)));
    const auto pair = [&] { return text(v.pc) + " and " + text(other.pc); };
    const int port = v.port < other.port ? -1 : v.port > other.port ? 1 : v.port == other.port ? 0 : 2;
    part.check("the comparison", pair, double(port), double(order(v.pc, other.pc)));
    const auto alone = [&] { return text(v.pc); };
    if (below(4) == 0)
        part.check("the double", alone, double(v.port), asDouble(v.pc));
    if (std::fabs(asDouble(v.pc)) < 0x1p30)
    {
        // An integer has no -0: the processor's is made 0.
        const double nearest = asDouble(whole(v.pc, false)) + 0.0;
        part.check("the integer", alone, double(xfp::toInteger<std::int32_t>(v.port)), nearest);
        part.check("the whole part", alone, xfp::chop(v.port).value, asDouble(whole(v.pc, true)));
    }
}

/* Whether the port has an answer for a value: a number in the double's range (game_extended.h, Tape::finite). */
bool answerable(const Both& v)
{
    const double size = std::fabs(asDouble(v.pc));
    return std::isfinite(v.port.value) && (size == 0 || (size > 0x1p-200 && size < 0x1p200));
}

/* Any operation on any of eight values, over and over: errors heaped on errors, ties, near equals. */
bool steps(std::uint64_t count)
{
    Part part{"operations at random"};
    Tape& tape = Tape::s_race;
    tape.rewind();
    tape.replayed = tape.lost = 0;
    constexpr int kValues = 8, kPass = 400;  // a pass's steps fit the tape, as a pass of the race's do
    Both values[kValues];
    static const char* const kNames[] = {"the sum", "the difference", "the product", "the quotient", "the root",
                                         "the opposite", "the magnitude", "the scaled", "the fraction"};
    for (std::uint64_t i = 0; i < count; ++i)
    {
        if (i % kPass == 0)
        {
            if (below(8) == 0)
                tape.rewind();
            for (Both& v : values)
                v = given(number());
        }
        const Both &a = values[below(kValues)], &b = values[below(kValues)];
        Both r;
        int op = int(below(16));
        op = op < 4 ? 0 : op < 7 ? 1 : op < 10 ? 2 : op < 12 ? 3 : op < 15 ? op - 8 : below(2) != 0 ? 7 : 8;
        switch (op)
        {
        case 0:
            r = {xfp::add(a.port, b.port), sum(a.pc, b.pc)};
            break;
        case 1:
            r = {xfp::sub(a.port, b.port), difference(a.pc, b.pc)};
            break;
        case 2:
            r = {xfp::mul(a.port, b.port), product(a.pc, b.pc)};
            break;
        case 3:
            if (b.port.value == 0 || b.pc.significand == 0)
                continue;
            r = {xfp::div(a.port, b.port), quotient(a.pc, b.pc)};
            break;
        case 4:
            if ((a.pc.head & 0x8000) != 0)
                continue;
            r = {xfp::sqrt(a.port), root(a.pc)};
            break;
        case 5:
            r = {xfp::negate(a.port), opposite(a.pc)};
            break;
        case 6:
            r = {xfp::abs(a.port), magnitude(a.pc)};
            break;
        case 7:
        {
            const double by = double(below(9)) - 4;
            r = {xfp::scale(a.port, Extended(by)), scaled(a.pc, loaded(by))};
            break;
        }
        default:
            if (std::fabs(asDouble(a.pc)) > 0x1p52)
                continue;  // the whole part is a double's, as an integer's is
            r = {xfp::fraction(a.port), difference(a.pc, whole(a.pc, true))};
            break;
        }
        const auto of = [&] { return text(a.pc) + " and " + text(b.pc); };
        if (answerable(r))
            checkUses(part, kNames[op], of, r, values[below(kValues)]);
        else
            r = given(number());
        // One in eight goes on as the race's locals do, from a float stored and loaded again; and most values that
        // the port has no bound for (divided by nearly 0) go no further, or in time all would be such.
        if (below(8) == 0 && std::isfinite(asFloat(r.pc)))
            r = given(double(asFloat(r.pc)));
        else if (!std::isfinite(r.port.error) && below(4) != 0)
            r = given(number());
        values[below(kValues)] = r;
    }
    const bool right = part.report() && tape.lost == 0;
    std::printf("    %u answers from the tape, %u lost\n", tape.replayed, tape.lost);
    return right;
}

/* Sums of the race's shape: products, quotients multiplied out again, lengths and what is divided by them. */
bool formulas(std::uint64_t count)
{
    Part part{"formulas"};
    Tape& tape = Tape::s_race;
    tape.replayed = tape.lost = 0;
    const auto add = [](const Both& a, const Both& b) -> Both { return {xfp::add(a.port, b.port), sum(a.pc, b.pc)}; };
    const auto sub = [](const Both& a, const Both& b) -> Both {
        return {xfp::sub(a.port, b.port), difference(a.pc, b.pc)};
    };
    const auto mul = [](const Both& a, const Both& b) -> Both {
        return {xfp::mul(a.port, b.port), product(a.pc, b.pc)};
    };
    const auto div = [](const Both& a, const Both& b) -> Both {
        return {xfp::div(a.port, b.port), quotient(a.pc, b.pc)};
    };
    const auto sqrt = [](const Both& a) -> Both { return {xfp::sqrt(a.port), root(a.pc)}; };
    Both x, y, z, w;
    const auto of = [&] { return text(x.port.value) + ", " + text(y.port.value) + ", " + text(z.port.value) + ", "
                                 + text(w.port.value); };
    const auto check = [&](const char* what, const Both& v, const Both& other) {
        if (answerable(v))
            checkUses(part, what, of, v, other);
    };
    for (std::uint64_t i = 0; i < count; ++i)
    {
        tape.rewind();
        for (Both* const v : {&x, &y, &z, &w})
            *v = given(double(float(number())));
        check("x * y + z", add(mul(x, y), z), w);
        check("x * y * z + w", add(mul(mul(x, y), z), w), x);
        check("x * y - z * w", sub(mul(x, y), mul(z, w)), x);
        if (y.port.value != 0)
        {
            const Both ratio = div(x, y);
            check("x / y", ratio, z);
            check("x / y * y", mul(ratio, y), x);
            check("w + x / y * y", add(w, mul(ratio, y)), z);
            check("w - x / y * z", sub(w, mul(ratio, z)), x);
            // The same with a small part added: next to a tie between two floats, not on it.
            check("w + x / y * y * 2^-24", add(w, mul(mul(ratio, y), given(0x1p-24))), z);
        }
        const Both square = add(add(mul(x, x), mul(y, y)), mul(z, z));
        const Both length = sqrt(square);
        check("the length of (x, y, z)", length, w);
        if (square.port.value > 0)
        {
            check("x / the length", div(x, length), y);
            check("x * (1 / the length)", mul(x, div(given(1.0), length)), y);
        }
    }
    const bool right = part.report() && tape.lost == 0;
    std::printf("    %u answers from the tape, %u lost\n", tape.replayed, tape.lost);
    return right;
}

/* The register behind the race's value. */
Real80 registerOf(const Extended& a)
{
    return toReal80(a.exact() ? Register::from(a.value) : Tape::s_race.replay(a));
}

/* Whether two registers are the same or next to each other. */
bool beside(const Real80& a, const Real80& b)
{
    const auto place = [](const Real80& v) {
        return __int128(v.head & 0x7fff) * Register::kTop + __int128(v.significand & ~Register::kTop);
    };
    const __int128 apart = place(a) - place(b);
    return (a.head >> 15) == (b.head >> 15) && apart >= -1 && apart <= 1;
}

/* fsin and the rest.  The processor's answers are not always the nearest registers: the port's may be the ones next to
 * them, and the floats, which all but never show it, have to be alike. */
bool functions(std::uint64_t count)
{
    Part part{"sine and the others"};
    const Real80 one = loaded(1.0);
    for (std::uint64_t i = 0; i < count; ++i)
    {
        Tape::s_race.rewind();
        double given0 = 0, given1 = 0;
        const auto of = [&] { return text(given0) + ", " + text(given1); };
        const auto check = [&](const char* what, const Extended& port, const Real80& pc) {
            part.check(what, of, double(float(port)), double(asFloat(pc)));
        };
        const auto checkRegister = [&](const char* what, const Extended& port, const Real80& pc) {
            check(what, port, pc);
            const Real80 own = registerOf(port);
            part.check(what, of, beside(own, pc) ? pc : own, pc);
        };
        // An angle within a few turns, one in four next to where a quarter turn ends.
        given0 = std::ldexp(double(s_random() >> 11), -53) * 40 - 20;
        if (below(4) == 0)
            given0 = double(below(17)) * 0x1.921fb54442d18p+0 + (double(below(5)) - 2) * 0x1p-20;
        if (below(2) != 0)
            given0 = double(float(given0));
        checkRegister("the sine", xfp::sin(Extended(given0)), sine(loaded(given0)));
        checkRegister("the cosine", xfp::cos(Extended(given0)), cosine(loaded(given0)));

        given0 = number();
        given1 = number();
        checkRegister("the angle", xfp::atan(Extended(given0), Extended(given1)),
                      angleOf(loaded(given0), loaded(given1)));

        given0 = std::ldexp(double(s_random() >> 11), -52) - 1;
        given1 = 0;
        checkRegister("2 to the power, less 1,", xfp::f2xm1(Extended(given0)), powerLessOne(loaded(given0)));
        // The runtime's acos and exp, step by step: the floats only, for a step may widen the one before's bit.
        const Real80 across = root(difference(one, product(loaded(given0), loaded(given0))));
        check("the arc cosine", xfp::arcCosine(given0),
              difference(loaded(0x1.921fb54442d18p+0), angleOf(across, loaded(given0))));
        given0 *= 20;
        const Real80 binary = product(log2OfE(), loaded(given0)), turns = whole(binary, false);
        const Real80 rest = sum(powerLessOne(difference(binary, turns)), one);
        check("e to the power", xfp::exponent(given0), scaled(rest, turns));
    }
    return part.report();
}

}  // namespace

int main(int argc, char** argv)
{
    const std::uint64_t millions = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 20;
    const std::uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1;
    const std::uint64_t count = millions * 1000000;
    s_random.seed(seed);
    setControl(kNearest64);
    nfs::ExtendedMode::s_on = true;

    bool right = registers(count / 10);
    right = steps(count) && right;
    right = formulas(count / 20) && right;
    right = functions(count / 40) && right;
    std::printf("%s (%" PRIu64 " million steps, seed %" PRIu64 ")\n",
                right ? "all as this processor has them" : "NOT as this processor has them", millions, seed);
    return right ? 0 : 1;
}
