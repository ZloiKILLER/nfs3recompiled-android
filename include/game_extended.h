#ifndef GAME_EXTENDED_H_
#define GAME_EXTENDED_H_

/* The race's arithmetic at either of the two precisions a PC runs it at.
 *
 * The original clears the x87's precision control before a race: 24 bits, what fp:: (game_float.h)
 * gives.  The Modern Patch, from 1.6.0 on, leaves the x87 at its 64 bits: a value on its stack has
 * them all, and is rounded to a float only where the code stores one.  A network race is the same
 * inputs run through the same arithmetic on every machine, so against the Modern Patch the race here
 * has to come out as those 64 bits do, to the last bit of every stored float.
 *
 * nfs::Extended is a value of the x87's stack, and xfp:: the operations on it.  The race's files take
 * them under the names Float and fp (extendedRace(), below, says which precision they run at):
 *
 *  - 24 bits: `value` is what fp:: gives and `error` is 0; nothing else happens.
 *  - 64 bits: the x87 is not emulated.  `value` is the sum, product... in the host's double, 53 bits,
 *    and `error` bounds how far the x87's register can lie from it.  Where the value is stored,
 *    compared or made an integer, both ends of that interval nearly always round to the same answer,
 *    and that is the x87's answer as well.  Where they do not -- a value next to half way between two
 *    floats, a difference of near equals -- the operations it came from are run again from the tape,
 *    in whole numbers and with the register's 64 bits, and the answer is taken from that.
 *
 * Nothing here needs fma, so armeabi-v7a and arm64-v8a do the same work and give the same bits.  fsin,
 * fpatan and f2xm1 are worked out here too (game_extended.cpp): the phone's own sin is not the PC's.
 *
 * A conversion to float is an fstp dword, one to double an fstp qword (rounded to 53 bits): both are
 * explicit, so that the compiler points at every place that would round where the code does not. */

#include <game_float.h>

#include <type_traits>

namespace nfs
{

/* Whether the race runs at the Modern Patch's 64 bits.  Set by the race's thread as a race is entered
 * and left (frontend::gamesession), and only that thread computes in Extended meanwhile. */
struct ExtendedMode
{
    static inline bool s_on = false;
};

/* An x87 register, exactly: significand * 2^exponent, the significand's top bit set, or a zero. */
struct Register
{
    u64 significand = 0;
    s32 exponent = 0;
    bool negative = false;

    static constexpr u64 kTop = u64(1) << 63;

    static constexpr int leadingZeros(u64 value)
    {
        return __builtin_clzll(value);
    }

    /* A finite double, exact. */
    static constexpr Register from(double value)
    {
        const u64 bits = __builtin_bit_cast(u64, value);
        const u32 biased = u32(bits >> 52) & 0x7ff;
        u64 significand = bits & ((u64(1) << 52) - 1);
        if (biased != 0)
            significand |= u64(1) << 52;
        Register r;
        r.negative = (bits >> 63) != 0;
        if (significand == 0)
            return r;
        const int shift = leadingZeros(significand);
        r.significand = significand << shift;
        r.exponent = s32(biased != 0 ? biased : 1) - 1075 - shift;
        return r;
    }

    /* (high:low, and something below when `sticky`) * 2^exponent rounded to 64 bits, to nearest, ties
     * to even. */
    static constexpr Register rounded(bool negative, u64 high, u64 low, bool sticky, s32 exponent)
    {
        Register r;
        r.negative = negative;
        if (high == 0)
        {
            high = low;
            low = 0;
            exponent -= 64;
        }
        if (high == 0)
            return r;
        const int shift = leadingZeros(high);
        if (shift != 0)
        {
            high = high << shift | low >> (64 - shift);
            low <<= shift;
            exponent -= shift;
        }
        exponent += 64;
        const bool half = (low >> 63) != 0;
        const bool rest = (low << 1) != 0 || sticky;
        if (half && (rest || (high & 1) != 0) && ++high == 0)
        {
            high = kTop;
            ++exponent;
        }
        r.significand = high;
        r.exponent = exponent;
        return r;
    }

