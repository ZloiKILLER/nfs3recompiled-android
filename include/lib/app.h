#ifndef LIB_APP_H_
#define LIB_APP_H_

#include    <game_types.h>
#include    <game_thread.h>
#include    <game_float.h>
#include    <lib/memmap.h>
#include    <atomic>
#include    <cstdint>
#include    <map>
#include    <string>
#include    <unordered_map>
#include    <vector>
#include    <SDL3/SDL.h>

namespace nfs
{

class App;
class Mutex;
class MemMap;

/* A function of the game's the port runs on a host thread of its own (the multimedia timer's
 * callback): handed its parameter, its result returned. */
typedef nfs::u32 (*EntryFunction)(App* application, nfs::u32 parameter);

template< typename T >
struct MemoryAccessor
{
    friend class App;
private:
    MemoryAccessor(nfs::u8* address) : address(address) {}
    nfs::u8* address;

public:
    MemoryAccessor(const MemoryAccessor& other) = default;
    MemoryAccessor& operator=(const MemoryAccessor& other)
    {
        if (this != &other)
        {
            T value = other;
            memcpy(address, &value, sizeof(T));
        }
        return *this;
    }
    operator T() const { T result; memcpy(&result, address, sizeof(T)); return result; }
    MemoryAccessor& operator=(T value) { memcpy(address, &value, sizeof(T)); return *this; }
    T operator-=(T value) { T result = *this; result -= value; memcpy(address, &result, sizeof(T)); return result; }
    T operator+=(T value) { T result = *this; result += value; memcpy(address, &result, sizeof(T)); return result; }
    T operator|=(T value) { T result = *this; result |= value; memcpy(address, &result, sizeof(T)); return result; }
    T operator&=(T value) { T result = *this; result &= value; memcpy(address, &result, sizeof(T)); return result; }
    T operator^=(T value) { T result = *this; result ^= value; memcpy(address, &result, sizeof(T)); return result; }
    T operator>>=(T value) { T result = *this; result >>= value; memcpy(address, &result, sizeof(T)); return result; }
    T operator<<=(T value) { T result = *this; result <<= value; memcpy(address, &result, sizeof(T)); return result; }
    T operator++(int) { T result = *this; T newValue = result; newValue++; memcpy(address, &newValue, sizeof(T)); return result; }
    T operator--(int) { T result = *this; T newValue = result; newValue--; memcpy(address, &newValue, sizeof(T)); return result; }
    T operator++() { T result = *this; T newValue = result; newValue++; memcpy(address, &newValue, sizeof(T)); return newValue; }
    T operator--() { T result = *this; T newValue = result; newValue--; memcpy(address, &newValue, sizeof(T)); return newValue; }
    T* operator&() { return reinterpret_cast<T*>(address); }
};

template<>
struct MemoryAccessor<nfs::Float80>
{
    friend class App;
private:
    MemoryAccessor(nfs::u8* address) : address(address) {}
    nfs::u8* address;

public:
    MemoryAccessor(const MemoryAccessor& other) = default;
    MemoryAccessor& operator=(const MemoryAccessor& other) = delete;
    operator nfs::Float() const { nfs::Float80Data result; memcpy(&result, address, sizeof(nfs::Float80Data)); return double(nfs::Float80(result)); }
    MemoryAccessor& operator=(nfs::Float value) { nfs::Float80 f80value(value); memcpy(address, &f80value.data, sizeof(nfs::Float80Data)); return *this; }
    operator nfs::Float80() const { nfs::Float80Data result; memcpy(&result, address, sizeof(nfs::Float80Data)); return nfs::Float80(result); }
    MemoryAccessor& operator=(nfs::Float80 value) { memcpy(address, &value.data, sizeof(nfs::Float80Data)); return *this; }
};

template<>
struct MemoryAccessor<void>
{
    friend class App;
private:
    MemoryAccessor(nfs::u8* address) : address(address) {}
    nfs::u8* address;

public:
    MemoryAccessor(const MemoryAccessor& other) = default;
    MemoryAccessor& operator=(const MemoryAccessor& other) = delete;
    void* operator&() { return reinterpret_cast<void*>(address); }
};

template<>
struct MemoryAccessor<const void>
{
    friend class App;
private:
    MemoryAccessor(nfs::u8* address) : address(address) {}
    nfs::u8* address;

public:
    MemoryAccessor(const MemoryAccessor& other) = default;
    MemoryAccessor& operator=(const MemoryAccessor& other) = delete;
    const void* operator&() { return reinterpret_cast<const void*>(address); }
};

class App
{
public:
    template< typename T >
    inline MemoryAccessor<T> getMemory(nfs::u32 address)
    {
#ifdef NFS_MEMORY_CHECK
        if (address - 0x6fbb40u < 0x20f0u)
            settingsTouched(address);
#endif
        return MemoryAccessor<T>{memoryBase() + address};
    }

