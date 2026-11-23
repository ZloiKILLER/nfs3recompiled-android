#include "game_numbers.h"
#include "native_arena.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>

/* The game's own numbers (game_numbers.h): each algorithm as the original C library made it, so that every result
 * -- every digit, every bit, the order of equal elements -- is the one a recorded race was made with. */

namespace nfs3hp
{
namespace numbers
{

namespace
{

using nfs::u16;
using nfs::u32;
using nfs::u64;
using nfs::u8;
using nfs::s32;

// The runtime's errno values the maths set.
constexpr u32 kEDOM = 13, kERANGE = 14;

bool positive(u32 value)
{
    return s32(value) > 0;
}

u32 dwordAt(const u8* p)
{
    u32 value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

void setDwordAt(u8* p, u32 value)
{
    std::memcpy(p, &value, sizeof value);
}

u16 wordAt(const u8* p)
{
    u16 value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

void setWordAt(u8* p, u16 value)
{
    std::memcpy(p, &value, sizeof value);
}

}  // namespace

/* ---- rand and srand: the generator keeps one seed for each game thread, 1 at its start. ---- */

u32& seed()
{
    thread_local u32 s_seed = 1;
    return s_seed;
}

u32 rand()
{
    const u32 next = seed() * 0x41c64e6d + 0x3039;
    seed() = next;
    return next >> 16 & 0x7fff;
}

u32 srand(u32 value)
{
    const u32 old = seed();
    seed() = value;
    return old;
}

/* ---- qsort and bsearch: the original's own, the same comparisons in the same order. ---- */

namespace
{

/* byteswap's exchange of `size` bytes at p and q: a dword at a time, then a byte -- q read, then p, p written,
 * then q. */
void exchange(nfs::App* app, u32 p, u32 q, u32 size)
{
    for (u32 i = size >> 2; i != 0; --i, p += 4, q += 4)
    {
        const u32 fromQ = arena::at(app, q);
        const u32 fromP = arena::at(app, p);
        arena::put(app, p, fromQ);
        arena::put(app, q, fromP);
    }
    for (u32 i = size & 3; i != 0; --i, ++p, ++q)
    {
        const u8 fromQ = arena::byte(app, q);
        const u8 fromP = arena::byte(app, p);
        arena::putByte(app, p, fromQ);
        arena::putByte(app, q, fromP);
    }
}

/* med3's choice of a, b and c: the median by the caller's comparison. */
u32 median(Compare compare, void* context, u32 a, u32 b, u32 c)
{
    const bool aAbove = compare(context, a, b) > 0;
    const s32 r = compare(context, a, c);
    if (aAbove ? r <= 0 : r >= 0)
        return a;
    return (compare(context, b, c) <= 0) == aAbove ? c : b;
}

}  // namespace

void qsort(nfs::App* app, u32 base, u32 n, const u32 size, u32 pivotCopy, Compare compare, void* context)
{
    const int swaptype = ((base | size) & 3) != 0 ? 2 : size > 4 ? 1 : 0;
    auto swap = [&](u32 p, u32 q) {
        if (swaptype != 0)
        {
            exchange(app, p, q, size);
        }
        else
        {
            const u32 t = arena::at(app, p);
            arena::put(app, p, arena::at(app, q));
            arena::put(app, q, t);
        }
    };
    u32 laterBase[32], laterCount[32];  // the larger parts, for later: the original's 32
    unsigned later = 0;
    for (;;)
    {
        if (n > 1 && n < 16)
        {
            const u32 end = base + n * size;
            for (u32 shell = 3 * size; s32(shell) > 0; shell -= 2 * size)
                for (u32 p1 = base + shell; p1 < end; p1 += shell)
                    for (u32 p2 = p1; p2 > base; p2 -= shell)
                    {
                        if (compare(context, p2 - shell, p2) <= 0)
                            break;
                        swap(p2, p2 - shell);
                    }
        }
        else if (n >= 16)
        {
            u32 mid = base + (n >> 1) * size;
            if (n > 29)
            {
                u32 p1 = base;
                u32 p2 = base + (n - 1) * size;
                if (n > 42)
                {
                    const u32 s = (n >> 3) * size;
                    p1 = median(compare, context, p1, p1 + s, p1 + 2 * s);
                    mid = median(compare, context, mid - s, mid, mid + s);
                    p2 = median(compare, context, p2 - 2 * s, p2 - s, p2);
                }
                mid = median(compare, context, p1, mid, p2);
            }
            u32 pivot = base;
            if (swaptype != 0)
            {
                swap(base, mid);
            }
            else
            {
                pivot = pivotCopy;
                arena::put(app, pivotCopy, arena::at(app, mid));
            }
            u32 pa = base, pb = base;
            u32 pc = base + (n - 1) * size, pd = pc;
            u32 count = n;
            for (;;)
            {
                for (; count != 0; pb += size, --count)
                {
                    const s32 r = compare(context, pb, pivot);
                    if (r > 0)
                        break;
                    if (r == 0)
                    {
                        swap(pa, pb);
                        pa += size;
                    }
                }
                for (; count != 0; pc -= size, --count)
                {
                    const s32 r = compare(context, pc, pivot);
                    if (r < 0)
                        break;
                    if (r == 0)
                    {
                        swap(pc, pd);
                        pd -= size;
                    }
                }
                if (count == 0)
                    break;
                swap(pb, pc);
                pb += size;
                if (--count == 0)
                    break;
                pc -= size;
                --count;
            }
            // The equal ones from both ends into the middle.
            const u32 pn = base + n * size;
            u32 moved = s32(pa - base) < s32(pb - pa) ? pa - base : pb - pa;
            if (moved != 0)
                exchange(app, base, pb - moved, moved);
            moved = std::min(pd - pc, pn - pd - size);
            if (moved != 0)
                exchange(app, pb, pn - moved, moved);
            // The smaller part now, the larger later.
            const u32 below = pb - pa, above = pd - pc;
            if (above >= below)
            {
                laterBase[later] = pn - above;
                laterCount[later] = above / size;
                n = below / size;
                ++later;
                continue;
            }
            if (below > size)
            {
                laterBase[later] = base;
                laterCount[later] = below / size;
                n = above / size;
                base = pn - above;
                ++later;
                continue;
            }
        }
        if (later == 0)
            break;
        --later;
        base = laterBase[later];
        n = laterCount[later];
    }
}

u32 bsearch(u32 key, u32 base, u32 count, u32 size, Compare compare, void* context)
{
    u32 found = 0;
    if (count != 0)
    {
        u32 low = base, high = base + (count - 1) * size;
        s32 r = 1;
        while (low < high)
        {
            const u32 mid = low + (high - low) / size / 2 * size;
            r = compare(context, key, mid);
            if (r == 0)
            {
                found = mid;
                break;
            }
            if (r < 0)
                high = mid;
            else
                low = mid + size;
        }
        if (r != 0 && low == high)
            found = compare(context, key, high) == 0 ? high : 0;
    }
    return found;
}

/* ---- The x87's arithmetic under a control word: at 53 or 64 bits a double's, at 24 rounded to a float's
 * significand in the word's mode. ---- */

namespace
{

struct Arithmetic
{
    u16 control;

    unsigned rc() const { return control >> 10 & 3; }

    double rounded(double value, nfs::FloatEnv::Rounded op, double a, double b) const
    {
        if ((control >> 8 & 3) != 0)
            return value;
        if (rc() == 0)
            return fp::single(value, op, a, b);
        u64 bits;
        std::memcpy(&bits, &value, sizeof bits);
        if ((bits << 1) == 0)
            return value;  // either zero
        return nfs::FloatEnv::roundSingleSlow(value, op, a, b, rc());
    }
    double add(double a, double b) const { return rounded(a + b, nfs::FloatEnv::Rounded::Add, a, b); }
    double sub(double a, double b) const { return rounded(a - b, nfs::FloatEnv::Rounded::Sub, a, b); }
    double mul(double a, double b) const { return rounded(a * b, nfs::FloatEnv::Rounded::Mul, a, b); }
    double sqrt(double a) const { return rounded(std::sqrt(a), nfs::FloatEnv::Rounded::Sqrt, a, 0.0); }
    // frndint, in the word's mode.
    double rndint(double a) const
    {
        switch (rc())
        {
        case 0:
            return std::nearbyint(a);
        case 1:
            return std::floor(a);
        case 2:
            return std::ceil(a);
        default:
            return std::trunc(a);
        }
    }
};

/* sahf's carry and zero: C0 and C3. */
constexpr u16 kC0 = 0x100, kC3 = 0x4000;

/* The status word `status` after fcom of a and b: its C3, C2 and C0 that comparison's, the rest as it was. */
u16 compared(u16 status, double a, double b)
{
    return u16((status & ~0x4500) | fp::compare(a, b));
}

}  // namespace

/* ---- Decimal text to a double: the number's first 19 significant digits made binary in 96 bits, normalized to a
 * long double, then scaled by powers of ten. ---- */

namespace
{

nfs::Float80 longDouble(u32 low, u32 high, u16 exponent)
{
    return nfs::Float80(nfs::Float80Data{u16(low), u16(low >> 16), u16(high), u16(high >> 16), exponent});
}

/* 96 bits, high:middle:low, shifted left by one: the carry out. */
bool shift96(u32& high, u32& middle, u32& low)
{
    const bool carry = high >> 31;
    high = high << 1 | middle >> 31;
    middle = middle << 1 | low >> 31;
    low <<= 1;
    return carry;
}

/* 96 bits added to 96: the carry out. */
bool add96(u32& high, u32& middle, u32& low, u32 high2, u32 middle2, u32 low2)
{
    const u64 l = u64(low) + low2;
    const u64 m = u64(middle) + middle2 + (l >> 32);
    const u64 h = u64(high) + high2 + (m >> 32);
    low = u32(l);
    middle = u32(m);
    high = u32(h);
    return (h >> 32) != 0;
}

/* The 96 bits `high`:`middle`:`low`, exponent `exponent`, shifted up until the top one is set, then rounded to 64
 * by the low dword's top bit.  The exponent; 0 for no bits at all. */
u32 normalize(u32& high, u32& middle, u32& low, u32& exponent)
{
    if ((middle | high | low) == 0)
        return 0;
    for (int i = 0; i < 2; ++i)
        if (high == 0)
        {
            high = middle;
            middle = low;
            low = 0;
            exponent -= 0x20;
        }
    while (!(high & 0x80000000))
    {
        --exponent;
        shift96(high, middle, low);
    }
    const u32 round = low >> 31;
    low <<= 1;
    if (round)
    {
        const u64 m = u64(middle) + round;
        const u64 h = u64(high) + (m >> 32);
        middle = u32(m);
        high = u32(h);
        if (h >> 32)
        {
            high = high >> 1 | 0x80000000;
            ++exponent;
        }
    }
    return exponent;
}

/* The decimal `digits` as a long double: an integer, 96 bits of it, normalized. */
nfs::Float80 digitsToLongDouble(const std::string& digits)
{
    u32 high = 0, middle = 0, low = 0;
    for (const char c : digits)
    {
        // Times 10: times 4, plus itself, times 2.
        const u32 h = high, m = middle, l = low;
        shift96(high, middle, low);
        shift96(high, middle, low);
        add96(high, middle, low, h, m, l);
        shift96(high, middle, low);
        add96(high, middle, low, 0, 0, u32(c) & 0xf);
    }
    u32 exponent = 0x405e;
    const u32 normal = normalize(high, middle, low, exponent);
    return longDouble(middle, high, u16(normal));
}

/* 10 to the 1, 2, 4, 8 ... 8192 as long doubles: mantissa and exponent. */
struct Power
{
    u64 mantissa;
    u16 exponent;
};
constexpr Power kPowersOfTen[14] = {
    {0xa000000000000000ull, 0x4002}, {0xc800000000000000ull, 0x4005}, {0x9c40000000000000ull, 0x400c},
    {0xbebc200000000000ull, 0x4019}, {0x8e1bc9bf04000000ull, 0x4034}, {0x9dc5ada82b70b59eull, 0x4069},
    {0xc2781f49ffcfa6d5ull, 0x40d3}, {0x93ba47c980e98ce0ull, 0x41a8}, {0xaa7eebfb9df9de8eull, 0x4351},
    {0xe319a0aea60e91c7ull, 0x46a3}, {0xc976758681750c17ull, 0x4d48}, {0x9e8b3b5dc53d5de5ull, 0x5a92},
    {0xc46052028a20979bull, 0x7525}, {0x8000000000000000ull, 0x7fff},
};

nfs::Float80 powerOfTen(unsigned index)
{
    const Power& p = kPowersOfTen[index];
    return longDouble(u32(p.mantissa), u32(p.mantissa >> 32), p.exponent);
}

/* `value` times 10 to the `n` -- 0x2000 at most -- by the table's powers of 10^2^n, each product a double's. */
void scalePowers(nfs::Float80& value, u32 n)
{
    if (s32(n) >= 0x2000)
        n = 0x2000;
    for (unsigned i = 0; s32(n) > 0; ++i)
    {
        if (n & 1)
        {
            const nfs::Float a = nfs::Float(value);
            const nfs::Float b = nfs::Float(powerOfTen(i));
            value = nfs::Float(a * b);
        }
        n = u32(s32(n) >> 1);
    }
}

/* `value` times 10 to the `n`, over it for a negative one. */
void scaleBy(nfs::Float80& value, u32 n)
{
    nfs::Float80 power = longDouble(0, 0x80000000, 0x3fff);
    const bool divide = s32(n) < 0;
    scalePowers(power, divide ? 0 - n : n);
    const nfs::Float a = nfs::Float(value);
    const nfs::Float b = nfs::Float(power);
    value = nfs::Float(divide ? a / b : a * b);
}

}  // namespace

void scale10(nfs::Float80& value, u32 n)
{
    if (s32(n) > 0x1000)
    {
        scaleBy(value, 0x1000);
        n -= 0x1000;
    }
    else if (s32(n) < -0x1000)
    {
        scaleBy(value, 0xfffff000);
        n += 0x1000;
    }
    if (n == 0)
        return;
    scaleBy(value, n);
}

namespace
{

/* The number at `s` as a long double, from its first 19 significant digits; the end of it into `stop`.  0 for no
 * digits (the long double 0), 3 for a number too big for a double, 2 for one too small, 1 for any other. */
u32 textToLongDouble(const char* s, const char*& stop, nfs::Float80& value)
{
    const char* p = s;
    stop = s;
    auto isDigit = [](u8 c) { return c >= '0' && c <= '9'; };
    u8 c = u8(*p);
    for (; c == ' ' || (c >= 9 && c <= 0xd); c = u8(*++p))
    {
    }
    const bool negative = c == '-';
    if (c == '+' || c == '-')
        ++p;
    std::string digits;  // the significant ones, 19 at most
    u32 count = 0, fraction = 0;
    bool point = false, any = false, significant = false;
    for (;;)
    {
        c = u8(*p++);
        if (c == '.')
        {
            if (point)
                break;
            point = true;
            continue;
        }
        if (!isDigit(c))
            break;
        if (point)
            ++fraction;
        significant = significant || c != '0';
        if (significant)
        {
            if (s32(count) < 0x13)
                digits += char(c);
            ++count;
        }
        any = true;
    }
    u32 exponent = 0;
    if (any)
    {
        if (c == 'e' || c == 'E')
        {
            const char* const e = p - 1;
            const u8 sign = u8(*p);
            if (sign == '+' || sign == '-')
                ++p;
            bool exponentDigits = false;
            for (; isDigit(c = u8(*p)); ++p)
            {
                if (s32(exponent) < 0x3e8)
                    exponent = exponent * 10 + c - 0x30;
                exponentDigits = true;
            }
            if (sign == '-')
                exponent = 0 - exponent;
            if (!exponentDigits)
                p = e;
        }
        else
            --p;
        stop = p;
    }
    exponent -= fraction;
    if (s32(count) > 0x13)
    {
        exponent += count - 0x13;
        count = 0x13;
    }
    while (s32(count) > 0 && digits[count - 1] == '0')
    {
        ++exponent;
        --count;
    }
    if (count == 0)
    {
        value = longDouble(0, 0, 0);
        return 0;
    }
    digits.resize(count);
    nfs::Float80 number = digitsToLongDouble(digits);
    if (exponent != 0)
        scale10(number, exponent);
    if (negative)
        number.data.data5 |= 0x8000;
    value = number;
    const u32 magnitude = exponent + count - 1;
    if (s32(magnitude) > 0x134)
        return 3;
    if (s32(magnitude) < -0x134)
        return 2;
    return 1;
}

}  // namespace

double strtod(const char* s, const char** stop, bool* range)
{
    const char* stopped = s;
    nfs::Float80 number;
    const u32 kind = textToLongDouble(s, stopped, number);
    if (stop != nullptr)
        *stop = stopped;
    bool outOfRange = false;
    double d = 0;
    if (kind != 0)
    {
        auto highOf = [](double v) {
            u64 bits;
            std::memcpy(&bits, &v, sizeof bits);
            return u32(bits >> 32);
        };
        const u32 e = number.data.data5 & 0x7fff;
        if (e >= 0x43ff)
        {
            outOfRange = true;
            d = (number.data.data5 & 0x8000) ? -std::numeric_limits<double>::infinity()
                                             : std::numeric_limits<double>::infinity();
        }
        else
        {
            d = double(nfs::Float(number));
            if (e >= 0x3bcd && kind == 3)
                outOfRange = true;
            else
                outOfRange = !((highOf(d) >> 16) & 0x7ff0);
        }
    }
    if (range != nullptr)
        *range = outOfRange;
    return d;
}

u32 atoi(const char* string)
{
    const u8* at = reinterpret_cast<const u8*>(string);
    while ((*at >= 9 && *at <= 13) || *at == 32)
        ++at;
    const u8 sign = *at;
    if (sign == '+' || sign == '-')
        ++at;
    u32 value = 0;
    for (; *at >= '0' && *at <= '9'; ++at)
        value = value * 10 + *at - '0';
    return sign == '-' ? 0 - value : value;
}

u32 floatBitsOf(u64 bits)
{
    if (!(u32(bits >> 32) & 0x7ff00000))
        return 0;
    const u32 sign = u32(bits >> 63) << 31;
    const u64 shifted = (bits << 1) + 0x20000000;
    const u32 high = u32(shifted >> 32);
    if (high == 0 || high >= 0x8fe00000)
        return 0x7f800000 | sign;
    if (high < 0x70200000)
        return 0;
    return u32(((u64(high - 0x70000000) << 32 | u32(shifted)) << 2) >> 32) | sign;
}

/* ---- A double's decimal text, for %e, %f and %g: the long double's digits eight at a time, rounded to what is
 * asked and laid out. ---- */

namespace
{

// The CVT its callers hand the digits' routine: dwords at these offsets.
constexpr u32 kCvtDigits = 0, kCvtScale = 4, kCvtFlags = 8, kCvtExpChar = 0xc, kCvtExpWidth = 0x10, kCvtSign = 0x14;
constexpr u32 kCvtN1 = 0x18, kCvtNZ1 = 0x1c, kCvtN2 = 0x20, kCvtNZ2 = 0x24, kCvtExtra = 0x28;

/* A long double's ten bytes as the x87 loads and stores them. */
struct Bytes80
{
    u8 b[10];
};

nfs::Float load80(const Bytes80& value)
{
    nfs::Float80Data data;
    std::memcpy(&data, value.b, sizeof data);
    return double(nfs::Float80(data));
}

void store80(Bytes80& to, nfs::Float value)
{
    nfs::Float80 f80value(value);
    std::memcpy(to.b, &f80value.data, sizeof(nfs::Float80Data));
}

/* 1e8, as the long double the code builds. */
void hundredMillion(Bytes80& to)
{
    setWordAt(to.b + 8, 0x4019);
    setDwordAt(to.b + 4, 0xbebc2000);
    setDwordAt(to.b, 0);
}

/* The class of the long double: 0 zero, 1 normal, 2 NaN, 3 infinity, 4 denormal. */
u32 longDoubleKindOf(const Bytes80& value)
{
    const u16 exponent = wordAt(value.b + 8) & 0x7fff;
    const u32 fractionLow = dwordAt(value.b), fractionHigh = dwordAt(value.b + 4);
    if (exponent == 0x7fff)
        return fractionHigh == 0x80000000 && fractionLow == 0 ? 3 : 2;
    if (exponent != 0)
        return 1;
    return fractionHigh == 0 && fractionLow == 0 ? 0 : 4;
}

/* fistp with the rounding towards zero: the integer, or fistp's integer indefinite for a NaN or a value past it. */
u32 truncatedToInteger(nfs::Float value)
{
    const nfs::Float rounded = std::trunc(value);
    const nfs::Float lowest = nfs::Float(std::numeric_limits<s32>::min());
    if (!(rounded >= lowest && rounded < -lowest))
    {
        ++nfs::FloatEnv::s_indefinite;
        return u32(std::numeric_limits<s32>::min());
    }
    return u32(s32(rounded));
}

/* The two decimal digits of `value`'s low word at `at`, which moves past them. */
void writeTwoDigits(u32 value, u8*& at)
{
    const u8 low = u8(value), high = u8(value >> 8);
    u8 tens, ones;
    if (low < 10)
    {
        tens = high;
        ones = low;
    }
    else
    {
        const u16 whole = u16(value);
        tens = u8(whole / 10);
        ones = u8(whole % 10);
    }
    at[0] = u8(tens + '0');
    at[1] = u8(ones + '0');
    at += 2;
}

void writeFourDigits(u32 value, u8*& at)
{
    writeTwoDigits(value / 100, at);
    writeTwoDigits(value % 100, at);
}

void writeEightDigits(u32 value, u8*& at)
{
    writeFourDigits(value / 10000, at);
    writeFourDigits(value % 10000, at);
}

/* rep movsd and rep movsb, as the original inlines memcpy, from one host buffer into another. */
void copyRep(char* to, const u8* from, u32 bytes)
{
    u32 dwords = bytes >> 2;
    while (dwords--)
    {
        std::memcpy(to, from, 4);
        to += 4;
        from += 4;
    }
    u32 rest = bytes & 3;
    while (rest--)
        *to++ = char(*from++);
}

/* %f's layout in `buffer`: `count` digits at `digits`, the point after `beforePoint` + 1, what the CVT at `cvt` asks;
 * how many zeros go where, in the CVT. */
void layOutFixed(u8* cvt, const u8* digits, u32 count, u32 beforePoint, char* buffer)
{
    u32 point = beforePoint + 1;
    u32 precision = dwordAt(cvt + kCvtDigits);
    u32 out = 0;
    const u8 flags = cvt[kCvtFlags];
    if ((flags & 4) != 0)
    {
        if (s32(count) < s32(precision) && (cvt[kCvtFlags] & 0x10) == 0)
            precision = count;
        precision -= point;
        if (s32(precision) < 0)
            precision = 0;
    }
    if (!positive(point))
    {
        if ((cvt[kCvtFlags] & 8) == 0)
        {
            buffer[out] = '0';
            ++out;
            if (positive(precision) || (cvt[kCvtFlags] & 0x10) != 0)
            {
                buffer[out] = '.';
                ++out;
            }
        }
        setDwordAt(cvt + kCvtNZ1, out);
        if (s32(u32(0) - point) > s32(precision))
            point = u32(0) - precision;
        setDwordAt(cvt + kCvtN1, point);
        setDwordAt(cvt + kCvtN2, u32(0) - point);
        precision += point;
        if (s32(count) > s32(precision))
            count = precision;
        copyRep(buffer + out, digits, count);
        setDwordAt(cvt + kCvtNZ2, count);
        out += count;
        setDwordAt(cvt + kCvtExtra, precision - count);
    }
    else if (s32(count) < s32(point))
    {
        copyRep(buffer, digits, count);
        setDwordAt(cvt + kCvtNZ1, count);
        out = count;
        setDwordAt(cvt + kCvtN2, point - count);
        const u8 now = cvt[kCvtFlags];
        setDwordAt(cvt + kCvtN1, point);
        if ((now & 8) == 0 && (positive(precision) || (now & 0x10) != 0))
        {
            buffer[out] = '.';
            ++out;
            setDwordAt(cvt + kCvtNZ2, 1);
        }
        setDwordAt(cvt + kCvtExtra, precision);
    }
    else
    {
        copyRep(buffer, digits, point);
        const u8 now = cvt[kCvtFlags];
        out = point;
        count -= point;
        setDwordAt(cvt + kCvtN1, point);
        if ((now & 8) != 0)
        {
            if (buffer[0] == '0')
                setDwordAt(cvt + kCvtN1, 0);
        }
        else if (positive(precision) || (now & 0x10) != 0)
        {
            buffer[out] = '.';
            ++out;
        }
        if (s32(count) > s32(precision))
            count = precision;
        copyRep(buffer + out, digits + point, count);
        out += count;
        setDwordAt(cvt + kCvtNZ1, out);
        setDwordAt(cvt + kCvtN2, precision - count);
    }
    buffer[out] = 0;
}

/* %e's layout: digits, zeros, the point, more, the letter, the exponent's sign and its digits, as few as the CVT's
 * +0x10 asks and it needs. */
void layOutExponent(u8* cvt, const u8* digits, u32 count, u32 exponent, char* buffer)
{
    u32 precision = dwordAt(cvt + kCvtDigits);
    u32 out = 0;
    const u32 scale = dwordAt(cvt + kCvtScale);
    if (!positive(scale))
        precision += scale;
    else
        precision = precision - scale + 1;
    if ((cvt[kCvtFlags] & 4) != 0)
    {
        if (s32(count) < s32(precision))
            precision = count;
        --precision;
        if (s32(precision) < 0)
            precision = 0;
    }
    if (!positive(dwordAt(cvt + kCvtScale)))
    {
        buffer[0] = '0';
        out = 1;
    }
    else
    {
        const u32 first = dwordAt(cvt + kCvtScale);
        const u32 taken = s32(first) > s32(count) ? count : first;
        copyRep(buffer, digits, taken);
        digits += taken;
        count -= taken;
        out = taken;
        const u32 scaleNow = dwordAt(cvt + kCvtScale);
        if (s32(taken) < s32(scaleNow))
        {
            const u32 zeros = scaleNow - taken;
            std::memset(buffer + out, '0', zeros);
            out += zeros;
        }
    }
    setDwordAt(cvt + kCvtN1, out);
    if ((cvt[kCvtFlags] & 8) == 0 && (positive(precision) || (cvt[kCvtFlags] & 0x10) != 0))
    {
        buffer[out] = '.';
        ++out;
    }
    const u32 scaleNow = dwordAt(cvt + kCvtScale);
    if (s32(scaleNow) < 0)
    {
        const u32 zeros = u32(0) - scaleNow;
        std::memset(buffer + out, '0', zeros);
        out += zeros;
    }
    if (positive(precision))
    {
        if (s32(precision) < s32(count))
            count = precision;
        if (count != 0)
        {
            copyRep(buffer + out, digits, count);
            out += count;
        }
        setDwordAt(cvt + kCvtNZ1, out);
        setDwordAt(cvt + kCvtN2, precision - count);
    }
    if (dwordAt(cvt + kCvtExpChar) != 0)
    {
        buffer[out] = char(cvt[kCvtExpChar]);
        ++out;
    }
    if (s32(exponent) >= 0)
        buffer[out] = '+';
    else
    {
        exponent = u32(0) - exponent;
        buffer[out] = '-';
    }
    ++out;

    u32 width = dwordAt(cvt + kCvtExpWidth);
    switch (width)
    {
    case 0:
        width = s32(exponent) >= 1000 ? 4 : 3;
        break;
    case 1:
    case 2:
    case 3:
        if (width == 1 && s32(exponent) >= 10)
            width = 2;
        if (width <= 2 && s32(exponent) >= 100)
            width = 3;
        if (s32(exponent) >= 1000)
            width = 4;
        break;
    default:
        break;
    }
    setDwordAt(cvt + kCvtExpWidth, width);
    const auto digit = [&](u32 unit) {
        u32 quotient = 0;
        if (s32(exponent) >= s32(unit))
        {
            quotient = u32(s32(exponent) / s32(unit));
            exponent -= quotient * unit;
        }
        buffer[out] = char(quotient + '0');
        ++out;
    };
    if (s32(width) >= 4)
        digit(1000);
    if (s32(width) >= 3)
        digit(100);
    if (s32(width) >= 2)
        digit(10);
    buffer[out] = char(exponent + '0');
    ++out;
    const u32 written = out - dwordAt(cvt + kCvtNZ1);
    setDwordAt(cvt + kCvtNZ2, written);
    buffer[out] = 0;
}

/* The digits' work: the long doubles it works on, the digits so far, where it is in them, the buffer, and across its
 * parts the CVT, where the decimal point goes and the digits yet to be written eight at a time. */
struct LongDouble
{
    u8* cvt;
    u32 point = 0;
    u32 pending = 0;
    char* buffer = nullptr;
    u32 wanted = 0;
    u32 count = 0;
    u8* write = nullptr;
    u8 roundTo = 0;
    Bytes80 value{};
    Bytes80 step{};
    Bytes80 temp{};
    Bytes80 quotient{};
    u8 digits[0x40] = {};  // a '0', then the digits as they are written
};

/* The digits rounded to what is asked, then laid out. */
void roundAndLayOut(LongDouble& state)
{
    u8* const cvt = state.cvt;
    u32 available = state.count;
    u8* digits = state.digits + 1;
    u32 point = state.point + 7;
    while (*digits == '0')
    {
        --available;
        --point;
        ++digits;
    }
    const u8 mode = cvt[kCvtFlags];
    u32 keep = dwordAt(cvt + kCvtDigits);
    if ((mode & 2) != 0)
    {
        point += dwordAt(cvt + kCvtScale);
        keep += point + 1;
    }
    else if ((mode & 1) != 0)
    {
        const u32 scale = dwordAt(cvt + kCvtScale);
        if (positive(scale))
            ++keep;
        else
            keep += scale;
        ++point;
        point -= dwordAt(cvt + kCvtScale);
    }
    if (s32(keep) >= 0)
    {
        if (s32(keep) > s32(available))
            keep = available;
        u32 most = 0xf;
        if ((cvt[kCvtFlags] & 0x20) != 0)
            most = 0x14;
        if ((cvt[kCvtFlags] & 0x40) != 0)
            most += most;
        if (s32(keep) > s32(most))
            keep = most + 1;
        u8 dropTo = '0';
        state.roundTo = dropTo;
        if (s32(available) > s32(keep) && digits[keep] >= '5')
        {
            dropTo = '9';
            state.roundTo = dropTo;
        }
        u32 place = keep;
        u8* at = digits + keep;
        u8 value = 0;
        for (;;)
        {
            --place;
            // The walk can go on below the digits' first byte, its '0': for a dropTo of '0' with every byte
            // from there down a '0', keep ends below 1 and is set back to 1 below, nothing written.  It ends at
            // the '0' here, where the outcome is the same.
            if (at == state.digits)
                break;
            --at;
            value = *at;
            if (value != dropTo)
                break;
            --keep;
        }
        if (dropTo == '9')
            *at = u8(value + 1);
        if (s32(place) < 0)
        {
            --digits;
            ++keep;
            ++point;
        }
    }
    if (!positive(keep))
    {
        keep = 1;
        point = 0;
        state.digits[0] = '0';
        digits = state.digits;
        setDwordAt(cvt + kCvtSign, 0);
    }
    state.pending = keep;
    const u8 flags = cvt[kCvtFlags];
    bool plain = true;
    if ((flags & 2) == 0)
    {
        plain = false;
        if ((flags & 4) != 0)
        {
            if (s32(point) >= -4 && s32(point) < s32(dwordAt(cvt + kCvtDigits)))
                plain = true;
            else
                plain = (cvt[kCvtFlags] & 8) != 0;
        }
    }
    if (plain)
        layOutFixed(cvt, digits, keep, point, state.buffer);
    else
        layOutExponent(cvt, digits, keep, point, state.buffer);
}

/* Eight digits at a time while more are wanted and any are left; then the rounding and the layout.  The arithmetic
 * at the x87's 64 bits: a double's own sums and products. */
void writeDigits(LongDouble& state)
{
    for (;;)
    {
        const u32 wanted = state.wanted;
        if (!positive(wanted))
            break;
        const u32 more = wanted - 8;
        state.wanted = more;
        if (state.pending == 0)
        {
            if ((wordAt(state.value.b + 8) & 0x7fff) == 0)
                break;
            state.pending = truncatedToInteger(load80(state.value));
            if (positive(more))
            {
                store80(state.step, nfs::Float(s32(state.pending)));
                store80(state.value, load80(state.value) - load80(state.step));
                hundredMillion(state.step);
                store80(state.value, load80(state.value) * load80(state.step));
            }
        }
        const u32 count = state.count;
        u8* write = state.write;
        writeEightDigits(state.pending, write);
        *write = 0;
        state.write = write;
        state.count = count + 8;
        state.pending = 0;
    }
    roundAndLayOut(state);
}

/* The long double `from` into the CVT at `cvt`, its digits for the layouts in `buffer`. */
void longDoubleToDigits(const nfs::Float80& from, u8* cvt, char* buffer)
{
    LongDouble state;
    state.cvt = cvt;
    state.buffer = buffer;

    setDwordAt(cvt + kCvtSign, 0);
    std::memcpy(state.value.b, &from.data, sizeof state.value.b);
    if ((state.value.b[9] & 0x80) != 0)
        setDwordAt(cvt + kCvtSign, 0xffffffff);
    state.value.b[9] = state.value.b[9] & 0x7f;
    setDwordAt(cvt + kCvtNZ1, 0);
    setDwordAt(cvt + kCvtN2, 0);
    setDwordAt(cvt + kCvtNZ2, 0);
    setDwordAt(cvt + kCvtExtra, 0);
    setDwordAt(cvt + kCvtN1, 0);

    // The value times 10 to the `n`, in place.
    const auto scaled = [&](u32 n) {
        nfs::Float80 value;
        std::memcpy(&value.data, state.value.b, sizeof state.value.b);
        scale10(value, n);
        std::memcpy(state.value.b, &value.data, sizeof state.value.b);
    };
    const u32 kind = longDoubleKindOf(state.value);
    const auto writeWord = [&](char a, char b, char c) {
        state.buffer[0] = a;
        state.buffer[1] = b;
        state.buffer[2] = c;
        state.buffer[3] = 0;
        setDwordAt(cvt + kCvtNZ1, 3);
    };
    switch (kind)
    {
    case 0:
    case 4:
        // Zero.
        setDwordAt(cvt + kCvtSign, 0);
        state.point = 0;
        break;
    case 2:
        writeWord('n', 'a', 'n');
        return;
    case 3:
        writeWord('i', 'n', 'f');
        return;
    case 1:
    {
        // Scaled by powers of ten to about eight digits before the point.
        const u16 exponent = wordAt(state.value.b + 8);
        const s32 guess = s32(u32(exponent) - 0x3ffe) * 0x7597 / 0x186a0;
        state.point = u32(guess - 4);
        if (state.point == 0)
            break;
        if (s32(state.point) < 0)
        {
            state.point = u32(0) - ((u32(0) - state.point + 3) & ~u32(3));
            scaled(u32(0) - state.point);
            break;
        }
        const u32 high = dwordAt(state.value.b + 4);
        if (exponent < 0x4019 || (exponent == 0x4019 && high < 0xbebc2000))
        {
            state.point = 0;
            break;
        }
        const bool below = exponent < 0x4034
            || (exponent == 0x4034
                && (high < 0x8e1bc9bf || (high == 0x8e1bc9bf && dwordAt(state.value.b) < 0x4000000)));
        if (below)
        {
            // Under 1e16: the first eight digits by a division, the rest by what is left.
            hundredMillion(state.temp);
            store80(state.quotient, load80(state.value) / load80(state.temp));
            state.pending = truncatedToInteger(load80(state.quotient));
            store80(state.quotient, nfs::Float(s32(state.pending)));
            store80(state.temp, load80(state.quotient) * load80(state.temp));
            store80(state.value, load80(state.value) - load80(state.temp));
            state.point = 8;
            break;
        }
        state.point &= ~u32(3);
        scaled(u32(0) - state.point);
        break;
    }
    default:
        break;
    }

    u32 wanted;
    const u8 mode = cvt[kCvtFlags];
    if ((mode & 2) != 0)
    {
        wanted = dwordAt(cvt + kCvtDigits) + state.point + 0xa;
        const u32 scale = dwordAt(cvt + kCvtScale);
        if (positive(scale))
            wanted += scale;
    }
    else
        wanted = dwordAt(cvt + kCvtDigits) + 7;
    u32 most = (cvt[kCvtFlags] & 0x20) != 0 ? 0x14 : 0xf;
    if ((cvt[kCvtFlags] & 0x40) != 0)
        most += most;
    most += 4;
    if (s32(most) < s32(wanted))
        wanted = most;
    state.wanted = wanted;
    state.digits[0] = '0';
    state.digits[1] = 0;
    state.write = state.digits + 1;
    state.count = 0;
    writeDigits(state);
}

}  // namespace

FloatText formatDouble(double number, char conversion, u32 precision, bool alternate, bool plus, bool blank)
{
    // The CVT: ndigits, scale, flags, expchar, expwidth, sign, then the zeros' counts.
    u8 cvt[0x2c] = {};
    const u32 character = u8(conversion);
    setDwordAt(cvt + 0xc, character);
    const u32 upper = character & 0x5f;
    if (upper == 'G')
    {
        if (precision == 0)
            precision = 1;
        setDwordAt(cvt + 8, 4);
        setDwordAt(cvt + 4, 1);
        setDwordAt(cvt + 0xc, character - 2);
    }
    else if (upper == 'E')
    {
        setDwordAt(cvt + 8, 1);
        setDwordAt(cvt + 4, 1);
    }
    else
    {
        setDwordAt(cvt + 8, 2);
        setDwordAt(cvt + 4, 0);
    }
    if (alternate)
        cvt[8] = u8(cvt[8] | 0x10);
    const nfs::Float80 value = nfs::Float80(nfs::Float(number));
    if (precision == 0xffffffff)
        precision = 6;
    setDwordAt(cvt + 0, precision);
    setDwordAt(cvt + 0x10, 0);
    char buffer[0x100];
    longDoubleToDigits(value, cvt, buffer);
    FloatText parts;
    parts.first = dwordAt(cvt + kCvtNZ1);
    parts.firstZeros = dwordAt(cvt + kCvtN2);
    parts.second = dwordAt(cvt + kCvtNZ2);
    parts.secondZeros = dwordAt(cvt + kCvtExtra);
    parts.text.assign(buffer, parts.first + parts.second);
    if (s32(dwordAt(cvt + kCvtSign)) < 0)
        parts.sign = '-';
    else if (plus)
        parts.sign = '+';
    else if (blank)
        parts.sign = ' ';
    return parts;
}

/* ---- The maths ---- */

double chop(double value)
{
    return std::trunc(value);
}

double mathError(u32 flags, double a, double b, u32& error)
{
    // The type: DOMAIN (1) from bit 0x40, else SING (2) 0x80, OVERFLOW (3) 0x100, UNDERFLOW (4) 0x800, PLOSS (6) 0x200,
    // TLOSS (5) 0x400.  Every caller's flags name one.
    const u8 low = u8(flags), high = u8(flags >> 8);
    u32 type = 0;
    if (low & 0x40)
        type = 1;
    else if (low & 0x80)
        type = 2;
    else if (high & 1)
        type = 3;
    else if (high & 8)
        type = 4;
    else if (high & 2)
        type = 6;
    else if (high & 4)
        type = 5;
    double result;
    if (high & 0x10)
        result = -std::numeric_limits<double>::infinity();
    else if (high & 0x20)
        result = 0.0;
    else if (high & 0x40)
        result = 1.0;
    else if (high & 0x80)
        result = std::numeric_limits<double>::infinity();
    else
        result = b;
    (void)a;
    error = type == 1 ? kEDOM : kERANGE;
    return result;
}

namespace
{

/* __math87_err's: the math error of the function `function` (1 to 3 the domain-error functions, 4 exp, 6 ...) on the
 * double `argument`, made the flags the error reports under -- or, for exp's underflow, none (0 and no error).  The
 * result; `error` the errno it leaves. */
double mathErrorOf(double argument, u8 function, u16& status, u32& error)
{
    u32 flags = 0;
    bool underflow = false;
    if (function >= 1 && function <= 3)
    {
        flags = 0x2000 | (function | 0x40);
    }
    else
    {
        if (function == 4)
        {
            status = compared(status, 0.0, argument);
            underflow = !(status & (kC0 | kC3));
        }
        if (!underflow)
        {
            flags = 0x8100 | function;
            if (function == 6)
            {
                status = compared(status, 0.0, argument);
                if (!(status & (kC0 | kC3)))
                    flags = 0x1100 | function;
            }
        }
    }
    if (underflow)
        return 0.0;
    return mathError(flags, argument, argument, error);
}

/* modf's: the double `argument` into its integer part, chopped, into `whole`; its fraction given back. */
double splitOf(const Arithmetic& x87, double argument, double& whole)
{
    const double chopped = chop(argument);
    whole = chopped;
    return x87.sub(argument, chopped);
}

/* floor's: `argument` rounded down, by modf -- one less for a fraction below 0. */
double floorOf(const Arithmetic& x87, double argument, u16& status)
{
    double whole;
    const double fraction = splitOf(x87, argument, whole);
    status = compared(status, 0.0, fraction);
    if (!(status & (kC0 | kC3)))
        whole = x87.add(whole, -1.0);
    return whole;
}

}  // namespace

double floor(u16 control, u16& status, double value)
{
    return floorOf({control}, value, status);
}

double ceil(u16 control, u16& status, double value)
{
    return -floorOf({control}, -value, status);
}

double exp(u16 control, u16& status, double x, u32& error)
{
    constexpr double kLog2e = 1.4426950408889634;      // fldl2e, as the port loads it
    constexpr double kExpMax = 709.7827128933839;       // the largest argument exp takes
    constexpr double kExpMin = -709.7827128933839;
    const Arithmetic x87{control};
    error = 0;
    status = compared(status, x, kExpMax);
    if (!(status & (kC0 | kC3)))
        return mathErrorOf(x, 4, status, error);
    status = compared(status, x, kExpMin);
    double result = 0.0;
    if (!(status & (kC0 | kC3)))
    {
        const double scaled = x87.mul(x, kLog2e);
        const double whole = x87.rndint(scaled);
        const double fraction = x87.sub(scaled, whole);
        const double power = x87.add(fp::f2xm1(fraction), 1.0);
        result = fp::scale(power, whole);
    }
    return result;
}

double acos(u16 control, u16& status, double x, u32& error)
{
    constexpr double kPi = 3.1415926535897932;  // fldpi
    // pi/2 as the long double the runtime keeps: 0xc90fdaa22168c000 at exponent 0x3fff.
    const double halfPi = double(nfs::Float(longDouble(0x2168c000, 0xc90fdaa2, 0x3fff)));
    const Arithmetic x87{control};
    error = 0;
    const double rest = x87.sub(1.0, x87.mul(x, x));
    status = compared(status, rest, 0.0);
    if (status & kC3)
    {
        status = compared(status, rest, x);
        return status & (kC0 | kC3) ? 0.0 : kPi;
    }
    // The root of 1 - x*x; for a negative one a domain error.
    status = compared(status, rest, 0.0);
    if (status & kC0)
        return mathErrorOf(x, 1, status, error);
    const double root = x87.sqrt(rest);
    return x87.sub(halfPi, fp::atan(root, x));
}

}  // namespace numbers
}  // namespace nfs3hp