    static constexpr Register add(Register a, Register b)
    {
        if (a.significand == 0 && b.significand == 0)
        {
            a.negative = a.negative && b.negative;
            return a;
        }
        if (a.significand == 0)
            return b;
        if (b.significand == 0)
            return a;
        if (a.exponent < b.exponent || (a.exponent == b.exponent && a.significand < b.significand))
        {
            const Register larger = b;
            b = a;
            a = larger;
        }
        // a:0 and b:0 shifted down to it, in 128 bits.
        const u32 shift = u32(a.exponent - b.exponent);
        u64 high = 0, low = 0;
        bool sticky = false;
        if (shift == 0)
            high = b.significand;
        else if (shift < 64)
        {
            high = b.significand >> shift;
            low = b.significand << (64 - shift);
        }
        else if (shift == 64)
            low = b.significand;
        else if (shift < 128)
        {
            low = b.significand >> (shift - 64);
            sticky = (b.significand << (128 - shift)) != 0;
        }
        else
            sticky = true;
        s32 exponent = a.exponent - 64;
        if (a.negative == b.negative)
        {
            high += a.significand;
            if (high < a.significand)  // a carry: one bit more
            {
                sticky = sticky || (low & 1) != 0;
                low = low >> 1 | high << 63;
                high = high >> 1 | kTop;
                ++exponent;
            }
            return rounded(a.negative, high, low, sticky, exponent);
        }
        // a:0 - (high:low and a bit): the bit below makes it one less, and something left over.
        const u64 taken = low + (sticky ? 1 : 0);
        const bool wraps = sticky && taken == 0;
        const u64 differenceLow = u64(0) - taken;
        const u64 differenceHigh = a.significand - high - (taken != 0 || wraps ? 1 : 0);
        if (differenceHigh == 0 && differenceLow == 0 && !sticky)
            return Register();  // equal: +0, as to nearest
        return rounded(a.negative, differenceHigh, differenceLow, sticky, exponent);
    }

    static constexpr void product(u64 a, u64 b, u64& high, u64& low)
    {
        const u64 a0 = u32(a), a1 = a >> 32, b0 = u32(b), b1 = b >> 32;
        const u64 p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
        const u64 middle = (p00 >> 32) + u32(p01) + u32(p10);
        low = middle << 32 | u32(p00);
        high = p11 + (p01 >> 32) + (p10 >> 32) + (middle >> 32);
    }

    static constexpr Register multiply(const Register& a, const Register& b)
    {
        const bool negative = a.negative != b.negative;
        u64 high = 0, low = 0;
        product(a.significand, b.significand, high, low);
        return rounded(negative, high, low, false, a.exponent + b.exponent);
    }

    /* a / b, b not a zero. */
    static constexpr Register divide(const Register& a, const Register& b)
    {
        const bool negative = a.negative != b.negative;
        if (a.significand == 0)
            return rounded(negative, 0, 0, false, 0);
        // The quotient's bits from 2^0 down, 67 of them, and whether anything is left.
        u64 rest = a.significand, high = 0, low = 0;
        bool carry = false;
        for (int i = 0; i < 67; ++i)
        {
            const bool bit = carry || rest >= b.significand;
            if (bit)
            {
                rest -= b.significand;
                if (i < 64)
                    high |= kTop >> i;
                else
                    low |= kTop >> (i - 64);
            }
            carry = (rest >> 63) != 0;
            rest <<= 1;
        }
        return rounded(negative, high, low, carry || rest != 0, a.exponent - b.exponent - 127);
    }

    /* The square root of a, which is not below 0. */
    static constexpr Register squareRoot(const Register& a)
    {
        if (a.significand == 0)
            return a;
        // a = (high:low) * 2^exponent with an even exponent.
        u64 high = a.significand, low = 0;
        s32 exponent = a.exponent - 64;
        if ((exponent & 1) != 0)
        {
            low = high << 63;
            high >>= 1;
            ++exponent;
        }
        // The 64 bits of the whole root, two of a's at a time; the rest is under 2^66.
        u64 root = 0, restLow = 0;
        u32 restHigh = 0;
        for (int i = 0; i < 64; ++i)
        {
            restHigh = u32(restHigh << 2 | restLow >> 62);
            restLow = restLow << 2 | high >> 62;
            high = high << 2 | low >> 62;
            low <<= 2;
            const u32 trialHigh = u32(root >> 62);
            const u64 trialLow = root << 2 | 1;
            root <<= 1;
            if (restHigh > trialHigh || (restHigh == trialHigh && restLow >= trialLow))
            {
                restHigh -= trialHigh + (restLow < trialLow ? 1 : 0);
                restLow -= trialLow;
                root |= 1;
            }
        }
        // Past root + 1/2 when the rest is over root; never on it.
        Register r;
        r.significand = root;
        r.exponent = exponent / 2;
        if ((restHigh != 0 || restLow > root) && ++r.significand == 0)
        {
            r.significand = kTop;
            ++r.exponent;
        }
        return r;
    }

