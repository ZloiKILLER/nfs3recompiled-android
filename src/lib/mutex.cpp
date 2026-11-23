#include <lib/mutex.h>
#include <SDL3/SDL.h>

namespace nfs
{

Mutex::Mutex(const char* name)
    :   m_mutex(SDL_CreateMutex())
    ,   m_name(name)
    ,   m_count(0)
{
}

Mutex::~Mutex()
{
    SDL_DestroyMutex(m_mutex);
}

void Mutex::lock()
{
    SDL_LockMutex(m_mutex);
    m_count++;
}

bool Mutex::tryLock()
{
    if (!SDL_TryLockMutex(m_mutex))
    {
        return false;
    }
    m_count++;
    return true;
}

void Mutex::unlock()
{
    NFS2_ASSERT(m_count > 0);
    m_count--;
    SDL_UnlockMutex(m_mutex);
}

nfs::u32 Mutex::unlockAll()
{
    const nfs::u32 depth = m_count;
    m_count = 0;
    for (nfs::u32 i = 0; i < depth; ++i)
    {
        SDL_UnlockMutex(m_mutex);
    }
    return depth;
}

}