    /* The arena's first byte, for getMemory and for a block reached by its own pointer (gameSettings).
     * m_memory is set once, in the constructor, but the compiler does not know that: without type-based
     * aliasing any store into the arena might have changed it, and it was read again after every one.  Read
     * by an asm that tells of no memory, it is the same for the same App all along, and one read serves a
     * whole function; the constructor sees to it that the store is there to be read. */
    inline nfs::u8* memoryBase() const
    {
#if (defined(__aarch64__) || defined(__arm__)) && defined(__GNUC__)
        nfs::u8* base;
        __asm__("ldr %0, [%1]" : "=r"(base) : "r"(&m_memory));
        return base;
#else
        return m_memory;
#endif
    }

#ifdef NFS_MEMORY_CHECK
    /* A diagnostic build's: an access by address to the settings block (0x6fbb40, 0x20f0 bytes), which
     * goes through gameSettings() or placeOf() only; each place that does it logged once. */
    [[gnu::noinline]] static void settingsTouched(nfs::u32 address);
#endif

    /* Reverse of getMemory(): turn a host pointer that lives inside the arena
     * address space back into the arena address the game itself sees.  Only
     * used by NFS_TRACE_API logging, where knowing *which* arena buffer a
     * string came from is what separates "the game handed us an empty name"
     * from "our layer read the wrong place". */
    inline nfs::u32 arenaAddress(const void* pointer) const
    {
        return pointer ? nfs::u32(static_cast<const nfs::u8*>(pointer) - memoryBase()) : 0;
    }

    /* The program's start, `function`, run on the main thread's game thread state (m_ts, thisThread):
     * 1 MB of room in the arena for its records (arena::Locals), the context taken. */
    typedef void (*ThreadFunction)(App* application);
    void runThreadFunction(ThreadFunction function);
    /* `callback` run with `parameter` on a game thread state of this host thread's own, for callbacks a
     * host thread makes over and over (the timer's): its room for records stays mapped between calls. */
    int runCallback(EntryFunction callback, nfs::u32 parameter);

    void lockContext();
    void unlockContext();

    /* Safepoints.  One arena thread runs at a time, holding the execution
     * context, and it only let go of it inside some API calls; a loop that
     * waits for another arena thread without calling one of those -- the
     * showcase's exit waiting for the sound thread to stop the narration
     * (0x4e7b28) -- could keep that thread out for good, where Windows 98
     * would have taken the processor away from it at the end of its time slice.
     * Such a loop has a safepoint at its head: whether a thread is
     * waiting for the context, a load and a branch; and when one is, and has
     * waited longer than a slice, yieldContext hands the context over. */
    inline bool contextWanted() const
    {
#if defined(__arm__) && defined(__GNUC__)
        // The NDK takes nothing on 32-bit ARM for aligned (-fmax-type-align=1), and load() would be a library
        // call.  One word read by one instruction, each time anew: the same relaxed load.
        unsigned waiters;
        __asm__ __volatile__("ldr %0, %1" : "=r"(waiters) : "m"(m_contextWaiters));
        return waiters != 0;
#else
        return m_contextWaiters.load(std::memory_order_relaxed) != 0;
#endif
    }
    void yieldContext();
    /* A loop's safepoint: the context handed over when a thread waits for it, and the thread's stop
     * seen there (nfs::Stopped) -- a loop that waits for another thread ends when the game does. */
    inline void safepoint()
    {
        if (contextWanted())
            yieldContext();
        nfs::stopIfAsked();
    }
    /* While one is alive, this thread keeps the context, at its safepoints and
     * in the API calls that would let it go while they wait. */
    struct KeepContext
    {
        KeepContext();
        ~KeepContext();
        KeepContext(const KeepContext&) = delete;
        KeepContext& operator=(const KeepContext&) = delete;
    };

public:
    // Set NFS_TRACE_API=1 in the environment to log the game's calls into the port's Windows layer.
    // Read once, on first use; after that a load and a compare.
    static bool traceApi()
    {
        return (s_traceApi < 0 ? readTraceApi() : s_traceApi) != 0;
    }

    /* From now on the game's calls into the Windows layer logged ([API]), as NFS_TRACE_API asks:
     * what a network race does, to compare two machines. */
    static void traceApiOn();

protected:
    App(nfs::u32 baseAddress, const std::vector<Section>& sections);
    ~App();

private:
    static bool readTraceApi();
    static int                              s_traceApi;

private:
    nfs::u8*                              m_memory;
    Mutex*                                  m_executionContext;
    /* Safepoints (contextWanted): threads blocked taking the context, since
     * when the first of them waits, and how many times it changed hands after a
     * wait -- which is how a yield knows the waiter got in. */
    std::atomic<unsigned>                   m_contextWaiters{0};
    std::atomic<std::uint64_t>              m_contextWantedSince{0};
    std::atomic<unsigned>                   m_contextHandoffs{0};
    unsigned                                m_yieldPolls = 0;
    void acquireContext(Mutex* executionContext, nfs::u32 depth);

protected:
    /* The main thread's game thread state; its stop asked is the game's end, which the timer's callbacks
     * and a thread about to start look at. */
    nfs::ThreadState                                m_ts;
};

class LockContext
{
public:
    explicit LockContext(App& app)
        :   m_application(app)
    {
        m_application.lockContext();
    }
    ~LockContext()
    {
        m_application.unlockContext();
    }
private:
    App& m_application;
};

}

#endif
