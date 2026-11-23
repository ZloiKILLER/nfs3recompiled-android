#include "crt_internal.h"
#include "game_numbers.h"
#include "native_arena.h"
#include "crt.h"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>

/* The game's printf and scanf, as the original's own rules make them -- not C's: '0' pads only an integer with no
 * precision ("%05s" and "%05c" are not padded at all), "%#o" of 0 is "00", a precision drops the '0' flag, an unknown
 * conversion is its character with the width dropped, "%" at the end stops the text, a %e, %f or %g's digits are the
 * game's own (game_numbers.h), a number's characters read by sscanf wrap in 32 bits -- on the host's strings.
 *
 * What goes out is written as the original wrote it, a character at a time into the caller's buffer: a string it reads
 * from the buffer it writes is read as the writing leaves it.  The arguments are the words a typed caller hands or the
 * game's va_list, read as the conversions take them; past a typed caller's last word they read 0.
 *
 * Not made: the wide conversions (%S, %C, %ls, %lc), which take their argument and print nothing -- the port's text is
 * a byte a character -- and the 16.16 fixed-point %hf. */

namespace nfs3hp
{
namespace
{

using nfs::u16;
using nfs::u32;
using nfs::u64;
using nfs::u8;

constexpr u8 kAlternate = 0x01, kBlank = 0x02, kPlus = 0x04, kLeft = 0x08;
constexpr u8 kShort = 0x10, kLong = 0x20, kNear = 0x40, kFar = 0x80;
constexpr u8 kLongLong = 0x01;

/* What a va_list reads: the words a typed caller hands, its pointer their offset (0 the first), or the game's memory,
 * its pointer an address there. */
struct Arguments
{
    nfs::App* app;
    const arena::Words* words;
    u32 pointer;

