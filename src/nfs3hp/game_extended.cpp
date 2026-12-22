/* The x87's transcendental operations at the race's 64 bits (game_extended.h): fsin, fcos, fpatan and
 * f2xm1, and the runtime's functions built on them.
 *
 * Each is worked out to some 100 bits in pairs of doubles and rounded once to the register's 64.  The
 * processor's own are not always the nearest: Intel gives fsin and the rest to within a unit of the
 * register's last place, a 2000th of a float's rounding, so a stored float is theirs all but never
 * otherwise.  At 24 bits they are what fp:: has. */

#include <game_extended.h>

#include "crt.h"

#include <cmath>
#include <cstdint>
#include <limits>

namespace
{

using nfs::Extended;
using nfs::ExtendedMode;
using nfs::Register;
using nfs::Tape;

/* An unevaluated sum, lo under half a last place of hi. */
struct Wide
{
    double hi, lo;
};

/* a + b as a pair, exact (Knuth). */
Wide twoSum(double a, double b)
{
    const double s = a + b;
    const double bb = s - a;
    return {s, (a - (s - bb)) + (b - bb)};
}

/* a as two halves of 26 bits, whose products are exact (Veltkamp). */
Wide halves(double a)
{
    const double c = a * 134217729.0;  // 2^27 + 1
    const double hi = c - (c - a);
    return {hi, a - hi};
}

/* a * b as a pair, exact (Dekker): without fma, which is a call on armeabi-v7a. */
Wide twoProduct(double a, double b)
{
    const double p = a * b;
    const Wide x = halves(a), y = halves(b);
    return {p, ((x.hi * y.hi - p) + x.hi * y.lo + x.lo * y.hi) + x.lo * y.lo};
}

Wide add(const Wide& a, const Wide& b)
{
    const Wide s = twoSum(a.hi, b.hi);
    return twoSum(s.hi, s.lo + (a.lo + b.lo));
}

Wide mul(const Wide& a, const Wide& b)
{
    const Wide p = twoProduct(a.hi, b.hi);
    return twoSum(p.hi, p.lo + (a.hi * b.lo + a.lo * b.hi));
}

Wide negated(const Wide& a)
{
    return {-a.hi, -a.lo};
}

/* a / b, to about 106 bits. */
Wide div(const Wide& a, const Wide& b)
{
    const double q = a.hi / b.hi;
    const Wide r = add(a, negated(mul(b, {q, 0.0})));
    const double q2 = r.hi / b.hi;
    const Wide r2 = add(r, negated(mul(b, {q2, 0.0})));
    return add(twoSum(q, q2), {r2.hi / b.hi, 0.0});
}

/* The square root, to about 106 bits. */
Wide squareRoot(const Wide& a)
{
    const double s = std::sqrt(a.hi);
    const Wide r = add(a, negated(twoProduct(s, s)));
    return twoSum(s, r.hi / (2 * s));
}

/* Whether a series' term is past the last bit of its sum. */
bool past(const Wide& term, const Wide& sum)
{
    return std::fabs(term.hi) <= std::fabs(sum.hi) * 0x1p-108;
}

/* 1/n! as pairs, n from 0 to 39. */
constexpr double kInverseFactorial[40][2] = {
    {0x1.0000000000000p+0, 0x0.0p+0},
    {0x1.0000000000000p+0, 0x0.0p+0},
    {0x1.0000000000000p-1, 0x0.0p+0},
    {0x1.5555555555555p-3, 0x1.5555555555555p-57},
    {0x1.5555555555555p-5, 0x1.5555555555555p-59},
    {0x1.1111111111111p-7, 0x1.1111111111111p-63},
    {0x1.6c16c16c16c17p-10, -0x1.f49f49f49f49fp-65},
    {0x1.a01a01a01a01ap-13, 0x1.a01a01a01a01ap-73},
    {0x1.a01a01a01a01ap-16, 0x1.a01a01a01a01ap-76},
    {0x1.71de3a556c734p-19, -0x1.c154f8ddc6c00p-73},
    {0x1.27e4fb7789f5cp-22, 0x1.cbbc05b4fa99ap-76},
    {0x1.ae64567f544e4p-26, -0x1.c062e06d1f209p-80},
    {0x1.1eed8eff8d898p-29, -0x1.2aec959e14c06p-83},
    {0x1.6124613a86d09p-33, 0x1.f28e0cc748ebep-87},
    {0x1.93974a8c07c9dp-37, 0x1.05d6f8a2efd1fp-92},
    {0x1.ae7f3e733b81fp-41, 0x1.1d8656b0ee8cbp-97},
    {0x1.ae7f3e733b81fp-45, 0x1.1d8656b0ee8cbp-101},
    {0x1.952c77030ad4ap-49, 0x1.ac981465ddc6cp-103},
    {0x1.6827863b97d97p-53, 0x1.eec01221a8b0bp-107},
    {0x1.2f49b46814157p-57, 0x1.2650f61dbdcb4p-112},
    {0x1.e542ba4020225p-62, 0x1.ea72b4afe3c2fp-120},
    {0x1.71b8ef6dcf572p-66, -0x1.d043ae40c4647p-120},
    {0x1.0ce396db7f853p-70, -0x1.aebcdbd20331cp-124},
    {0x1.761b41316381ap-75, -0x1.3423c7d91404fp-130},
    {0x1.f2cf01972f578p-80, -0x1.9ada5fcc1ab14p-135},
    {0x1.3f3ccdd165fa9p-84, -0x1.58ddadf344487p-139},
    {0x1.88e85fc6a4e5ap-89, -0x1.71c37ebd16540p-143},
    {0x1.d1ab1c2dccea3p-94, 0x1.054d0c78aea14p-149},
    {0x1.0a18a2635085dp-98, 0x1.b9e2e28e1aa54p-153},
    {0x1.259f98b4358adp-103, 0x1.eaf8c39dd9bc5p-157},
    {0x1.3932c5047d60ep-108, 0x1.832b7b530a627p-162},
    {0x1.434d2e783f5bcp-113, 0x1.0b87b91be9affp-167},
    {0x1.434d2e783f5bcp-118, 0x1.0b87b91be9affp-172},
    {0x1.3981254dd0d52p-123, -0x1.2b1f4c8015a2fp-177},
    {0x1.2710231c0fd7ap-128, 0x1.3f8a2b4af9d6bp-184},
    {0x1.0dc59c716d91fp-133, 0x1.419e3fad3f031p-188},
    {0x1.df983290c2ca9p-139, 0x1.5835c6895393bp-194},
    {0x1.9ec8d1c94e85bp-144, -0x1.670e9d4784ec6p-201},
    {0x1.5d4acb9c0c3abp-149, -0x1.6ec2c8f5b13b2p-205},
    {0x1.1e99449a4bacep-154, -0x1.fefbb89514b3cp-210},
};

/* Intel's pi over 2 for fsin's reduction, its 66 bits exact in two doubles. */
constexpr double kHalfPi66Hi = 0x1.921fb54442d18p+0, kHalfPi66Lo = 0x1.1a60000000000p-54;

/* pi, pi/2 and pi/4 to 106 bits, ln 2 likewise. */
constexpr Wide kPi = {0x1.921fb54442d18p+1, 0x1.1a62633145c07p-53};
constexpr Wide kHalfPi = {0x1.921fb54442d18p+0, 0x1.1a62633145c07p-54};
constexpr Wide kQuarterPi = {0x1.921fb54442d18p-1, 0x1.1a62633145c07p-55};
constexpr Wide kLn2 = {0x1.62e42fefa39efp-1, 0x1.abc9e3b39803fp-56};

/* fldl2e's 64 bits. */
constexpr Wide kLog2eRegister = {0x1.71547652b82fep+0, 0x1.7800000000000p-56};

/* 1/(2k+1) as pairs, k from 0 to 39: atan's series. */
constexpr double kInverseOdd[40][2] = {
    {0x1.0000000000000p+0, 0x0.0p+0},
    {0x1.5555555555555p-2, 0x1.5555555555555p-56},
    {0x1.999999999999ap-3, -0x1.999999999999ap-57},
    {0x1.2492492492492p-3, 0x1.2492492492492p-57},
    {0x1.c71c71c71c71cp-4, 0x1.c71c71c71c71cp-58},
    {0x1.745d1745d1746p-4, -0x1.745d1745d1746p-59},
    {0x1.3b13b13b13b14p-4, -0x1.3b13b13b13b14p-58},
    {0x1.1111111111111p-4, 0x1.1111111111111p-60},
    {0x1.e1e1e1e1e1e1ep-5, 0x1.e1e1e1e1e1e1ep-61},
    {0x1.af286bca1af28p-5, 0x1.af286bca1af28p-59},
    {0x1.8618618618618p-5, 0x1.8618618618618p-59},
    {0x1.642c8590b2164p-5, 0x1.642c8590b2164p-60},
    {0x1.47ae147ae147bp-5, -0x1.eb851eb851eb8p-61},
    {0x1.2f684bda12f68p-5, 0x1.2f684bda12f68p-59},
    {0x1.1a7b9611a7b96p-5, 0x1.1a7b9611a7b96p-61},
    {0x1.0842108421084p-5, 0x1.0842108421084p-60},
    {0x1.f07c1f07c1f08p-6, -0x1.f07c1f07c1f08p-61},
    {0x1.d41d41d41d41dp-6, 0x1.0750750750750p-60},
    {0x1.bacf914c1bad0p-6, -0x1.bacf914c1bad0p-60},
    {0x1.a41a41a41a41ap-6, 0x1.0690690690690p-60},
    {0x1.8f9c18f9c18fap-6, -0x1.f3831f3831f38p-61},
    {0x1.7d05f417d05f4p-6, 0x1.7d05f417d05f4p-62},
    {0x1.6c16c16c16c17p-6, -0x1.f49f49f49f49fp-61},
    {0x1.5c9882b931057p-6, 0x1.310572620ae4cp-61},
    {0x1.4e5e0a72f0539p-6, 0x1.e0a72f0539783p-60},
    {0x1.4141414141414p-6, 0x1.4141414141414p-62},
    {0x1.3521cfb2b78c1p-6, 0x1.a90e7d95bc60ap-61},
    {0x1.29e4129e4129ep-6, 0x1.04a7904a7904ap-60},
    {0x1.1f7047dc11f70p-6, 0x1.1f7047dc11f70p-60},
    {0x1.15b1e5f75270dp-6, 0x1.15b1e5f75270dp-64},
    {0x1.0c9714fbcda3bp-6, -0x1.f79b47582192ep-61},
    {0x1.0410410410410p-6, 0x1.0410410410410p-60},
    {0x1.f81f81f81f820p-7, -0x1.f81f81f81f820p-61},
    {0x1.e9131abf0b767p-7, 0x1.503d226357e17p-62},
    {0x1.dae6076b981dbp-7, -0x1.9f89467e251a0p-63},
    {0x1.cd85689039b0bp-7, -0x1.76fc64f52edf9p-62},
    {0x1.c0e070381c0e0p-7, 0x1.c0e070381c0e0p-61},
    {0x1.b4e81b4e81b4fp-7, -0x1.f92c5f92c5f93p-61},
    {0x1.a98ef606a63bep-7, -0x1.f959c427e5671p-61},
    {0x1.9ec8e951033d9p-7, 0x1.d2a2067b23a54p-63},
};

/* The register of a value, its 64 bits in two doubles. */
Wide wideOf(const Extended& a)
{
    if (a.error == 0 || !std::isfinite(a.value))
        return {a.value, 0.0};
    const Register r = Tape::s_race.replay(a);
    const double sign = r.negative ? -1.0 : 1.0;
    return twoSum(sign * std::ldexp(double(r.significand & ~std::uint64_t(0x7ff)), r.exponent),
                  sign * std::ldexp(double(r.significand & 0x7ff), r.exponent));
}

/* A pair rounded to the register's 64 bits, as the race's value. */
Extended toRegister(const Wide& v)
{
    if (v.hi == 0 || !std::isfinite(v.hi))
        return Extended(v.hi);
    int exponent;
    const double mantissa = std::frexp(v.hi, &exponent);  // |mantissa| in [0.5, 1)
    // A power of two with a rest of the other sign lies in the binade below, its last bit half as large.
    if (std::fabs(mantissa) == 0.5 && (v.lo < 0) == (v.hi > 0) && v.lo != 0)
        --exponent;
    const double unit = std::ldexp(1.0, exponent - 64);
    const Wide r = twoSum(v.hi, std::nearbyint(v.lo / unit) * unit);
    return Tape::s_race.pair(r.hi, r.lo);
}

struct SineCosine
{
    Wide sine, cosine;
};

/* x's sine and cosine as fsin and fcos bring the angle down: x less its nearest number of quadrants of
 * Intel's half pi, exact; the rest's by their series; the quadrant's signs.  The game's angles are a
 * few turns: past 2^40 quadrants the reduction would stop being exact. */
SineCosine sineAndCosine(const Wide& x)
{
    const double quadrants = std::nearbyint(x.hi / kHalfPi66Hi);
    Wide rest = x;
    if (quadrants != 0)
    {
        rest = add(rest, negated(twoProduct(quadrants, kHalfPi66Hi)));
        rest = add(rest, {-(quadrants * kHalfPi66Lo), 0.0});  // exact: 13 bits by a small whole number
    }
    const Wide square = mul(rest, rest);
    Wide sine = rest, term = rest;
    for (int n = 3; n < 40; n += 2)
    {
        term = mul(term, square);
        const Wide piece = mul(term, {kInverseFactorial[n][0], kInverseFactorial[n][1]});
        sine = add(sine, (n / 2) % 2 ? negated(piece) : piece);
        if (past(piece, sine))
            break;
    }
    Wide cosine = {1.0, 0.0};
    term = {1.0, 0.0};
    for (int n = 2; n < 40; n += 2)
    {
        term = mul(term, square);
        const Wide piece = mul(term, {kInverseFactorial[n][0], kInverseFactorial[n][1]});
        cosine = add(cosine, (n / 2) % 2 ? negated(piece) : piece);
        if (past(piece, cosine))
            break;
    }
    switch (((static_cast<long long>(quadrants) % 4) + 4) % 4)
    {
    case 0:
        return {sine, cosine};
    case 1:
        return {cosine, negated(sine)};
    case 2:
        return {negated(sine), negated(cosine)};
    default:
        return {negated(cosine), sine};
    }
}

/* atan of t in [0, 1]: past tan(pi/8) by way of pi/4 + atan((t - 1) / (t + 1)), the angle halved once
 * more (atan u = 2 atan(u / (1 + sqrt(1 + u^2)))), then the series. */
Wide arcTangentOfUnit(const Wide& t)
{
    const bool shifted = t.hi > 0.41421356237309503;
    const Wide u = shifted ? div(add(t, {-1.0, 0.0}), add(t, {1.0, 0.0})) : t;
    const Wide v = div(u, add({1.0, 0.0}, squareRoot(add({1.0, 0.0}, mul(u, u)))));
    const Wide square = mul(v, v);
    Wide sum = v, term = v;
    for (int k = 1; k < 40; ++k)
    {
        term = mul(term, square);
        const Wide piece = mul(term, {kInverseOdd[k][0], kInverseOdd[k][1]});
        sum = add(sum, k % 2 ? negated(piece) : piece);
        if (past(piece, sum))
            break;
    }
    sum = add(sum, sum);
    return shifted ? add(sum, kQuarterPi) : sum;
}

/* fpatan: the angle of (x, y), -pi to pi.  Zeros give what fpatan gives for them, +-0 or +-pi by x's
 * sign; infinities and a NaN as the host's atan2. */
Extended arcTangent(const Wide& y, const Wide& x)
{
    if (!std::isfinite(x.hi) || !std::isfinite(y.hi))
        return Extended(std::atan2(y.hi, x.hi));
    const bool xNegative = std::signbit(x.hi), yNegative = std::signbit(y.hi);
    Wide angle = {0.0, 0.0};
    if (y.hi != 0)
    {
        const Wide ax = xNegative ? negated(x) : x, ay = yNegative ? negated(y) : y;
        const bool steep = ay.hi > ax.hi || (ay.hi == ax.hi && ay.lo > ax.lo);
        angle = arcTangentOfUnit(steep ? div(ax, ay) : div(ay, ax));
        if (steep)
            angle = add(kHalfPi, negated(angle));
    }
    if (xNegative)
        angle = add(kPi, negated(angle));
    return toRegister(yNegative ? negated(angle) : angle);
}

}  // namespace

