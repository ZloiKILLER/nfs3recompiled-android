#include <lib/file.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#ifdef _WIN32
# include <windows.h>
# include <io.h>
# include <direct.h>
#else
# include <unistd.h>
# include <dirent.h>
# include <fnmatch.h>
# define _open   open
# define _close  close
# define _dup    dup
# define _lseek  lseek
# define _read   read
# define _write  write
# define _unlink unlink
# define _chsize ftruncate
# define O_BINARY 0
#endif
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <SDL3/SDL.h>


namespace nfs
{

static std::string s_currentDirectory = "c:\\nfs2se\\";
static std::string s_dataDirectory = "./";
static std::string s_cdDirectory = "./";
static File::ReadSubstitute s_readSubstitute = nullptr;
/* The longest name a search hands back: what fitted the original's 260 bytes. */
static const size_t kNameLength = 259;

static std::string moveToRoot(const std::string& path)
{
    if (path.size() >= 2 && path[1] == ':')
    {
        /* Absolute Win32 path (e.g. D:\DATA\...) - map to CD directory */
        if (path.size() >= 3 && path[2] == '\\')
            return s_cdDirectory + std::string(path.begin() + 3, path.end());
        else
            return s_cdDirectory + std::string(path.begin() + 2, path.end());
    }
#ifndef _WIN32
    else if (path == "nul")
    {
        return "/dev/null";
    }
#endif
    else if (!path.empty() && (path[0] == '\\' || path[0] == '/'))
    {
        /* Rooted on the current drive: the install directory, not the cwd. */
        return s_dataDirectory + std::string(path.begin() + 1, path.end());
    }
    else
    {
        /* Relative path -- resolved against the current directory first, the
         * way Win32 does it.  The game lists its saves by moving into
         * fedata\save\, asking for *.trn, and moving straight back out; without
         * this the pattern was matched against the install root instead, so
         * every save, ghost and replay list came back empty while saving itself
         * worked -- saves are written through a path that carries its own
         * directory.
         *
         * A drive-lettered current directory is the game's own name for the
         * install root (it restores c:\nfs2se\ immediately afterwards), and
         * that is where relative paths already land, so only a relative
         * current directory contributes a prefix. */
        const bool currentIsRoot = s_currentDirectory == "\\"
                                || (s_currentDirectory.size() >= 2 && s_currentDirectory[1] == ':');
        return s_dataDirectory + (currentIsRoot ? std::string() : s_currentDirectory) + path;
    }
}

#ifndef _WIN32
/* Case-insensitive lookups that miss are common and can repeat fast: a stream
 * job retrying a bad path (see the showmad/WITH_MMX investigation, which hit
 * 10000+ opendir+readdir scans/sec on one missing file) or the game simply
 * probing for optional content that never showed up.  Cache the miss per
 * (directory, lowercased component) pair so a repeat is a hash lookup instead
 * of a directory scan.  Everything here that looks a path up -- the callers
 * of resolvePathCaseInsensitive() -- does so with the arena execution
 * context locked (only one arena thread is ever inside the port's file code at a
 * time), so this needs no locking of its own; the rest of this file's statics
 * (s_currentDirectory etc.) already rely on that same guarantee. */
static std::unordered_map<std::string, std::unordered_set<std::string>> s_missingComponentCache;

static void invalidateCaseInsensitiveCache()
{
    s_missingComponentCache.clear();
}
#endif

static std::string resolvePathCaseInsensitive(const std::string& path)
{
    if (path.empty())
        return path;

    std::string resolved;
    std::string::size_type start = 0;

    if (path[0] == '/')
    {
        resolved = "/";
        start = 1;
    }
    else if (path.size() >= 2 && path[0] == '.' && path[1] == '/')
    {
        resolved = "./";
        start = 2;
    }

    while (start < path.size())
    {
        std::string::size_type end = path.find('/', start);
        if (end == std::string::npos)
            end = path.size();

        std::string component(path, start, end - start);
        if (component.empty() || component == ".")
        {
            start = end + 1;
            continue;
        }

        /* Try exact match first */
        std::string candidate = resolved + component;
        struct stat st;
        if (stat(candidate.c_str(), &st) == 0)
        {
            resolved = candidate;
        }
        else
        {
#ifdef _WIN32
            /* Windows filesystems are case-insensitive; just append the
             * component as-is and let the OS handle it. */
            resolved += component;
#else
            /* Scan directory for a case-insensitive match */
            const char* dirToOpen = resolved.empty() ? "." : resolved.c_str();
            std::string lowerComponent = component;
            std::transform(lowerComponent.begin(), lowerComponent.end(), lowerComponent.begin(), ::tolower);
            auto& missingInDir = s_missingComponentCache[dirToOpen];
            bool found = false;
            if (missingInDir.count(lowerComponent) == 0)
            {
                DIR* dir = opendir(dirToOpen);
                if (dir)
                {
                    struct dirent* entry;
                    while ((entry = readdir(dir)) != nullptr)
                    {
                        if (strcasecmp(entry->d_name, component.c_str()) == 0)
                        {
                            resolved += entry->d_name;
                            found = true;
                            break;
                        }
                    }
                    closedir(dir);
                }
                if (!found)
                {
                    missingInDir.insert(lowerComponent);
                }
            }
            if (!found)
            {
                /* No match found, keep original (e.g. file to be created) */
                resolved += component;
            }
#endif
        }

        if (end < path.size())
            resolved += '/';

        start = end + 1;
    }

    return resolved;
}

/* Whether `a` comes before `b` as Windows lists a folder: by the names' capitals. */
static bool listedBefore(const FileEntry& a, const FileEntry& b)
{
    const auto before = [](char x, char y) {
        return ::toupper(static_cast<unsigned char>(x)) < ::toupper(static_cast<unsigned char>(y));
    };
    if (std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(), before))
        return true;
    if (std::lexicographical_compare(b.name.begin(), b.name.end(), a.name.begin(), a.name.end(), before))
        return false;
    return a.name < b.name;
}