    /* Rounded to a format of `kept` bits whose least normal is 2^least: the format's bits as an
     * integer, the exponent's field over the fraction's, without the sign. */
    constexpr u64 packed(int kept, s32 least, s32 most) const
    {
        if (significand == 0)
            return 0;
        const s32 top = exponent + 63;
        const int fraction = kept - 1;
        const u64 infinite = u64(most - least + 2) << fraction;
        if (top > most)
            return infinite;
        const int lost = 64 - kept + (top < least ? least - top : 0);
        if (lost > 64)
            return 0;
        u64 whole = lost == 64 ? 0 : significand >> lost;
        const bool half = (significand >> (lost - 1) & 1) != 0;
        const bool rest = (significand & ((u64(1) << (lost - 1)) - 1)) != 0;
        if (half && (rest || (whole & 1) != 0))
            ++whole;
        // A normal's hidden bit adds one to the field below it; a carry out of the fraction likewise.
        return top < least ? whole : (u64(top - least) << fraction) + whole;
    }

    constexpr float toFloat() const
    {
        return __builtin_bit_cast(float, u32(packed(24, -126, 127)) | (negative ? 0x80000000u : 0u));
    }

    constexpr double toDouble() const
    {
        return __builtin_bit_cast(double, packed(53, -1022, 1023) | (negative ? kTop : 0));
    }

    /* -1, 0 or 1 as a is below, equal to or above b. */
    static constexpr int order(const Register& a, const Register& b)
    {
        const int signA = a.significand == 0 ? 0 : a.negative ? -1 : 1;
        const int signB = b.significand == 0 ? 0 : b.negative ? -1 : 1;
        if (signA != signB)
            return signA < signB ? -1 : 1;
        if (signA == 0)
            return 0;
        if (a.exponent != b.exponent)
            return a.exponent < b.exponent ? -signA : signA;
        if (a.significand != b.significand)
            return a.significand < b.significand ? -signA : signA;
        return 0;
    }

    /* To a whole number, as a double, which holds it where an integer does: towards zero, or to
     * nearest, ties to even. */
    constexpr double whole(bool chopped) const
    {
        if (exponent >= 0 || significand == 0)
            return toDouble();
        const u32 lost = u32(-exponent);
        if (lost > 64)
            return negative ? -0.0 : 0.0;
        u64 kept = lost == 64 ? 0 : significand >> lost;
        const bool half = (significand >> (lost - 1) & 1) != 0;
        const bool rest = (significand & ((u64(1) << (lost - 1)) - 1)) != 0;
        if (!chopped && half && (rest || (kept & 1) != 0))
            ++kept;
        return negative ? -double(kept) : double(kept);
    }
};

struct Tape;

template <typename T>
struct MemoryAccessor;  // lib/app.h

/* A value on the x87's stack. */
struct Extended
{
    /* Where the value came from: a float or a double the code loaded, exact as it stands, or (from
     * kFirstStep) the tape's step that made it. */
    static constexpr u32 kSingle = 0, kDouble = 1, kFirstStep = 2;

    double value = 0;
    double error = 0;  // how far from `value` the register can be, in 2^-53ths
    u32 from = kSingle;

    constexpr Extended() = default;
    constexpr Extended(double value, double error, u32 from) : value(value), error(error), from(from) {}

    /* fld, fild.  A 64-bit integer does not fit a double: none is loaded so. */
    template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T>>>
    constexpr Extended(T number) : value(double(number)), from(std::is_same_v<T, float> || sizeof(T) <= 2 ? kSingle : kDouble)
    {
        static_assert(std::is_floating_point_v<T> || sizeof(T) <= 4, "a 64-bit integer is not exact in a double");
    }

    /* fld of the arena's (App::getMemory). */
    template <typename T>
    Extended(const MemoryAccessor<T>& at) : Extended(static_cast<T>(at)) {}

    /* Whether `value` is the register's own. */
    constexpr bool exact() const { return error == 0; }