    u32 dword(u32 at) const
    {
        if (words == nullptr)
            return arena::at(app, at);
        const u32 i = at / 4;
        return at % 4 == 0 && i < words->count ? words->word[i] : 0;
    }
    /* va_arg's: the pointer moved on by `size`, the dword `size` back read. */
    u32 next(u32 size)
    {
        pointer += size;
        return dword(pointer - size);
    }
};

/* Where the characters go: a buffer, one at a time as they are made; or a string. */
class BufferOut
{
public:
    explicit BufferOut(char* to) : to_(to) {}
    void put(char c) { to_[count_++] = c; }
    u32 count() const { return count_; }
    void end() { to_[count_] = 0; }

private:
    char* to_;
    u32 count_ = 0;
};

class StringOut
{
public:
    explicit StringOut(std::string& text) : text_(text) {}
    void put(char c) { text_ += c; }
    u32 count() const { return u32(text_.size()); }
    void end() {}

private:
    std::string& text_;
};

/* The digits of `value` in `base`, most significant first, upper case for `upper`. */
std::string digitsOf(u64 value, u32 base, bool upper)
{
    const char* const table = upper ? "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ" : "0123456789abcdefghijklmnopqrstuvwxyz";
    char text[72];
    int n = 0;
    do
    {
        text[n++] = table[value % base];
        value /= base;
    } while (value != 0);
    return std::string(std::reverse_iterator<char*>(text + n), std::reverse_iterator<char*>(text));
}

/* The format at `format` written to `out`, its arguments from `args`. */
template <typename Out>
void formatTo(Out& out, nfs::App* app, const u8* format, Arguments& args)
{
    const u8* p = format;
    if (*p == 0)
        return;
    do
    {
        const u8 c = *p;
        if (c != '%')
        {
            out.put(char(c));
            ++p;
            continue;
        }
        // The specification: flags, width, precision, size.
        const u8* q = p + 1;
        u8 flags = 0, flags2 = 0;
        u8 pad = ' ';
        for (;; ++q)
        {
            const u8 f = *q;
            if (f == '-')
                flags |= kLeft;
            else if (f == '#')
                flags |= kAlternate;
            else if (f == '+')
                flags = u8((flags | kPlus) & ~kBlank);
            else if (f == ' ')
            {
                if (!(flags & kPlus))
                    flags |= kBlank;
            }
            else if (f == '0')
                pad = '0';
            else
                break;
        }
        auto digits = [&](u32& field) {
            for (u8 d = *q; d >= '0' && d <= '9'; d = *++q)
                field = field * 10 + (d - '0');
        };
        u32 width = 0;
        if (*q == '*')
        {
            width = args.next(4);
            if (nfs::s32(width) < 0)
            {
                width = 0 - width;
                flags |= kLeft;
            }
            ++q;
        }
        else
            digits(width);
        u32 precision = 0xffffffff;
        if (*q == '.')
        {
            precision = 0;
            ++q;
            if (*q == '*')
            {
                precision = args.next(4);
                if (nfs::s32(precision) < 0)
                    precision = 0xffffffff;
                ++q;
            }
            else
                digits(precision);
            if (precision != 0xffffffff)
                pad = ' ';
        }
        switch (*q)
        {
        case 'N':
            flags |= kNear;
            ++q;
            break;
        case 'l':
        case 'w':
            flags |= kLong;
            ++q;
            break;
        case 'h':
            flags |= kShort;
            ++q;
            break;
        case 'I':
            if (q[1] == '6' && q[2] == '4')
            {
                flags2 |= kLongLong;
                q += 3;
            }
            break;
        case 'L':
            flags2 |= kLongLong;
            ++q;
            break;
        case 'F':
            flags |= kFar;
            ++q;
            break;
        default:
            break;
        }
        const u8 conversion = *q;
        p = q + 1;
        if (conversion == 0)
            break;

        // The conversion: a prefix, the leading zeros, up to two stretches of characters with zeros after each.
        std::string prefix;
        u32 zeros = 0;
        const u8* source = nullptr;  // the characters of the stretches, one after the other
        std::string text;            // an integer's digits, or a float's
        u32 length = 0, zeros1 = 0, length2 = 0, zeros2 = 0;
        switch (conversion)
        {
        case 'd':
        case 'i':
        case 'u':
        case 'x':
        case 'X':
        case 'o':
        {
            u64 value;
            const u32 low = args.next(4);
            const bool longLong = flags2 & kLongLong;
            const bool isSigned = conversion == 'd' || conversion == 'i';
            if (longLong)
            {
                const u32 high = args.next(4);
                value = u64(high) << 32 | low;
            }
            else if (!(flags & kLong) && (flags & kShort))
                value = isSigned ? u32(nfs::s32(nfs::s16(u16(low)))) : u16(low);
            else
                value = low;
            if (isSigned)
            {
                const bool negative = longLong ? (value >> 63) != 0 : nfs::s32(u32(value)) < 0;
                if (negative)
                {
                    prefix += '-';
                    value = longLong ? 0 - value : u64(u32(0 - u32(value)));
                }
                else if (flags & kPlus)
                    prefix += '+';
                else if (flags & kBlank)
                    prefix += ' ';
            }
            u32 base = 10;
            if (conversion == 'x' || conversion == 'X')
            {
                if ((flags & kAlternate) && value != 0)
                {
                    prefix += '0';
                    prefix += char(conversion);
                }
                base = 16;
            }
            else if (conversion == 'o')
            {
                base = 8;
                if (flags & kAlternate)
                    prefix += '0';
            }
            if (!(precision == 0 && value == 0))
                text = digitsOf(value, base, conversion == 'X');
            length = u32(text.size());
            source = reinterpret_cast<const u8*>(text.data());
            if (nfs::s32(length) < nfs::s32(precision))
                zeros = precision - length;
            if (precision == 0xffffffff && !(flags & kLeft) && pad == '0')
            {
                const u32 left = width - u32(prefix.size()) - zeros - length;
                if (nfs::s32(left) > 0)
                    zeros += left;
            }
            break;
        }
        case 's':
        {
            if (flags & kLong)
            {
                args.next(4);  // a wide string: nothing is made of it
                break;
            }
            u32 address = args.next(4);
            if (flags & kFar)
                address += u16(args.next(4));
            if (address != 0)
            {
                source = reinterpret_cast<const u8*>(placeOf(app, address));
                u32 n = 0;
                for (const u8* s = source; *s != 0 && n != precision; ++s)
                    ++n;
                length = n;
            }
            break;
        }
        case 'c':
        {
            const u32 value = args.next(4);
            if (!(flags & kLong))
                prefix += char(u8(value));
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        {
            const u32 low = args.next(8);
            const u32 high = args.dword(args.pointer - 4);
            const u64 bits = u64(high) << 32 | low;
            double number;
            std::memcpy(&number, &bits, sizeof number);
            numbers::FloatText f = numbers::formatDouble(number, char(conversion), precision, (flags & kAlternate) != 0,
                                                         (flags & kPlus) != 0, (flags & kBlank) != 0);
            if (f.sign != 0)
                prefix += f.sign;
            text = std::move(f.text);
            source = reinterpret_cast<const u8*>(text.data());
            length = f.first;
            zeros1 = f.firstZeros;
            length2 = f.second;
            zeros2 = f.secondZeros;
            // '0' padding: what the width leaves over the parts, as zeros after the sign.
            if (!(flags & kLeft) && pad == '0')
            {
                const u32 left = width - u32(prefix.size()) - zeros - length - zeros1 - length2 - zeros2;
                if (nfs::s32(left) > 0)
                    zeros += left;
            }
            break;
        }
        case 'p':
        case 'P':
        {
            if (width == 0)
                width = 8;
            flags = u8(flags & 0xf9);
            const u32 value = args.next(4);
            if (flags & kFar)
                args.next(4);
            prefix = digitsOf(value, 16, conversion == 'P');
            if (prefix.size() < 8)
                prefix.insert(0, 8 - prefix.size(), '0');
            break;
        }
        case 'n':
        {
            const u32 target = args.next(4);
            if (flags & kFar)
                args.next(4);
            if (!(flags & kLong) && (flags & kShort))
                app->getMemory<u16>(target) = u16(out.count());
            else
                app->getMemory<u32>(target) = out.count();
            continue;
        }
        case 'S':
        case 'C':
            args.next(4);  // a wide string or character: nothing is made of it
            break;
        default:
            width = 0;
            prefix += char(conversion);
            break;
        }

        // The field: spaces before or after, the prefix, the zeros, the characters.
        const u32 parts = u32(prefix.size()) + zeros + length + zeros1 + length2 + zeros2;
        width -= parts;
        const u32 spaces = nfs::s32(width) > 0 ? width : 0;
        if (!(flags & kLeft) && pad == ' ')
            for (u32 i = 0; i < spaces; ++i)
                out.put(' ');
        for (const char ch : prefix)
            out.put(ch);
        for (u32 i = 0; nfs::s32(i) < nfs::s32(zeros); ++i)
            out.put('0');
        const u8* from = source;
        for (u32 i = 0; nfs::s32(i) < nfs::s32(length); ++i)
            out.put(char(*from++));
        for (u32 i = 0; nfs::s32(i) < nfs::s32(zeros1); ++i)
            out.put('0');
        for (u32 i = 0; nfs::s32(i) < nfs::s32(length2); ++i)
            out.put(char(*from++));
        for (u32 i = 0; nfs::s32(i) < nfs::s32(zeros2); ++i)
            out.put('0');
        if (flags & kLeft)
            for (u32 i = 0; i < spaces; ++i)
                out.put(' ');
    } while (*p != 0);
}

/* The text of the format at `format` with a typed caller's `words` -- or the game's va_list at the cell `cell`, which
 * is moved on past the arguments taken. */
std::string textOf(nfs::App* app, const u8* format, const arena::Words* words, u32* cell)
{
    std::string text;
    StringOut out(text);
    Arguments args{app, words, cell != nullptr ? *cell : 0};
    formatTo(out, app, format, args);
    if (cell != nullptr)
        *cell = args.pointer;
    return text;
}

u32 sprintfTo(nfs::App* app, char* buffer, const u8* format, const arena::Words* words, u32* cell)
{
    BufferOut out(buffer);
    Arguments args{app, words, cell != nullptr ? *cell : 0};
    formatTo(out, app, format, args);
    out.end();
    if (cell != nullptr)
        *cell = args.pointer;
    return out.count();
}

const u8* bytesAt(nfs::App* app, u32 address)
{
    return reinterpret_cast<const u8*>(placeOf(app, address));
}

const u8* bytesOf(const char* text)
{
    return reinterpret_cast<const u8*>(text);
}

}  // namespace

/* ---- The formatted ones as typed functions (crt.h) ---- */

nfs::u32 crt::sprintf(nfs::App* app, nfs::u32 buffer, nfs::u32 format,
                               arena::Words words)
{
    return host::sprintf(app, arena::memory(app, buffer), format, words);
}

nfs::u32 crt::host::sprintf(nfs::App* app, char* buffer, nfs::u32 format,
                                     const arena::Words& words)
{
    return sprintfTo(app, buffer, bytesAt(app, format), &words, nullptr);
}

nfs::u32 crt::host::sprintfText(nfs::App* app, char* buffer, const char* format,
                                         const arena::Words& words)
{
    return sprintfTo(app, buffer, bytesOf(format), &words, nullptr);
}

nfs::u32 crt::host::vsprintf(nfs::App* app, char* buffer, nfs::u32 format,
                                      nfs::u32& argp)
{
    return sprintfTo(app, buffer, bytesAt(app, format), nullptr, &argp);
}

nfs::u32 crt::host::vsprintfText(nfs::App* app, char* buffer, const char* format,
                                          nfs::u32& argp)
{
    return sprintfTo(app, buffer, bytesOf(format), nullptr, &argp);
}

std::string crt::host::format(nfs::App* app, nfs::u32 format, const arena::Words& words)
{
    return textOf(app, bytesAt(app, format), &words, nullptr);
}

std::string crt::host::formatText(nfs::App* app, const char* format,
                                           const arena::Words& words)
{
    return textOf(app, bytesOf(format), &words, nullptr);
}

nfs::u32 crt::fprintf(nfs::App* app, nfs::u32 stream, nfs::u32 format,
                               arena::Words words)
{
    return crt::putText(app, stream, textOf(app, bytesAt(app, format), &words, nullptr));
}

nfs::u32 crt::host::fprintf(nfs::App* app, nfs::u32 stream, const char* format,
                                     arena::Words words)
{
    return crt::putText(app, stream, textOf(app, bytesOf(format), &words, nullptr));
}

/* ---- scanf: the original's conversions.  The input is the string, its characters taken one at a time and put back as
 * the original's cget_string and uncget_string did; each conversion's pointer is the next of the caller's arguments,
 * what it stores going where that points. ---- */

namespace
{

constexpr u8 kAssign = 0x01, kEndOfInput = 0x02, kFarPointer = 0x04, kNearPointer = 0x08;
constexpr u8 kShortVar = 0x10, kLongVar = 0x20, kLongLongVar = 0x40, kSegmented = 0x80;

/* Whether the character `c` -- -1 for the end -- is white space or a digit. */
bool isSpace(u32 c)
{
    return (c >= 9 && c <= 13) || c == 32;
}

bool isDigit(u32 c)
{
    return c >= '0' && c <= '9';
}

/* The arguments' pointers, as va_arg takes them: the words a typed caller hands -- the game's addresses -- or the
 * host's pointers.  Past the last, the game's address 0. */
class ScanArguments
{
public:
    ScanArguments(nfs::App* app, const arena::Words& words) : app_(app), words_(&words) {}
    ScanArguments(nfs::App* app, std::initializer_list<void*> targets) : app_(app), targets_(targets) {}

