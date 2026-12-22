#include "os_files.h"

#include <SDL3/SDL.h>
#include <cstring>
#include <lib/file.h>
#include <lib/memmap.h>
#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>

namespace nfs3hp
{
namespace os
{
namespace files
{

namespace
{

/* src/lib's File takes its mode and disposition as its own. */
nfs::File::Mode fileMode(Access access)
{
    switch (access)
    {
    case Access::read:
        return nfs::File::Mode::read;
    case Access::write:
        return nfs::File::Mode::write;
    case Access::readWrite:
        break;
    }
    return nfs::File::Mode::readWrite;
}

nfs::File::Disposition fileDisposition(Create create)
{
    switch (create)
    {
    case Create::openExisting:
        return nfs::File::Disposition::openExisting;
    case Create::createNew:
        return nfs::File::Disposition::createNew;
    case Create::createAlways:
        return nfs::File::Disposition::createAlways;
    case Create::openAlways:
        return nfs::File::Disposition::openAlways;
    case Create::truncateExisting:
        break;
    }
    return nfs::File::Disposition::truncateExisting;
}

/* What a number holds: an open host file, or a search. */
struct Held
{
    std::shared_ptr<nfs::File> file;
    std::shared_ptr<nfs::FileEnumerator> search;
};

/* The numbers' range: past the threads' (0x40000001 on), below the Watcom runtime's own (0x80000001 on, __NTGetFakeHandle's). */
constexpr Handle kFirstNumber = 0x60000001;

/* What follows is never destroyed: the process may end (System.exit) with a game's thread still
 * in a read.  A read or a write holds its file while the context is let go: a close meanwhile lets
 * the number go, and the file goes with the read's end. */
std::mutex& s_heldLock = *new std::mutex;
std::unordered_map<Handle, Held>& s_held = *new std::unordered_map<Handle, Held>;
Handle s_next = kFirstNumber;

Handle hold(Held held)
{
    const std::lock_guard<std::mutex> guard(s_heldLock);
    const Handle number = s_next++;
    s_held.emplace(number, std::move(held));
    return number;
}

std::shared_ptr<nfs::File> fileOf(Handle handle)
{
    const std::lock_guard<std::mutex> guard(s_heldLock);
    const auto found = s_held.find(handle);
    return found != s_held.end() ? found->second.file : nullptr;
}

std::shared_ptr<nfs::FileEnumerator> searchOf(Handle handle)
{
    const std::lock_guard<std::mutex> guard(s_heldLock);
    const auto found = s_held.find(handle);
    return found != s_held.end() ? found->second.search : nullptr;
}

void found(const nfs::FileEntry& entry, Found& out)
{
    out.name = entry.name;
    out.directory = entry.directory;
    out.size = entry.size;
}

}  // namespace

std::optional<Handle> open(App* app, const char* path, Access access, Create create)
{
    std::shared_ptr<nfs::File> file = std::make_shared<nfs::File>(path, fileMode(access), fileDisposition(create));
    if (!*file)
    {
        if (App::traceApi())
            SDL_Log("[API] open '%s' name@0x%x access=%d -> FAILED", path, unsigned(app->arenaAddress(path)),
                    int(access));
        return std::nullopt;
    }
    const Handle handle = hold(Held{std::move(file), nullptr});
    if (App::traceApi())
        SDL_Log("[API] open '%s' name@0x%x access=%d -> handle=0x%x", path, unsigned(app->arenaAddress(path)),
                int(access), unsigned(handle));
    return handle;
}

bool read(App* app, Handle file, void* buffer, nfs::u32 length, nfs::u32& done)
{
    const std::shared_ptr<nfs::File> f = fileOf(file);
    if (!f)
    {
        if (App::traceApi())
            SDL_Log("[API] read h=0x%x requested=%u -> not a file", unsigned(file), unsigned(length));
        return false;
    }
    app->unlockContext();
    const bool read = f->read(buffer, length, &done) != 0;
    app->lockContext();
    if (App::traceApi())
        SDL_Log("[API] read h=0x%x requested=%u -> ok=%d read=%u", unsigned(file), unsigned(length), int(read),
                unsigned(done));
    return read;
}

bool write(App* app, Handle file, const void* buffer, nfs::u32 length, nfs::u32& done)
{
    const std::shared_ptr<nfs::File> f = fileOf(file);
    if (!f)
        return false;
    app->unlockContext();
    const bool written = f->write(buffer, length, &done) != 0;
    app->lockContext();
    return written;
}

bool save(App* app, const char* path, const void* data, nfs::u32 length)
{
    return nfs::File::replaceWith(app, path, data, length) != 0;
}

std::optional<nfs::u32> seek(App* app, Handle file, nfs::s32 offset, From from)
{
    NFS2_USE(app);
    const std::shared_ptr<nfs::File> f = fileOf(file);
    const nfs::u32 place = f ? f->seek(nfs::u32(from), offset) : 0xffffffff;
    if (App::traceApi())
        SDL_Log("[API] seek h=0x%x from=%d distance=%d -> %u", unsigned(file), int(from), int(offset),
                unsigned(place));
    if (place == 0xffffffff)
        return std::nullopt;
    return place;
}

std::optional<nfs::u32> size(App* app, Handle file)
{
    NFS2_USE(app);
    const std::shared_ptr<nfs::File> f = fileOf(file);
    if (!f)
        return std::nullopt;
    return f->size();
}

bool truncate(App* app, Handle file)
{
    NFS2_USE(app);
    const std::shared_ptr<nfs::File> f = fileOf(file);
    return f && f->truncate() != 0;
}

nfs::u32 copyToMemory(App* app, Handle file, nfs::u32 length)
{
    const std::shared_ptr<nfs::File> f = fileOf(file);
    if (!f)
        return 0;
    // The file opened once more, to be read: its own place, closed when the copy is made.
    nfs::File reading(*f);
    app->unlockContext();
    nfs::MemMap* block = nullptr;
    try
    {
        block = new nfs::MemMap(length);
    }
    catch (const std::bad_alloc&)
    {
        app->lockContext();
        return 0;
    }
    void* data = &app->getMemory<char>(block->getBlockStart());
    reading.seek(0, 0);
    nfs::u32 done = 0;
    reading.read(data, length, &done);
    NFS2_ASSERT(done == length);
    app->lockContext();
    if (App::traceApi())
        SDL_Log("[API] copyToMemory h=0x%x requested=%u read=%u -> addr=0x%x", unsigned(file), unsigned(length),
                unsigned(done), unsigned(block->getBlockStart()));
    return block->getBlockStart();
}

bool close(Handle handle)
{
    Held held;
    {
        const std::lock_guard<std::mutex> guard(s_heldLock);
        const auto found = s_held.find(handle);
        if (found == s_held.end() || !found->second.file)
            return false;
        held = std::move(found->second);
        s_held.erase(found);
    }
    // The file goes here, outside the lock -- or with the last read or write that still holds it.
    return true;
}

Handle standard(int stream)
{
    static const char* const kNames[] = {"stdin", "stdout", "stderr"};
    return hold(Held{std::make_shared<nfs::File>(stream, kNames[stream]), nullptr});
}

bool remove(const char* path)
{
    return nfs::File::remove(path) != 0;
}

bool makeDirectory(const char* path)
{
    return path && nfs::File::createDirectory(path) != 0;
}

bool removeDirectory(const char* path)
{
    return path && nfs::File::removeDirectory(path) != 0;
}

bool isDirectory(const char* path)
{
    return path && nfs::File::directoryExists(path);
}

void setCurrentDirectory(const char* path)
{
    /* Worth a line: the value is remembered but relative paths do not resolve against it, so
     * anything the game reaches by setting a directory and then using a bare name looks in the
     * data root instead. */
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "SetCurrentDirectory %s", path ? path : "(null)");
    nfs::File::setCurrentDirectory(path);
}

const std::string& currentDirectory()
{
    return nfs::File::getCurrentDirectory();
}

bool isFile(const char* path)
{
    nfs::File file(path, nfs::File::Mode::read, nfs::File::Disposition::openExisting);
    return file;
}

std::optional<Handle> findFirst(App* app, const char* pattern, Found& out)
{
    NFS2_USE(app);
    std::shared_ptr<nfs::FileEnumerator> search = std::make_shared<nfs::FileEnumerator>(pattern);
    nfs::FileEntry data;
    if (!search->findNext(data))
        return std::nullopt;
    found(data, out);
    return hold(Held{nullptr, std::move(search)});
}

bool findNext(App* app, Handle search, Found& out)
{
    NFS2_USE(app);
    const std::shared_ptr<nfs::FileEnumerator> enumerator = searchOf(search);
    nfs::FileEntry data;
    if (!enumerator || !enumerator->findNext(data))
        return false;
    found(data, out);
    return true;
}

bool findClose(Handle search)
{
    std::shared_ptr<nfs::FileEnumerator> held;
    {
        const std::lock_guard<std::mutex> guard(s_heldLock);
        const auto found = s_held.find(search);
        if (found == s_held.end() || !found->second.search)
            return false;
        held = std::move(found->second.search);
        s_held.erase(found);
    }
    return true;
}

FullPath fullPath(const char* name)
{
    static const char kRoot[] = "C:\\nfs2se\\";
    return FullPath{std::string(kRoot) + name, nfs::u32(sizeof kRoot - 1)};
}

}  // namespace files
}  // namespace os
}  // namespace nfs3hp