    explicit inline operator float() const;   // fstp dword
    explicit inline operator double() const;  // fstp qword
};

/* The last operations of a race at 64 bits, enough of them to run any value still in a local again. */
struct Tape
{
    enum class Op : u8
    {
        Add,
        Sub,
        Mul,
        Div,
        Sqrt,
        Negate,
        Absolute,
        Pair,   // a + b as they stand: a register's 64 bits in two doubles
        Known,  // worked out already: `registers`
    };

    struct Step
    {
        double a = 0, b = 0;
        u32 fromA = 0, fromB = 0;
        Op op = Op::Add;
    };

    static constexpr u32 kSteps = 1024;

    /* Twice the bound the two roundings (a double's 2^-53 and the register's 2^-64) give: an end of the
     * interval is itself rounded to a double, and must not land on a tie the register may lie past. */
    static constexpr double kReach = 0x1p-52 * 1.01;

    u32 next = Extended::kFirstStep;
    u32 replayed = 0;  // answers taken from the tape
    u32 lost = 0;      // of them, those whose step the tape had no more
    Step steps[kSteps] = {};
    Register registers[kSteps] = {};

    /* The tape from its start, before `next` can come round: between a race's passes, when no value is
     * held. */
    constexpr void rewind() { next = Extended::kFirstStep; }

    constexpr Extended record(Op op, double value, double error, const Extended& a, const Extended& b)
    {
        const u32 place = next++;
        Step& step = steps[place % kSteps];
        step.a = a.value;
        step.b = b.value;
        step.fromA = a.from;
        step.fromB = b.from;
        step.op = op;
        return Extended(value, error, place);
    }

    static constexpr double magnitude(double value) { return value < 0 ? -value : value; }

    constexpr Extended sum(Op op, const Extended& a, const Extended& b)
    {
        const double other = op == Op::Sub ? -b.value : b.value;
        const double value = a.value + other;
        // Exact if taking either off leaves the other: the larger's is Dekker's proof.  Sums of floats
        // mostly are, and lie on a tie between two floats too often to be sent to the tape.  With an
        // operand that is not the register's own the register may lie just off such a tie: the sum has
        // the bound of any other then, for kReach to tell the two apart.
        const bool exact = value - a.value == other && value - other == a.value;
        if (exact && a.error == 0 && b.error == 0)
            return Extended(value, 0, Extended::kDouble);
        return record(op, value, a.error + b.error + magnitude(value), a, b);
    }

    constexpr Extended add(const Extended& a, const Extended& b) { return sum(Op::Add, a, b); }
    constexpr Extended sub(const Extended& a, const Extended& b) { return sum(Op::Sub, a, b); }

    constexpr Extended mul(const Extended& a, const Extended& b)
    {
        const double value = a.value * b.value;
        if (a.from == Extended::kSingle && b.from == Extended::kSingle)
            return Extended(value, 0, Extended::kDouble);  // 24 bits by 24
        double error = magnitude(value);
        if (a.error != 0)
            error += magnitude(b.value) * a.error;
        if (b.error != 0)
            error += magnitude(a.value) * b.error + a.error * b.error * 0x1p-53;
        return record(Op::Mul, value, error, a, b);
    }

    constexpr Extended div(const Extended& a, const Extended& b)
    {
        const double value = a.value / b.value;
        double error = magnitude(value);
        if (a.error != 0 || b.error != 0)
        {
            const double size = magnitude(b.value);
            // A divisor known to 20 bits or less: no bound worth having, the tape's answer.
            error = b.error * 0x1p-33 < size ? (error + (a.error + error * b.error) / size) * (1 + 0x1p-19)
                                             : std::numeric_limits<double>::infinity();
        }
        return record(Op::Div, value, error, a, b);
    }

    Extended sqrt(const Extended& a)
    {
        double value = std::sqrt(a.value);
        double error = value;
        if (a.error != 0)
        {
            const bool bounded = a.error * 0x1p-33 < a.value;
            // Next to 0 the double may be below it where the register is not: the tape's answer.
            if (!bounded && magnitude(a.value) <= a.error * kReach)
                value = 0;
            error = bounded ? value + a.error / value : std::numeric_limits<double>::infinity();
        }
        return record(Op::Sqrt, value, error, a, Extended());
    }