FileEnumerator::FileEnumerator(const char* filename)
    :   m_pattern(moveToRoot(filename))
    ,   m_index(-1)
{
    std::transform(m_pattern.begin(), m_pattern.end(), m_pattern.begin(), ::tolower);
    SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "Enumerate %s", m_pattern.c_str());
    for (std::string::iterator it = m_pattern.begin(); it != m_pattern.end(); ++it)
        if (*it == '\\') *it = '/';
    /* hack - replace *.* with *
     * I hate windows
     */
    size_t pos = m_pattern.find("*.*");
    if (pos != std::string::npos)
        m_pattern.replace(pos, 3, "*");
    /* Case-insensitive file enumeration for Win32 compatibility */
    std::string dirPath, filePattern;
    size_t lastSlash = m_pattern.rfind('/');
    if (lastSlash != std::string::npos)
    {
        dirPath = m_pattern.substr(0, lastSlash);
        filePattern = m_pattern.substr(lastSlash + 1);
    }
    else
    {
        dirPath = ".";
        filePattern = m_pattern;
    }
    dirPath = resolvePathCaseInsensitive(dirPath);
    DIR* d = opendir(dirPath.c_str());
    if (d)
    {
        struct dirent* entry;
        while ((entry = readdir(d)) != nullptr)
        {
            if (fnmatch(filePattern.c_str(), entry->d_name, FNM_CASEFOLD) == 0)
            {
                std::string fullPath = dirPath + "/" + entry->d_name;
                struct stat buffer;
                /* An entry readdir just handed over can still fail to stat --
                 * a dangling symlink, or a delete racing us.  Reporting
                 * whatever the stack happened to hold as its size is worse
                 * than leaving the entry out. */
                if (stat(fullPath.c_str(), &buffer) != 0)
                    continue;
                FileEntry found;
                /* S_IFDIR is a value of the S_IFMT field, not a standalone bit:
                 * masking against it alone calls symlinks directories too. */
                found.directory = S_ISDIR(buffer.st_mode);
                found.size = nfs::u32(buffer.st_size);
                /* At most kNameLength characters, as the search has always cut them. */
                found.name.assign(entry->d_name, strnlen(entry->d_name, kNameLength));
                m_files.push_back(std::move(found));
            }
        }
        closedir(d);
        /* The game shows and numbers what it finds in the order found, and Windows gives the names in
         * order; the phone's file systems give any. */
        std::sort(m_files.begin(), m_files.end(), listedBefore);
        /* An empty result is normal for the optional file sets the game probes
         * for at startup, but it is also exactly what a save list that refuses
         * to show anything looks like -- and with the directory present there
         * is otherwise nothing at all to go on.  Once per pattern, so the
         * probing cannot flood the log. */
        if (m_files.empty())
        {
            static std::unordered_set<std::string> s_emptyLogged;
            if (s_emptyLogged.insert(m_pattern).second)
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "nothing matched %s in %s",
                            filePattern.c_str(), dirPath.c_str());
        }
    }
    else
    {
        /* A directory that is not there used to come back as an empty listing
         * with nothing logged anywhere -- indistinguishable, from the outside,
         * from a save folder that simply has no saves in it. */
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "unable to enumerate %s (errno %d)",
                     dirPath.c_str(), errno);
    }
}

