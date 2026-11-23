#include "crt_internal.h"
#include "native_arena.h"
#include "crt.h"
#include "os_files.h"
#include "os_system.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

/* The game's FILEs.  A FILE the game keeps is a small number -- nonzero, 32 bits -- that this table maps to a stream
 * over one of the port's files (os::files): the host's file, found by the path rules the game's paths need.  No code
 * outside the library reads a FILE's fields.  The three standard streams are the numbers the game's data gives them,
 * __iob's three entries.
 *
 * A stream reads ahead and writes behind 4096 bytes, as the original's did; a text stream (the default; 'b' makes it
 * binary) writes a carriage return before each newline, drops a carriage return when reading (the byte after it
 * is taken instead) and ends at a ^Z. */

namespace nfs3hp
{
namespace
{

using nfs::u32;
using nfs::u8;

constexpr u32 kBufferBytes = 4096;
constexpr u32 kStandardIob = 0x566f58, kStandardBytes = 0x1a;  // stdin, stdout and stderr: the game's data's FILEs
constexpr u32 kFirstHandle = 0x7e000010;                       // the numbers the table hands out
constexpr u32 kEnd = 0xffffffff;

struct Stream
{
    os::Handle file = 0;
    bool readable = false, writable = false, append = false, binary = false;
    bool unbuffered = false;
    bool standard = false;
    bool atEof = false, error = false;
    std::vector<u8> in;   // read ahead
    std::size_t inAt = 0;
    std::vector<u8> out;  // written, not yet in the file
};

std::mutex g_tableMutex;
std::unordered_map<u32, std::unique_ptr<Stream>> g_streams;
u32 g_nextHandle = kFirstHandle;

/* The stream the number `handle` names, or null.  The standard ones are made when first asked for. */
Stream* find(nfs::App* app, u32 handle)
{
    std::lock_guard<std::mutex> lock(g_tableMutex);
    const auto found = g_streams.find(handle);
    if (found != g_streams.end())
        return found->second.get();
    if (handle < kStandardIob || handle >= kStandardIob + 3 * kStandardBytes
        || (handle - kStandardIob) % kStandardBytes != 0)
        return nullptr;
    const int n = int((handle - kStandardIob) / kStandardBytes);
    auto stream = std::make_unique<Stream>();
    stream->file = os::standardStream(app, n);
    stream->standard = true;
    stream->binary = true;
    stream->readable = n == 0;
    stream->writable = n != 0;
    stream->unbuffered = n != 0;
    Stream* const made = stream.get();
    g_streams[handle] = std::move(stream);
    return made;
}

/* The bytes of the stream's buffered writes into the file; false for an error. */
bool flushOut(nfs::App* app, Stream& s)
{
    if (s.out.empty())
        return true;
    bool good = true;
    if (s.append)
        os::files::seek(app, s.file, 0, os::files::From::end);
    std::size_t at = 0;
    while (at < s.out.size() && good)
    {
        nfs::u32 done = 0;
        if (!os::files::write(app, s.file, s.out.data() + at, nfs::u32(s.out.size() - at), done))
        {
            good = false;
            crt::setErrno(crt::kENOSPC);
        }
        else if (done == 0)
        {
            good = false;
            crt::setErrno(crt::kENOSPC);
        }
        at += done;
    }
    s.out.clear();
    if (!good)
        s.error = true;
    return good;
}

/* The bytes read ahead and not yet taken given back to the file: its place is the stream's again. */
void dropReadAhead(nfs::App* app, Stream& s)
{
    const std::size_t unread = s.in.size() - s.inAt;
    if (unread != 0)
        os::files::seek(app, s.file, -nfs::s32(unread), os::files::From::current);
    s.in.clear();
    s.inAt = 0;
}

/* Where the stream is: the file's place less what is read ahead, or more what is written behind; -1 for none. */
u32 position(nfs::App* app, Stream& s)
{
    const auto place = os::files::seek(app, s.file, 0, os::files::From::current);
    if (!place)
        return kEnd;
    return *place - nfs::u32(s.in.size() - s.inAt) + nfs::u32(s.out.size());
}

/* The read-ahead buffer filled from the file, after the buffered writes; false at the file's end. */
bool fill(nfs::App* app, Stream& s)
{
    if (!s.out.empty() && !flushOut(app, s))
        return false;
    s.in.assign(kBufferBytes, 0);
    s.inAt = 0;
    nfs::u32 done = 0;
    if (!os::files::read(app, s.file, s.in.data(), kBufferBytes, done))
        done = 0;
    s.in.resize(done);
    if (done == 0)
    {
        s.atEof = true;
        return false;
    }
    return true;
}

/* The next byte of the file, or -1 at its end. */
int takeByte(nfs::App* app, Stream& s)
{
    if (s.inAt >= s.in.size() && !fill(app, s))
        return -1;
    return s.in[s.inAt++];
}

/* fgetc's byte: in a text stream a carriage return gives way to the byte after it, ^Z is the end. */
int takeChar(nfs::App* app, Stream& s)
{
    int c = takeByte(app, s);
    if (!s.binary)
    {
        if (c == '\r')
            c = takeByte(app, s);
        if (c == 0x1a)
        {
            s.atEof = true;
            c = -1;
        }
    }
    return c;
}

/* Bytes into the stream's write buffer (a text stream's newlines made a carriage return and a newline), written when
 * it is full or the stream is unbuffered. */
bool putBytes(nfs::App* app, Stream& s, const u8* bytes, std::size_t count)
{
    if (s.in.size() != s.inAt)
        dropReadAhead(app, s);
    else
    {
        s.in.clear();
        s.inAt = 0;
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        if (!s.binary && bytes[i] == '\n')
            s.out.push_back('\r');
        s.out.push_back(bytes[i]);
        if (s.out.size() >= kBufferBytes && !flushOut(app, s))
            return false;
    }
    if (s.unbuffered)
        return flushOut(app, s);
    return true;
}

/* The stream closed: its writes flushed, and its file closed unless it is a standard one. */
u32 shutdown(nfs::App* app, Stream& s, bool closeFile)
{
    u32 result = 0;
    if (!flushOut(app, s))
        result = kEnd;
    if (closeFile && !s.standard)
        os::files::close(s.file);
    return result;
}

}  // namespace

/* fopen: the file as the mode's first letter says -- r an existing file, w one made or emptied, a one made or opened
 * and written at its end -- with a + for both reading and writing, b for binary; the stream, or 0. */
nfs::u32 crt::host::fopen(nfs::App* app, const char* name, const char* mode)
{
    if (name == nullptr || mode == nullptr)
        return 0;
    bool plus = false, binary = false;
    const char first = mode[0];
    if (first != 'r' && first != 'w' && first != 'a')
    {
        crt::setErrno(crt::kEINVAL);
        return 0;
    }
    bool plusSeen = false, kindSeen = false;
    for (const char* c = mode + 1; *c != 0; ++c)
    {
        if (*c == '+')
        {
            if (plusSeen)
                break;
            plus = plusSeen = true;
        }
        else if (*c == 't' || *c == 'b')
        {
            if (kindSeen)
                break;
            binary = *c == 'b';
            kindSeen = true;
        }
    }
    const os::files::Access access = plus ? os::files::Access::readWrite
                                          : first == 'r' ? os::files::Access::read : os::files::Access::write;
    const os::files::Create create = first == 'r'   ? os::files::Create::openExisting
                                     : first == 'w' ? os::files::Create::createAlways
                                                    : os::files::Create::openAlways;
    const auto opened = os::files::open(app, name, access, create);
    if (!opened)
    {
        crt::setErrno(crt::kENOENT);
        return 0;
    }
    auto stream = std::make_unique<Stream>();
    stream->file = *opened;
    stream->readable = plus || first == 'r';
    stream->writable = plus || first != 'r';
    stream->append = first == 'a';
    stream->binary = binary;
    if (stream->append)
        os::files::seek(app, stream->file, 0, os::files::From::end);
    std::lock_guard<std::mutex> lock(g_tableMutex);
    const u32 handle = g_nextHandle;
    g_nextHandle += 0x10;
    g_streams[handle] = std::move(stream);
    return handle;
}

nfs::u32 crt::fopen(nfs::App* app, nfs::u32 name, nfs::u32 mode)
{
    return host::fopen(app, arena::text(app, name), arena::text(app, mode));
}

nfs::u32 crt::feof(nfs::App* app, nfs::u32 stream)
{
    const Stream* const s = find(app, stream);
    return s != nullptr && s->atEof ? 1 : 0;
}

nfs::u32 crt::fclose(nfs::App* app, nfs::u32 stream)
{
    return streamShutdown(app, stream, 1);
}

/* __shutdown_stream: the stream given up and forgotten, its file closed if `close` is not 0; -1 for a stream not
 * open. */
nfs::u32 crt::streamShutdown(nfs::App* app, nfs::u32 stream, nfs::u32 close)
{
    std::unique_ptr<Stream> taken;
    {
        std::lock_guard<std::mutex> lock(g_tableMutex);
        const auto found = g_streams.find(stream);
        if (found == g_streams.end())
            return kEnd;
        taken = std::move(found->second);
        g_streams.erase(found);
    }
    return shutdown(app, *taken, close != 0);
}

nfs::u32 crt::host::fread(nfs::App* app, void* buffer, nfs::u32 size, nfs::u32 count,
                                   nfs::u32 stream)
{
    Stream* const s = find(app, stream);
    if (s == nullptr)
        return 0;
    if (!s->readable)
    {
        crt::setErrno(crt::kEBADF);
        s->error = true;
        return 0;
    }
    const u32 total = count * size;
    if (total == 0)
        return 0;
    u8* to = static_cast<u8*>(buffer);
    u32 read = 0;
    if (s->binary)
    {
        while (read < total)
        {
            if (s->inAt < s->in.size())
            {
                const u32 step = std::min<u32>(nfs::u32(s->in.size() - s->inAt), total - read);
                std::memcpy(to, s->in.data() + s->inAt, step);
                s->inAt += step;
                to += step;
                read += step;
                continue;
            }
            const u32 left = total - read;
            if (left >= kBufferBytes)
            {
                // Straight into the caller's memory, after what is written behind.
                if (!s->out.empty() && !flushOut(app, *s))
                    break;
                nfs::u32 done = 0;
                if (!os::files::read(app, s->file, to, left, done))
                    done = 0;
                if (done == 0)
                {
                    s->atEof = true;
                    break;
                }
                to += done;
                read += done;
                continue;
            }
            if (!fill(app, *s))
                break;
        }
    }
    else
    {
        while (read < total)
        {
            const int c = takeChar(app, *s);
            if (c < 0)
                break;
            *to++ = u8(c);
            ++read;
        }
    }
    return read / size;
}

nfs::u32 crt::fread(nfs::App* app, nfs::u32 buffer, nfs::u32 size, nfs::u32 count,
                             nfs::u32 stream)
{
    return host::fread(app, reinterpret_cast<u8*>(placeOf(app, buffer)), size, count, stream);
}

nfs::u32 crt::host::fwrite(nfs::App* app, const void* buffer, nfs::u32 size,
                                    nfs::u32 count, nfs::u32 stream)
{
    Stream* const s = find(app, stream);
    if (s == nullptr)
        return 0;
    if (!s->writable)
    {
        crt::setErrno(crt::kEBADF);
        s->error = true;
        return 0;
    }
    const u32 total = count * size;
    if (total == 0)
        return 0;
    if (!putBytes(app, *s, static_cast<const u8*>(buffer), total))
        return 0;
    return total / size;
}

nfs::u32 crt::fwrite(nfs::App* app, nfs::u32 buffer, nfs::u32 size, nfs::u32 count,
                              nfs::u32 stream)
{
    return host::fwrite(app, reinterpret_cast<u8*>(placeOf(app, buffer)), size, count, stream);
}

/* fseek: the buffered writes flushed and what was read ahead dropped, then the file moved: SEEK_CUR counts from where
 * the stream is, not the file; any other whence is EINVAL. */
nfs::u32 crt::fseek(nfs::App* app, nfs::u32 stream, nfs::u32 offset, nfs::u32 whence)
{
    Stream* const s = find(app, stream);
    if (s == nullptr)
        return kEnd;
    if (whence > 2)
    {
        crt::setErrno(crt::kEINVAL);
        return kEnd;
    }
    if (!flushOut(app, *s))
        return kEnd;
    // The place the stream is at, in the file's own count, for SEEK_CUR.
    nfs::s32 move = nfs::s32(offset);
    if (whence == 1)
        move -= nfs::s32(s->in.size() - s->inAt);
    s->in.clear();
    s->inAt = 0;
    s->atEof = false;
    const os::files::From from = whence == 1 ? os::files::From::current
                                 : whence == 2 ? os::files::From::end : os::files::From::start;
    if (!os::files::seek(app, s->file, move, from))
        return kEnd;
    return 0;
}

nfs::u32 crt::ftell(nfs::App* app, nfs::u32 stream)
{
    Stream* const s = find(app, stream);
    return s == nullptr ? kEnd : position(app, *s);
}

/* fflush: the stream's writes in its file, what it read ahead given back; for none, every stream's. */
nfs::u32 crt::fflush(nfs::App* app, nfs::u32 stream)
{
    if (stream == 0)
    {
        std::vector<Stream*> all;
        {
            std::lock_guard<std::mutex> lock(g_tableMutex);
            for (const auto& entry : g_streams)
                all.push_back(entry.second.get());
        }
        for (Stream* const s : all)
            flushOut(app, *s);
        return 0;
    }
    Stream* const s = find(app, stream);
    if (s == nullptr)
        return kEnd;
    const bool good = flushOut(app, *s);
    if (s->readable && !s->writable)
        dropReadAhead(app, *s);
    return good ? 0 : kEnd;
}

char* crt::host::fgets(nfs::App* app, char* buffer, nfs::u32 n, nfs::u32 stream)
{
    Stream* const s = find(app, stream);
    if (s == nullptr)
        return nullptr;
    if (!s->readable)
    {
        crt::setErrno(crt::kEBADF);
        s->error = true;
        return nullptr;
    }
    int c = 0;
    char* to = buffer;
    for (u32 left = n - 1; nfs::s32(left) > 0; --left)
    {
        c = takeChar(app, *s);
        if (c < 0)
            break;
        *to++ = char(u8(c));
        if (u8(c) == '\n')
            break;
    }
    if (c < 0 && (to == buffer || s->error))
        return nullptr;
    *to = 0;
    return buffer;
}

nfs::u32 crt::fgets(nfs::App* app, nfs::u32 buffer, nfs::u32 n, nfs::u32 stream)
{
    return host::fgets(app, arena::memory(app, buffer), n, stream) != nullptr ? buffer : 0;
}

namespace crt
{

u32 putText(nfs::App* app, u32 stream, const std::string& text)
{
    Stream* const s = find(app, stream);
    if (s == nullptr)
        return kEnd;
    if (!s->writable)
    {
        crt::setErrno(crt::kEBADF);
        s->error = true;
        return kEnd;
    }
    if (!putBytes(app, *s, reinterpret_cast<const u8*>(text.data()), text.size()))
        return kEnd;
    return u32(text.size());
}

void closeStreams(nfs::App* app)
{
    std::vector<std::unique_ptr<Stream>> all;
    {
        std::lock_guard<std::mutex> lock(g_tableMutex);
        for (auto& entry : g_streams)
            all.push_back(std::move(entry.second));
        g_streams.clear();
    }
    for (const auto& s : all)
        shutdown(app, *s, true);
}

}  // namespace crt
}  // namespace nfs3hp