    constexpr Extended negate(const Extended& a)
    {
        if (a.error == 0)
            return Extended(-a.value, 0, a.from);
        return record(Op::Negate, -a.value, a.error, a, Extended());
    }

    constexpr Extended absolute(const Extended& a)
    {
        const double value = __builtin_fabs(a.value);
        if (a.error == 0)
            return Extended(value, 0, a.from);
        return record(Op::Absolute, value, a.error, a, Extended());
    }

    /* The register high + low, 64 bits in all. */
    constexpr Extended pair(double high, double low)
    {
        if (low == 0)
            return Extended(high, 0, Extended::kDouble);
        return record(Op::Pair, high, magnitude(high), Extended(high), Extended(low));
    }

    /* The x87's register for `value` made by step `from`. */
    constexpr Register registerOf(double value, u32 from)
    {
        if (from < Extended::kFirstStep)
            return Register::from(value);
        if (next - from > kSteps)
        {
            ++lost;
            return Register::from(value);
        }
        Step& step = steps[from % kSteps];
        Register& result = registers[from % kSteps];
        if (step.op == Op::Known)
            return result;
        const Register a = registerOf(step.a, step.fromA);
        Register b;
        if (step.op <= Op::Div)
            b = registerOf(step.b, step.fromB);
        switch (step.op)
        {
        case Op::Sub:
            b.negative = !b.negative;
            result = Register::add(a, b);
            break;
        case Op::Mul:
            result = Register::multiply(a, b);
            break;
        case Op::Div:
            result = Register::divide(a, b);
            break;
        case Op::Sqrt:
            result = Register::squareRoot(a);
            break;
        case Op::Negate:
            result = a;
            result.negative = !result.negative;
            break;
        case Op::Absolute:
            result = a;
            result.negative = false;
            break;
        case Op::Pair:
            result = Register::add(a, Register::from(step.b));
            break;
        default:
            result = Register::add(a, b);
            break;
        }
        step.op = Op::Known;
        return result;
    }

    constexpr Register replay(const Extended& a)
    {
        ++replayed;
        return registerOf(a.value, a.from);
    }

    /* Whether the value is a number the tape can answer for: past a double's range (which the x87's is
     * wider than) and with a NaN it cannot, nor does the game get there but by a division by 0. */
    static constexpr bool finite(double value) { return value - value == 0; }

    /* fstp dword. */
    constexpr float toFloat(const Extended& a)
    {
        const double reach = a.error * kReach;
        const float below = float(a.value - reach);
        if (a.error == 0 || !finite(a.value) || (below == float(a.value + reach) && below != 0)) [[likely]]
            return float(a.value);
        return replay(a).toFloat();
    }

    /* fstp qword: between two doubles as often as not, so always from the tape. */
    constexpr double toDouble(const Extended& a)
    {
        return a.error == 0 || !finite(a.value) ? a.value : replay(a).toDouble();
    }

    /* fcom: -1, 0, 1, or 2 with a NaN. */
    constexpr int order(const Extended& a, const Extended& b)
    {
        const double difference = a.value - b.value;
        const double reach = (a.error + b.error) * kReach;
        if (reach == 0 || magnitude(difference) > reach || !finite(a.value) || !finite(b.value)) [[likely]]
            return a.value == b.value ? 0 : a.value > b.value ? 1 : a.value < b.value ? -1 : 2;
        return Register::order(replay(a), replay(b));
    }

    /* frndint, towards zero or to nearest: a whole number, exact. */
    double whole(const Extended& a, bool chopped)
    {
        if (a.error != 0 && finite(a.value))
        {
            const double reach = a.error * kReach;
            const double below = chopped ? std::trunc(a.value - reach) : std::nearbyint(a.value - reach);
            const double above = chopped ? std::trunc(a.value + reach) : std::nearbyint(a.value + reach);
            if (below != above || std::signbit(below) != std::signbit(above))
                return replay(a).whole(chopped);
        }
        return chopped ? std::trunc(a.value) : std::nearbyint(a.value);
    }

    static Tape s_race;
};

inline Tape Tape::s_race;

inline Extended::operator float() const
{
    return error == 0 ? float(value) : Tape::s_race.toFloat(*this);
}

inline Extended::operator double() const
{
    return error == 0 ? value : Tape::s_race.toDouble(*this);
}

/* What a helper that the race and the drawing both call hands back.  The race takes it as an Extended;
 * the drawing, whose files keep fp:: and doubles, as the double it always was. */
struct ExtendedResult : Extended
{
    constexpr ExtendedResult(const Extended& a) : Extended(a) {}
    constexpr operator double() const { return value; }
};

}  // namespace nfs