FileEnumerator::~FileEnumerator()
{
}

bool FileEnumerator::findNext(FileEntry& entry)
{
    m_index++;
    if (size_t(m_index) >= m_files.size())
    {
        return false;
    }
    else
    {
        entry = m_files[m_index];
        return true;
    }
}

/* The original's CreateFileA fails on a directory unless FILE_FLAG_BACKUP_SEMANTICS
 * is given, which the game never does.  POSIX open() happily returns a descriptor
 * for one, and the failure only shows up later as EISDIR from read() -- which
 * the game reads as "file present but empty" instead of "file missing".  That
 * is how an empty filename turned into "showmad - no MAD chunks found": it
 * resolved to the data directory itself and opened successfully. */
#ifndef _WIN32
/* Makes every missing component of the path's parent, deepest last.  Reports
 * whether anything was actually created, so the caller only retries an open
 * that has a reason to succeed the second time. */
static bool createParentDirectories(const std::string& path)
{
    const size_t leaf = path.rfind('/');
    if (leaf == std::string::npos || leaf == 0)
        return false;
    bool created = false;
    for (size_t at = path.find('/', 1); at != std::string::npos && at <= leaf;
         at = path.find('/', at + 1))
    {
        const std::string parent = path.substr(0, at);
        if (mkdir(parent.c_str(), 0775) == 0)
        {
            created = true;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "created directory %s", parent.c_str());
        }
        else if (errno != EEXIST)
        {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "unable to create directory %s (errno %d)",
                         parent.c_str(), errno);
            return created;
        }
    }
    return created;
}
#endif

