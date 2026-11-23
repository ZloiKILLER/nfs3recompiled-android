#ifndef NFS3HP_GAME_NUMBERS_H
#define NFS3HP_GAME_NUMBERS_H

#include <lib/app.h>

#include <string>

/* The game's own numbers: the algorithms whose results feed the game, kept as the original made them
 * so that a recorded race replays bit for bit.  Everything else the game's C library does is the host's
 * (crt_*.cpp).
 *
 *   rand and srand        the original's generator, one seed for each game thread
 *   qsort and bsearch     the original's comparisons in the original's order, so equal elements land
 *                         where the game expects them
 *   strtod                text to a double by the 19 significant digits, scaled by powers of ten on a
 *                         64-bit mantissa -- not the host's correctly rounded conversion
 *   float text            a double's digits for %e, %f and %g, made the same way
 *   exp, floor, ceil, acos, the chop to an integer and the math errors' results, under the thread's
 *                         x87 control word (24-bit significand in a race)
 */
namespace nfs3hp
{
namespace numbers
{

/* ---- rand and srand ---- */

/* The calling thread's seed: 1 until srand sets it. */
nfs::u32& seed();

/* The next number, 0 to 0x7fff: the seed taken on (x 1103515245 + 12345), bits 16 to 30 of it. */
nfs::u32 rand();

/* The seed set to `value`; the one it had. */
nfs::u32 srand(nfs::u32 value);

/* ---- qsort and bsearch ---- */

/* The caller's comparison of the elements at the arena addresses `a` and `b`: below 0, 0 or above. */
using Compare = nfs::s32 (*)(void* context, nfs::u32 a, nfs::u32 b);

/* `count` elements of `size` bytes at `base` sorted: fewer than 16 by a shell sort, steps of 3 and 1; more
 * by quicksort, the pivot the median of 3 from 30 on, of 9 from 43 on, the elements equal to it gathered at
 * both ends and swapped to the middle, the larger part kept for later.  An array of dwords, aligned, has
 * its pivot copied to `pivotCopy`, a dword of the arena the caller owns, and the comparison is handed that
 * copy. */
void qsort(nfs::App* app, nfs::u32 base, nfs::u32 count, nfs::u32 size, nfs::u32 pivotCopy, Compare compare,
           void* context);

/* The element of `count`, `size` bytes each at `base`, that `compare` finds equal to the key at `key`, halving
 * from both ends: its address, 0 for none. */
nfs::u32 bsearch(nfs::u32 key, nfs::u32 base, nfs::u32 count, nfs::u32 size, Compare compare, void* context);

/* ---- Decimal text to a double ---- */

/* The number at `s` -- white space, a sign, digits with a point among them, an exponent -- as a double, made from
 * its first 19 significant digits; where it stopped into `*stop` (`s` for none).  `*range` is set to true when the
 * number is too big for a double (HUGE_VAL with its sign) or too small (0 or a denormal), which the game's
 * runtime reports as errno ERANGE. */
double strtod(const char* s, const char** stop, bool* range);

/* The integer at `string` -- past white space and a sign, digits as they come -- wrapping in 32 bits. */
nfs::u32 atoi(const char* string);

/* The double with bits `bits` as a float's bits: 0 for one too small, its sign and infinity for one too big (what the
 * game's sscanf stores for a %f). */
nfs::u32 floatBitsOf(nfs::u64 bits);

/* The long double `value` times 10 to the `n`, in steps of 10^4096 at most, the products in a double's own
 * arithmetic (the x87 at its 64 bits). */
void scale10(nfs::Float80& value, nfs::u32 n);

/* ---- A double's decimal text, for %e, %f and %g ---- */

/* The text of one conversion in the parts the formatter lays out: `sign` (0 for none), then `first` characters of
 * `text`, `firstZeros` zeros, `second` more characters of `text`, `secondZeros` zeros. */
struct FloatText
{
    char sign = 0;
    std::string text;
    nfs::u32 first = 0;
    nfs::u32 firstZeros = 0;
    nfs::u32 second = 0;
    nfs::u32 secondZeros = 0;
};

/* `value` converted as `conversion` (e, E, f, F, g or G) asks, with `precision` digits (-1 for the default 6),
 * `alternate` for '#', `plus` and `blank` for the sign's flags. */
FloatText formatDouble(double value, char conversion, nfs::u32 precision, bool alternate, bool plus, bool blank);

/* ---- The maths ---- */

/* The x87's status word's condition bits fcom leaves, as the maths set them. */
struct Status
{
    nfs::u16 word;
};

/* `value` cut to an integer towards zero (frndint under the chop mode); a NaN or an infinity as it is. */
double chop(double value);

/* exp: e to `power` under the x87 control word `control`, by fldl2e, frndint, f2xm1 and fscale; past the largest
 * double the math error's result, below the smallest 0.  `error` is set to the errno the math error leaves
 * (the runtime's numbers: 13 for a domain error, 14 for a range error), 0 for none.  `status` is the x87 status
 * word, updated as the comparisons leave it. */
double exp(nfs::u16 control, nfs::u16& status, double power, nfs::u32& error);

/* acos of `x` under `control`: atan2 of x by sqrt(1 - x*x) from pi/2, 0 or pi for 1 and -1; a value outside
 * -1 to 1 the math error's result with `error` as exp's. */
double acos(nfs::u16 control, nfs::u16& status, double x, nfs::u32& error);

/* floor and ceil of `value` under `control`: rounded by modf's split and a compare, `status` left as the
 * compare leaves it. */
double floor(nfs::u16 control, nfs::u16& status, double value);
double ceil(nfs::u16 control, nfs::u16& status, double value);

/* The result of the maths' error `flags` on the doubles `a` and `b` (the runtime's flags: the function in the low
 * 5 bits, the error's type and the result's kind above), and the errno it sets in `error` as exp's. */
double mathError(nfs::u32 flags, double a, double b, nfs::u32& error);

}  // namespace numbers
}  // namespace nfs3hp

#endif