namespace xfp
{

Extended sin(const Extended& a)
{
    if (!ExtendedMode::s_on || !std::isfinite(a.value))
        return plain(fp::sin(a.value));
    return toRegister(sineAndCosine(wideOf(a)).sine);
}

Extended cos(const Extended& a)
{
    if (!ExtendedMode::s_on || !std::isfinite(a.value))
        return plain(fp::cos(a.value));
    return toRegister(sineAndCosine(wideOf(a)).cosine);
}

Extended atan(const Extended& a, const Extended& b)
{
    if (!ExtendedMode::s_on)
        return plain(fp::atan(a.value, b.value));
    return arcTangent(wideOf(b), wideOf(a));
}

/* 2^a - 1 for a in [-1, 1]: e^(a ln 2) - 1 by its series. */
Extended f2xm1(const Extended& a)
{
    if (!ExtendedMode::s_on || !std::isfinite(a.value) || a.value == 0)
        return plain(fp::f2xm1(a.value));
    const Wide z = ::mul(wideOf(a), kLn2);
    Wide sum = z, term = z;
    for (int n = 2; n < 40; ++n)
    {
        term = ::mul(term, z);
        const Wide piece = ::mul(term, {kInverseFactorial[n][0], kInverseFactorial[n][1]});
        sum = ::add(sum, piece);
        if (past(piece, sum))
            break;
    }
    return toRegister(sum);
}

Extended scale(const Extended& a, const Extended& b)
{
    if (!ExtendedMode::s_on)
        return plain(fp::scale(a.value, b.value));
    // By a power of two, which moves no bit.
    return Tape::s_race.mul(a, Extended(std::ldexp(1.0, int(chop(b).value))));
}

Extended fraction(const Extended& a)
{
    if (!ExtendedMode::s_on)
        return plain(fp::rem(a.value, 1.0));
    return Tape::s_race.sub(a, chop(a));
}

/* 0x4f80b4: fldl2e, fmul; the product less its nearest whole number to f2xm1, 1 added, and fscale by
 * the whole number.  Arguments out of its range as the runtime has them. */
Extended exponent(double power)
{
    if (!ExtendedMode::s_on || !(std::fabs(power) < 700.0))
        return plain(nfs3hp::crt::exponent(nullptr, power));
    const Extended scaled = xfp::mul(Tape::s_race.pair(kLog2eRegister.hi, kLog2eRegister.lo), Extended(power));
    const Extended whole = plain(Tape::s_race.whole(scaled, false));
    const Extended part = xfp::add(f2xm1(xfp::sub(scaled, whole)), Extended(1.0));
    return scale(part, whole);
}

/* The runtime's acos: half pi less fpatan of the argument by the root of 1 less its square. */
Extended arcCosine(double cosine)
{
    if (!ExtendedMode::s_on || !(std::fabs(cosine) < 1.0))
        return plain(nfs3hp::crt::arcCosine(cosine));
    const Extended x(cosine);
    const Extended root = xfp::sqrt(xfp::sub(Extended(1.0), xfp::mul(x, x)));
    // The runtime's long double for half pi (0xc90fdaa22168c000) has no more bits than a double.
    return xfp::sub(Extended(kHalfPi.hi), atan(root, x));
}

}  // namespace xfp