static bool isDirectory(int fd)
{
#ifdef _WIN32
    /* _open() already refuses directories here, matching CreateFileA. */
    NFS2_USE(fd);
    return false;
#else
    if (fd == -1)
        return false;
    struct stat st;
    return fstat(fd, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

File::File(int file, const char* name)
    :   m_file(_dup(file))
    ,   m_filename(name)
{
}

File::File(const File& other)
    // mode (0664) is meaningless without O_CREAT and the NDK's fortified
    // open() flags passing one as suspicious -- Werror on Android needs it gone.
    :   m_file(_open(other.m_filename.c_str(), O_RDONLY|O_BINARY))
    ,   m_filename(other.m_filename)
{
    if (isDirectory(m_file))
    {
        _close(m_file);
        m_file = -1;
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "opening file %s for Map", m_filename.c_str());
}

File::File(const char* path, Mode mode, Disposition disposition)
    :   m_file()
    ,   m_filename(moveToRoot(path))
{
    std::transform(m_filename.begin(), m_filename.end(), m_filename.begin(), ::tolower);
    for (std::string::iterator it = m_filename.begin(); it != m_filename.end(); ++it)
        if (*it == '\\') *it = '/';
    m_filename = resolvePathCaseInsensitive(m_filename);
    int openFlags = O_BINARY;
    switch(mode)
    {
    case Mode::read:
        openFlags |= O_RDONLY;
        break;
    case Mode::write:
        openFlags |= O_WRONLY;
        break;
    case Mode::readWrite:
        openFlags |= O_RDWR;
        break;
    }
    switch(disposition)
    {
    case Disposition::createNew:
        // CREATE_NEW: fails on a file that is there.  The runtime's fopen "w" asks for this first and
        // only then for createAlways, which empties the file; without O_EXCL a shorter rewrite kept
        // the old file's tail.
        openFlags |= O_CREAT | O_EXCL;
        break;
    case Disposition::createAlways:
        openFlags |= O_CREAT | O_TRUNC;
        break;
    case Disposition::openAlways:
        openFlags |= O_CREAT;
        break;
    case Disposition::openExisting:
        break;
    case Disposition::truncateExisting:
        openFlags |= O_TRUNC;
        break;
    }

#ifndef _WIN32
    /* openFlags carries O_CREAT for createNew/createAlways/openAlways: the
     * directory this file lives in may now contain something the negative
     * cache above doesn't know about, so drop it.  Cheap and rare next to the
     * lookups it protects. */
    if (openFlags & O_CREAT)
    {
        invalidateCaseInsensitiveCache();
    }
#endif
    /* A file the port hands over in its own version (File::setReadSubstitute):
     * only when opened to be read, never to be written or made. */
    if (s_readSubstitute && openFlags == (O_RDONLY | O_BINARY))
    {
        std::string substitute = s_readSubstitute(m_filename);
        if (!substitute.empty())
            m_filename = std::move(substitute);
    }
    m_file = _open(m_filename.c_str(), openFlags, 0664);
#ifndef _WIN32
    /* The original install had its directory tree laid down by the installer,
     * and the game leans on that: it opens fedata\save\*.trn straight out
     * without ever asking for the directory, and aborts outright when the open
     * fails.  Importing game data cannot be relied on to carry an empty folder
     * across, so a create that failed purely because a parent is missing gets
     * one retry with the parents made. */
    if (m_file == -1 && (openFlags & O_CREAT) && errno == ENOENT
        && createParentDirectories(m_filename))
    {
        invalidateCaseInsensitiveCache();
        m_file = _open(m_filename.c_str(), openFlags, 0664);
    }
#endif
    if (isDirectory(m_file))
    {
        _close(m_file);
        m_file = -1;
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "refusing to open directory %s as a file",
                     m_filename.c_str());
    }
    if (m_file == -1)
    {
        /* A missing optional file (a handful at startup are expected and
         * harmless -- see the port notes) logs once at Error.  A path that
         * keeps failing logs at Debug instead: the negative directory cache
         * above already makes a repeat cheap in CPU terms, but a retry loop
         * hammering Error-level logs is still expensive purely as Android
         * logcat IPC, and it was exactly that -- thousands of these a second
         * -- that made the missing showmad slot look like a hang. */
        static std::unordered_set<std::string> s_loggedOnce;
        if (s_loggedOnce.insert(m_filename).second)
        {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "unable to open file %s", m_filename.c_str());
        }
        else
        {
            SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "unable to open file %s", m_filename.c_str());
        }
    }
    else
    {
        SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "opening file %s", m_filename.c_str());
    }
}

File::~File()
{
    if (m_file != -1)
    {
        _close(m_file);
        SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "closing file %s", m_filename.c_str());
    }
}

nfs::u32 File::seek(nfs::u32 mode, nfs::s32 offset)
{
    int seekMode = 0;
    switch(mode)
    {
    case 0:
        seekMode = SEEK_SET;
        break;
    case 1:
        seekMode = SEEK_CUR;
        break;
    case 2:
        seekMode = SEEK_END;
        break;
    default:
        NFS2_ASSERT(false);
        break;
    }
    nfs::u32 result = _lseek(m_file, offset, seekMode);
    return result;
}