/* The race's operations: fp::'s names, on Extended. */
namespace xfp
{

using nfs::Extended;
using nfs::ExtendedMode;
using nfs::Tape;

/* What fp:: gives, a double of 24 bits, as the race's value. */
constexpr Extended plain(double value)
{
    return Extended(value, 0, Extended::kDouble);
}

inline Extended add(const Extended& a, const Extended& b)
{
    return ExtendedMode::s_on ? Tape::s_race.add(a, b) : plain(fp::add(a.value, b.value));
}

inline Extended sub(const Extended& a, const Extended& b)
{
    return ExtendedMode::s_on ? Tape::s_race.sub(a, b) : plain(fp::sub(a.value, b.value));
}

inline Extended mul(const Extended& a, const Extended& b)
{
    return ExtendedMode::s_on ? Tape::s_race.mul(a, b) : plain(fp::mul(a.value, b.value));
}

inline Extended div(const Extended& a, const Extended& b)
{
    return ExtendedMode::s_on ? Tape::s_race.div(a, b) : plain(fp::div(a.value, b.value));
}

inline Extended sqrt(const Extended& a)
{
    return ExtendedMode::s_on ? Tape::s_race.sqrt(a) : plain(fp::sqrt(a.value));
}

/* fchs and fabs, exact. */
inline Extended negate(const Extended& a)
{
    return Tape::s_race.negate(a);
}

inline Extended abs(const Extended& a)
{
    return Tape::s_race.absolute(a);
}

/* fcom's status word (fp::compare). */
inline nfs::u16 compare(const Extended& a, const Extended& b)
{
    if (a.error == 0 && b.error == 0)
        return fp::compare(a.value, b.value);
    switch (Tape::s_race.order(a, b))
    {
    case 0:
        return 0x4000;
    case 1:
        return 0;
    case -1:
        return 0x100;
    default:
        ++nfs::FloatEnv::s_unordered;
        return 0x4500;
    }
}

/* fistp (fp::toInteger). */
template <typename Int>
inline Int toInteger(const Extended& a)
{
    return fp::toInteger<Int>(a.error == 0 ? a.value : Tape::s_race.whole(a, false));
}

/* The runtime's __CHP (0x4dfd56): frndint towards zero. */
inline Extended chop(const Extended& a)
{
    return plain(a.error == 0 ? std::trunc(a.value) : Tape::s_race.whole(a, true));
}

/* fsin, fcos, fpatan (`b` by `a`, as fp::atan has them) and f2xm1. */
Extended sin(const Extended& a);
Extended cos(const Extended& a);
Extended atan(const Extended& a, const Extended& b);
Extended f2xm1(const Extended& a);

/* fscale: `a` by 2 to the whole part of `b`. */
Extended scale(const Extended& a, const Extended& b);

/* fprem by 1: what is left of `a` past its whole part. */
Extended fraction(const Extended& a);

/* The runtime's exp (0x4f8116) and acos of a double. */
Extended exponent(double power);
Extended arcCosine(double cosine);

}  // namespace xfp

namespace nfs
{

inline Extended operator-(const Extended& a) { return xfp::negate(a); }

/* The comparisons as a jump after fcom takes them: a NaN is neither above, below nor equal. */
inline bool operator==(const Extended& a, const Extended& b) { return xfp::compare(a, b) == 0x4000; }
inline bool operator!=(const Extended& a, const Extended& b) { return xfp::compare(a, b) != 0x4000; }
inline bool operator>(const Extended& a, const Extended& b) { return xfp::compare(a, b) == 0; }
inline bool operator<(const Extended& a, const Extended& b) { return xfp::compare(a, b) == 0x100; }
inline bool operator>=(const Extended& a, const Extended& b) { return (xfp::compare(a, b) & 0x100) == 0; }
inline bool operator<=(const Extended& a, const Extended& b)
{
    const u16 word = xfp::compare(a, b);
    return word == 0x4000 || word == 0x100;
}

}  // namespace nfs

#endif /* !GAME_EXTENDED_H_ */