    /* A conversion's pointer: the next argument -- a far one's offset and selector, the offset. */
    u8* pointer(bool far)
    {
        u8* const offset = next();
        if (far)
            next();
        return offset;
    }

private:
    u8* next()
    {
        if (words_ != nullptr)
            return reinterpret_cast<u8*>(placeOf(app_, taken_ < words_->count ? words_->word[taken_++] : 0));
        if (taken_ < targets_.size())
            return static_cast<u8*>(targets_.begin()[taken_++]);
        return &app_->getMemory<u8>(0);
    }

    nfs::App* app_;
    const arena::Words* words_ = nullptr;
    std::initializer_list<void*> targets_;
    unsigned taken_ = 0;
};

/* What the conversions share: the string's next character, the field's width (-1 for none), the flags, and the
 * arguments. */
struct Scan
{
    const u8* input;
    ScanArguments& arguments;
    u32 width = 0xffffffff;
    u8 flags = 0;

    /* The next character, or -1 at the string's end, which the flags note. */
    u32 get()
    {
        if (const u8 c = *input)
        {
            ++input;
            return c;
        }
        flags |= kEndOfInput;
        return 0xffffffff;
    }

    /* The character back. */
    void unget() { --input; }

    /* The next character while the field's width lasts -- -1 when it is over, or the input is. */
    u32 inField()
    {
        const u32 left = width--;
        if (left == 0)
            return 0xffffffff;
        const u32 c = get();
        return flags & kEndOfInput ? 0xffffffff : c;
    }