nfs::u32 File::read(void* buffer, nfs::u32 max, nfs::u32* totalRead)
{
    /* A single read() is not guaranteed to fill the buffer even without
     * hitting EOF or an error -- POSIX explicitly allows short reads for
     * regular files, and on Android /sdcard is FUSE-backed, which is a
     * plausible source of one.  This turned out NOT to be the cause of
     * "showmad - no MAD chunks found" (still reproduces with this loop in
     * place), but looping to fill the request is correct regardless and
     * costs nothing extra when a single read() already satisfies it, so it
     * stays.  NFS_TRACE_API also logs every call here now to see the actual
     * byte counts on device instead of guessing again. */
    nfs::u8* dst = static_cast<nfs::u8*>(buffer);
    nfs::u32 done = 0;
    int iterations = 0;
    while (done < max)
    {
        ++iterations;
        const int n = ::_read(m_file, dst + done, max - done);
        if (App::traceApi())
        {
            SDL_Log("[API] File::read iter=%d requested=%u thisCall=%d done=%u errno=%d",
                    iterations, unsigned(max - done), n, unsigned(done), n < 0 ? errno : 0);
        }
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            *totalRead = done;
            return done > 0; /* matches the original: -1 only fails a call that read nothing */
        }
        if (n == 0)
            break; /* EOF */
        done += nfs::u32(n);
    }
    *totalRead = done;
    return true;
}

nfs::u32 File::write(const void* buffer, nfs::u32 max, nfs::u32* totalWritten)
{
    *totalWritten = ::_write(m_file, buffer, max);
    return *totalWritten == max;
}

nfs::u32 File::truncate()
{
    SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "Truncating file %s", m_filename.c_str());
    return _chsize(m_file, _lseek(m_file, 0, 1)) == 0;
}

nfs::u32 File::size() const
{
    struct stat buffer;
    fstat(m_file, &buffer);
    return buffer.st_size;
}

const std::string& File::getCurrentDirectory()
{
    return s_currentDirectory;
}

void File::setCurrentDirectory(const char* path)
{
    /* An empty argument used to read back() off an empty string.  Win32 would
     * reject it; treating it as "no change of directory" is the harmless
     * reading, and it now actually matters because relative paths resolve
     * against this. */
    s_currentDirectory = path ? path : "";
    if (s_currentDirectory.empty())
        s_currentDirectory = "\\";
    else if (s_currentDirectory.back() != '\\')
        s_currentDirectory.append("\\");
}

void File::setDataDirectory(const char* path)
{
    s_dataDirectory = path;
    if (s_dataDirectory.back() != '/')
        s_dataDirectory.append("/");
}

void File::setReadSubstitute(ReadSubstitute substitute)
{
    s_readSubstitute = substitute;
}

void File::setCdDirectory(const char* path)
{
    s_cdDirectory = path;
    if (s_cdDirectory.back() != '/')
        s_cdDirectory.append("/");
}

nfs::u32 File::remove(const char *filename)
{
    std::string f = moveToRoot(filename);
    std::transform(f.begin(), f.end(), f.begin(), ::tolower);
    for (std::string::iterator it = f.begin(); it != f.end(); ++it)
        if (*it == '\\') *it = '/';
    f = resolvePathCaseInsensitive(f);
    if (_unlink(f.c_str()) != 0)
    {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "unable to delete file %s", filename);
        return 0;
    }
    else
    {
        SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "Deleting file %s", filename);
#ifndef _WIN32
        invalidateCaseInsensitiveCache();
#endif
        return 1;
    }
}

/* Whether `error` says that the disk cannot take the bytes, whatever file they are for. */
static bool diskAtFault(int error)
{
    return error == ENOSPC || error == EDQUOT || error == EIO || error == EROFS;
}

/* The `count` bytes at `data` written to the file at `path`, made or emptied first, and brought to the
 * disk.  0, or the errno of what failed. */
