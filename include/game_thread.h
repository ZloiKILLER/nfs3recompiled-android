#ifndef GAME_THREAD_H_
#define GAME_THREAD_H_

#include <game_types.h>
#include <game_float.h>
#include <atomic>
#include <type_traits>

namespace nfs
{

/* A game thread's state: the top of its room in the arena for the records whose address its functions
 * hand into the game's data (arena::Locals, taken from the top down); its floating-point environment
 * (the control word's precision); and whether it has been asked to stop. */
struct ThreadState
{
    u32 locals = 0;

    inline void init()
    {
        fenv.init();
        stopAsked = false;
    }

    FloatEnv fenv;
    /* Set by whoever stops the thread (the game's end, the thread's stop), on a thread of its own; read only
     * where the thread waits (stopIfAsked).  Atomic: a plain one, the compiler might read once for a whole loop. */
    std::atomic<bool> stopAsked{false};
};

/* The state of the game thread this host thread runs, while it runs one: bound where a thread starts
 * running the game's code (App::runThreadFunction, App::runCallback, os::threads' runThread) for as long
 * as it does (ThreadBinding). */
inline thread_local ThreadState* t_thisThread = nullptr;

inline ThreadState& thisThread()
{
    return *t_thisThread;
}

/* While alive, `state` is this host thread's game thread (thisThread); the one before comes back after. */
class ThreadBinding
{
public:
    explicit ThreadBinding(ThreadState& state) : m_before(t_thisThread)
    {
        t_thisThread = &state;
    }
    ~ThreadBinding()
    {
        t_thisThread = m_before;
    }
    ThreadBinding(const ThreadBinding&) = delete;
    ThreadBinding& operator=(const ThreadBinding&) = delete;

private:
    ThreadState* m_before;
};

/* Thrown where a thread asked to stop waits -- a sleep, an event, a lock, the window's messages, a
 * frame's swap -- and caught at the top of the thread (App::runThreadFunction, App::runCallback,
 * os::threads' runThread): the stop unwinds every call of the game's at once. */
struct Stopped
{
};

/* Stopped thrown (src/lib/app.cpp: out of line, as the game's data tables are built without exceptions). */
[[noreturn]] void throwStopped();

inline void stopIfAsked()
{
    if (thisThread().stopAsked.load(std::memory_order_relaxed))
        throwStopped();
}

}

#endif /* !GAME_THREAD_H_ */