    bool assigning() const { return (flags & kAssign) != 0; }
    bool ended() const { return (flags & kEndOfInput) != 0; }
    /* The conversion's pointer, its flags' kind. */
    u8* target() { return arguments.pointer((flags & kFarPointer) != 0); }
};

void store(u8* to, u32 value)
{
    std::memcpy(to, &value, 4);
}

void storeHalf(u8* to, u16 value)
{
    std::memcpy(to, &value, 2);
}

/* The digit `c` is, in any base up to 16; 16 for none. */
u32 radixValue(u32 c)
{
    if (nfs::s32(c) >= 0x30 && nfs::s32(c) <= 0x39)
        return c - 0x30;
    if (nfs::s32(c) >= 0x41 && nfs::s32(c) <= 0x5a)
        c += 0x20;
    if (nfs::s32(c) >= 0x61 && nfs::s32(c) <= 0x66)
        return c - 0x57;
    return 0x10;
}

/* The format's options after a '%', at `p`, into the scan -- '*', the width, N or F, then h, l, w, L or I64; past
 * them. */
const u8* options(const u8* p, Scan& scan)
{
    scan.flags = (scan.flags | kAssign) & 3;
    scan.width = 0xffffffff;
    if (*p == '*')
    {
        scan.flags &= u8(~kAssign);
        ++p;
    }
    if (isDigit(*p))
    {
        u32 width = 0;
        for (u32 c = *p; isDigit(c); c = *++p)
            width = width * 10 + (c - 0x30);
        scan.width = width;
    }
    auto add = [&](u8 flag, u32 past) {
        scan.flags |= flag;
        p += past;
    };
    if (*p == 'N')
        add(kNearPointer, 1);
    else if (*p == 'F')
        add(kFarPointer, 1);
    const u8 size = *p;
    if (size == 'h')
        add(kShortVar, 1);
    else if (size == 'l' || size == 'w')
        add(kLongVar, 1);
    else if (size == 'L')
        add(kLongLongVar, 1);
    else if (size == 'I' && p[1] == '6' && p[2] == '4')
        add(kLongLongVar, 3);
    return p;
}

/* White space skipped: how much; the character after it put back, unless the input is over. */
u32 skipWhite(Scan& scan)
{
    u32 skipped = 0;
    while (isSpace(scan.get()))
        ++skipped;
    if (!scan.ended())
        scan.unget();
    return skipped;
}

/* %c and %C: the field's width of characters, 1 for none, into the argument -- %C's widened.  How many were read. */
u32 scanCharacters(Scan& scan)
{
    u8* target = nullptr;
    if (scan.assigning())
        target = scan.target();
    u32 width = scan.width;
    if (width == 0xffffffff)
        width = 1;
    u32 read = 0;
    for (; nfs::s32(width) > 0; --width)
    {
        const u32 c = scan.get();
        if (scan.ended())
            break;
        ++read;
        if (!scan.assigning())
            continue;
        if (!(scan.flags & kLongVar))
        {
            *target++ = u8(c);
            continue;
        }
        storeHalf(target, u16(c));
        target += 2;
    }
    return read;
}

/* %s and %S: white space skipped, then characters to the next, the field's width at most, into the argument with a 0
 * after -- %S's wide.  How many were read. */
u32 scanString(Scan& scan)
{
    const u32 size = scan.flags & kLongVar ? 2 : 1;
    u8* target = nullptr;
    if (scan.assigning())
        target = scan.target();
    u32 read = 0, c;
    for (;; ++read)
    {
        c = scan.get();
        if (!isSpace(c))
            break;
    }
    bool putBack = false;
    if (scan.ended())
        read = 0;
    else
    {
        putBack = true;
        const u32 width = scan.width--;
        if (width != 0)
            for (;;)
            {
                ++read;
                if (scan.assigning())
                {
                    if (size == 1)
                        *target = u8(c);
                    else
                        storeHalf(target, u16(c));
                    target += size;
                }
                c = scan.inField();
                if (c == 0xffffffff)
                {
                    putBack = false;
                    break;
                }
                if (isSpace(c))
                    break;
            }
    }
    if (putBack)
        scan.unget();
    if (scan.assigning() && nfs::s32(read) > 0)
    {
        if (size == 1)
            *target = 0;
        else
            storeHalf(target, 0);
    }
    return read;
}

/* %n: the characters read so far, `read`, into the argument -- a short for h. */
void reportRead(Scan& scan, u32 read)
{
    if (!scan.assigning())
        return;
    u8* const target = scan.target();
    if (scan.flags & kShortVar)
        storeHalf(target, u16(read));
    else
        store(target, read);
}

/* A [set]'s characters, the format's at `p`, as the bits of `set`; past its ']' -- one first is the set's. */
const u8* makeList(const u8* p, u8 (&set)[32])
{
    std::memset(set, 0, sizeof set);
    for (u32 c = *p++; c != 0;)
    {
        set[c >> 3] |= u8(1u << (c & 7));
        c = *p;
        if (c == 0)
            break;
        ++p;
        if (c == ']')
            break;
    }
    return p;
}

/* %[: characters in the set -- out of it, for a '^' first -- the field's width at most, into the argument with a 0
 * after; the format's place moved past the set.  How many were read. */
u32 scanSet(Scan& scan, const u8*& format)
{
    u8 set[32];
    const u32 outside = *format == '^' ? 1 : 0;
    if (outside)
        ++format;
    format = makeList(format, set);
    u8* target = nullptr;
    if (scan.assigning())
        target = scan.target();
    u32 read = 0;
    for (u32 width = scan.width; width != 0; --width)
    {
        const u32 c = scan.get();
        if (scan.ended())
            break;
        const bool in = (set[c >> 3] & (1u << (c & 7))) != 0;
        if ((in ? 0u : 1u) != outside)
        {
            scan.unget();
            break;
        }
        ++read;
        if (scan.assigning())
            *target++ = u8(c);
    }
    if (scan.assigning() && nfs::s32(read) > 0)
        *target = 0;
    return read;
}

/* %e, %f, %g, %E and %G: a number's characters -- sign, digits, a point, digits, an exponent -- gathered, then made a
 * double and stored, as a float but for l and L, into the argument; with h, the original's fixed point: a 16.16
 * number, its whole part made as the digits come, its fraction from the last digit back to the point, each over 10
 * as the original divides them.  How many characters were read; 0 for none of a number. */
u32 scanFloat(Scan& scan)
{
    std::string text;
    u32 read = 0, skipped = 0, fixed = 0, c;
    // The character into the text, the next one taken; false at -1.
    auto keep = [&] {
        text += char(c);
        c = scan.inField();
        return c != 0xffffffff;
    };
    auto next = [&] {
        c = scan.inField();
        return c != 0xffffffff;
    };
    bool digits = false;
    bool putBack = true;
    // The characters up to where the number ends, false where none of a number is put back.
    const auto gather = [&]() -> bool {
        for (;;)
        {
            c = scan.get();
            if (!isSpace(c))
                break;
            ++skipped;
        }
        if (scan.ended())
            return putBack = false;
        if (scan.width-- == 0)
            return true;
        if (c == '+' || c == '-')
        {
            text += char(c);
            const bool more = next();
            ++skipped;
            if (!more)
                return putBack = false;
        }
        if (!isDigit(c) && c != '.')
            return true;
        fixed = 0;
        if (isDigit(c))
        {
            digits = true;
            do
            {
                text += char(c);
                if (scan.flags & kShortVar)
                    fixed = (fixed & 0xffff) | u32(u16(c + (fixed >> 16) * 10 - 0x30)) << 16;
                ++read;
                if (!next())
                    return putBack = false;
            } while (isDigit(c));
        }
        if (c == '.')
        {
            if (!keep())
                return putBack = false;
            if (!digits && !isDigit(c))
                return true;
            ++read;
            while (isDigit(c))
            {
                ++read;
                if (!keep())
                    break;
            }
            if (scan.flags & kShortVar)
            {
                u32 fraction = 0;
                for (std::size_t q = text.size(); text[q - 1] != '.'; --q)
                {
                    fraction = (fraction & 0xff00ffff) | u32(u8(text[q - 1] - 0x30)) << 16;
                    fraction /= 10;
                }
                // The 16.16 number is stored whole: the whole part kept in its high half, the fraction's low half in
                // its low (read as it is below).
                fixed = (fixed & 0xffff0000) | (fraction & 0xffff);
            }
            if (c == 0xffffffff)
                return putBack = false;
        }
        if (scan.flags & kShortVar)
            return true;
        if (c != 'e' && c != 'E')
            return true;
        ++read;
        if (!keep())
            return putBack = false;
        if (c == '+' || c == '-')
        {
            ++read;
            if (!keep())
                return putBack = false;
        }
        if (!isDigit(c))
        {
            read = 0;
            return true;
        }
        do
        {
            ++read;
            if (!keep())
                return putBack = false;
        } while (isDigit(c));
        return true;
    };
    gather();
    if (putBack)
        scan.unget();
    if (nfs::s32(read) <= 0)
        return read;
    read += skipped;
    if (!scan.assigning())
        return read;
    u32 low = 0, high = 0;
    if (scan.flags & kShortVar)
    {
        if (text[0] == '-')
            fixed = 0 - fixed;
    }
    else
    {
        const double number = numbers::strtod(text.c_str(), nullptr, nullptr);
        std::memcpy(&low, &number, 4);
        std::memcpy(&high, reinterpret_cast<const u8*>(&number) + 4, 4);
    }
    u8* const to = scan.target();
    if (scan.flags & kShortVar)
        store(to, fixed);
    else if (scan.flags & (kLongVar | kLongLongVar))
    {
        store(to, low);
        store(to + 4, high);
    }
    else
        store(to, numbers::floatBitsOf(u64(high) << 32 | low));
    return read;
}

/* %d, %i, %o, %u, %x and %p: white space skipped, a sign where `sign` says the number has one, `base`'s digits -- 0 for
 * the number's own: 0x for 16, 0 for 8 -- and for a segmented one a ':' and an offset; stored as the flags say into
 * the argument, a long long for L and I64, the digits wrapping in 32 or 64 bits.  How many characters were read. */
u32 scanInteger(Scan& scan, u32 base, u32 sign)
{
    u64 value = 0;
    u32 small = 0, skipped = 0, read = 0, minus = '+', c;
    auto next = [&] {
        c = scan.inField();
        return c != 0xffffffff;
    };
    const bool longLong = (scan.flags & kLongLongVar) != 0;
    auto take = [&](u32 d) {
        if (longLong)
            value = value * base + d;
        else
            small = small * base + d;
    };
    auto digitOf = [&](u32 ch, u32& d) {
        d = radixValue(ch);
        return nfs::s32(d) < nfs::s32(base);
    };
    // The number's characters, false where the input is over and nothing is put back.
    const auto gather = [&]() -> bool {
        for (;;)
        {
            c = scan.get();
            if (!isSpace(c))
                break;
            ++skipped;
        }
        if (scan.ended())
            return false;
        if (scan.width-- == 0)
            return true;
        if (sign != 0 && (c == '+' || c == '-'))
        {
            minus = c;
            ++skipped;
            if (!next())
                return false;
        }
        if (base == 0 || (base == 16 && c == '0'))
        {
            const bool any = base == 0;
            if (c == '0')
            {
                read = 1;
                if (!next())
                    return false;
                if (c == 'x' || c == 'X')
                {
                    skipped += 2;
                    read = 0;
                    if (!next())
                        return false;
                    if (any)
                        base = 16;
                }
                else if (any)
                    base = 8;
            }
            else
                base = 10;
        }
        u32 d;
        while (digitOf(c, d))
        {
            take(d);
            ++read;
            if (!next())
                return false;
        }
        if (c == ':' && (scan.flags & kSegmented))
            for (;;)
            {
                ++read;
                if (!next())
                    return false;
                if (!digitOf(c, d))
                    break;
                take(d);
            }
        return true;
    };
    if (gather())
        scan.unget();
    if (longLong)
    {
        if (minus == '-')
            value = 0 - value;
        if (nfs::s32(read) > 0)
        {
            read += skipped;
            if (scan.assigning())
            {
                u8* const to = scan.target();
                store(to, u32(value));
                store(to + 4, u32(value >> 32));
            }
        }
    }
    else
    {
        if (minus == '-')
            small = 0 - small;
        if (nfs::s32(read) > 0)
        {
            read += skipped;
            if (scan.assigning())
            {
                u8* const to = scan.target();
                if (scan.flags & kShortVar)
                    storeHalf(to, u16(small));
                else
                    store(to, small);
            }
        }
    }
    return read;
}

/* The format at `format` over the input: white space in the format skips the input's, a character of it must be the
 * input's next, and a '%' a conversion.  How many arguments were assigned, or -1 for an input over before any. */
u32 scanFormat(Scan& scan, const u8* format)
{
    scan.flags &= u8(~kEndOfInput);
    u32 assigned = 0, read = 0;
    // The input's next must be `want`: false for the end of the scan.
    auto literal = [&](u32 want) {
        const u32 c = scan.get();
        if (c == want)
        {
            ++read;
            return true;
        }
        if (!scan.ended())
            scan.unget();
        return false;
    };
    // The format's directives in turn; false where the scan ends before the format or the input does.
    const auto directives = [&]() -> bool {
        for (;;)
        {
            const u32 f = *format++;
            if (f == 0)
                return false;
            if (isSpace(f))
                read += skipWhite(scan);
            else if (f != '%')
            {
                if (!literal(f))
                    return false;
            }
            else
            {
                const u8* const q = options(format, scan);
                format = q;
                const u32 kind = *q;
                if (kind != 0)
                    format = q + 1;
                u32 got = 0;
                bool converted = true;
                switch (kind)
                {
                case 'd': got = scanInteger(scan, 10, 1); break;
                case 'i': got = scanInteger(scan, 0, 1); break;
                case 'o': got = scanInteger(scan, 8, 1); break;
                case 'u': got = scanInteger(scan, 10, 0); break;
                case 'x': case 'X': case 'p': got = scanInteger(scan, 16, 1); break;
                case 'e': case 'f': case 'g': case 'E': case 'G':
                    got = scanFloat(scan);
                    break;
                case 'S':
                    scan.flags |= kLongVar;
                    got = scanString(scan);
                    break;
                case 's': got = scanString(scan); break;
                case '[': got = scanSet(scan, format); break;
                case 'C':
                    scan.flags |= kLongVar;
                    got = scanCharacters(scan);
                    break;
                case 'c': got = scanCharacters(scan); break;
                case 'n':
                    reportRead(scan, read);
                    converted = false;
                    break;
                case '%':
                    converted = false;
                    if (!literal('%'))
                        return false;
                    break;
                default:
                    converted = false;
                    break;
                }
                if (converted)
                {
                    if (nfs::s32(got) <= 0)
                        return false;
                    read += got;
                    if (scan.assigning())
                        ++assigned;
                }
            }
            if (scan.ended())
                return true;
        }
    };
    if (directives())
    {
        // The input over: a %n where the format goes on is still reported.
        if (*format == '%')
        {
            const u8* const q = options(format + 1, scan);
            format = q;
            if (*q == 'n')
                reportRead(scan, read);
        }
    }
    return assigned == 0 && scan.ended() ? 0xffffffff : assigned;
}

u32 sscanfOf(const u8* string, const u8* format, ScanArguments& arguments)
{
    Scan scan{string, arguments};
    return scanFormat(scan, format);
}

}  // namespace

nfs::u32 crt::sscanf(nfs::App* app, nfs::u32 string, nfs::u32 format, arena::Words words)
{
    ScanArguments arguments(app, words);
    return sscanfOf(bytesAt(app, string), bytesAt(app, format), arguments);
}

nfs::u32 crt::host::sscanf(nfs::App* app, const char* string, nfs::u32 format,
                                    std::initializer_list<void*> targets)
{
    ScanArguments arguments(app, targets);
    return sscanfOf(bytesOf(string), bytesAt(app, format), arguments);
}

nfs::u32 crt::host::sscanfText(nfs::App* app, const char* string, const char* format,
                                        std::initializer_list<void*> targets)
{
    ScanArguments arguments(app, targets);
    return sscanfOf(bytesOf(string), bytesOf(format), arguments);
}

}  // namespace nfs3hp