static int writeWhole(const std::string& path, const void* data, nfs::u32 count)
{
    const int openFlags = O_WRONLY | O_CREAT | O_TRUNC | O_BINARY;
    int file = _open(path.c_str(), openFlags, 0664);
    /* The first save there is may have no folder yet, as in File::File. */
    if (file == -1 && errno == ENOENT && createParentDirectories(path))
        file = _open(path.c_str(), openFlags, 0664);
    if (file == -1)
        return errno;
    const nfs::u8* const bytes = static_cast<const nfs::u8*>(data);
    int error = 0;
    for (nfs::u32 done = 0; done < count && error == 0;)
    {
        const ssize_t n = ::_write(file, bytes + done, count - done);
        if (n > 0)
            done += nfs::u32(n);
        else if (n == 0)
            error = ENOSPC;  // nothing taken, and no word why
        else if (errno != EINTR)
            error = errno;
    }
    /* A file system that has no fsync is not a failure: the bytes are written. */
    if (error == 0 && ::fsync(file) != 0 && diskAtFault(errno))
        error = errno;
    if (_close(file) != 0 && error == 0 && diskAtFault(errno))
        error = errno;
    return error;
}

nfs::u32 File::replaceWith(App* app, const char* path, const void* data, nfs::u32 count)
{
    std::string target = moveToRoot(path);
    std::transform(target.begin(), target.end(), target.begin(), ::tolower);
    std::replace(target.begin(), target.end(), '\\', '/');
    target = resolvePathCaseInsensitive(target);
    const std::string part = target + ".part";
    /* Only the disk's work is done without the context: the name cache is the context's to guard. */
    app->unlockContext();
    int error = writeWhole(part, data, count);
    bool removePart = error != 0;
    if (error == 0 && ::rename(part.c_str(), target.c_str()) != 0)
    {
        error = errno;
        removePart = true;
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "unable to move %s into place (errno %d)", part.c_str(),
                    error);
        /* A folder that refuses the move alone: the file written over, as the game did.  Not when the
         * disk is at fault: that would empty the one good copy. */
        if (!diskAtFault(error))
        {
            error = writeWhole(target, data, count);
            removePart = error == 0;  // else it is the only whole copy left
        }
    }
    if (removePart)
        _unlink(part.c_str());
    app->lockContext();
    invalidateCaseInsensitiveCache();
    if (error != 0)
    {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "unable to save %s (errno %d)", target.c_str(), error);
        return 0;
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "saved %s, %u bytes", target.c_str(), unsigned(count));
    return 1;
}

/* The game's path as the host writes it, its case kept. */
static std::string hostPath(const char* path)
{
    std::string f = moveToRoot(path);
    std::replace(f.begin(), f.end(), '\\', '/');
    return f;
}

nfs::u32 File::removeDirectory(const char* path)
{
    const std::string f = resolvePathCaseInsensitive(hostPath(path));
#ifdef _WIN32
    const int result = ::_rmdir(f.c_str());
#else
    const int result = ::rmdir(f.c_str());
#endif
    if (result != 0)
    {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "unable to remove directory %s (errno %d)",
                     f.c_str(), errno);
        return 0;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "removed directory %s", f.c_str());
#ifndef _WIN32
    invalidateCaseInsensitiveCache();
#endif
    return 1;
}

bool File::directoryExists(const char* path)
{
    const std::string f = resolvePathCaseInsensitive(hostPath(path));
    struct stat st;
    return stat(f.c_str(), &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
}

/* The game creates its save directory on first run; before this existed the
 * call was a stub that only ever reported failure, so nothing was created and
 * every later save into it failed to open.  Only the leaf is created, and an
 * existing directory reports failure, both matching Win32 -- the game already
 * copes with that, since on a normal install the directory is always there. */
nfs::u32 File::createDirectory(const char* path)
{
    /* Resolves the parents that do exist to their real casing and leaves the
     * leaf alone, which is exactly what has to be created -- with the case the
     * game wrote it in, as Win32 makes it: the game knows its own car folders,
     * "P000" and on, by their capital P. */
    const std::string f = resolvePathCaseInsensitive(hostPath(path));
#ifdef _WIN32
    const int result = ::_mkdir(f.c_str());
#else
    const int result = ::mkdir(f.c_str(), 0775);
#endif
    if (result != 0)
    {
        if (errno != EEXIST)
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "unable to create directory %s (errno %d)",
                         f.c_str(), errno);
        return 0;
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "created directory %s", f.c_str());
#ifndef _WIN32
    /* The negative lookup cache may have recorded this path as missing. */
    invalidateCaseInsensitiveCache();
#endif
    return 1;
}

}

