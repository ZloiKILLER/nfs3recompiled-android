#ifndef LIB_GLTHREAD_H_
#define LIB_GLTHREAD_H_

#include <cstdint>
#include <functional>

namespace nfs
{

class Renderer;

/* OpenGL on a thread of its own.
 *
 * The game thread used to make every GL call itself: the driver's work on each
 * batch, the upload of a frame's vertices, the swap -- about a sixth of the
 * thread in a race, on the one core that runs the whole game.  Now it only
 * writes down what is to be drawn, with a copy of everything the drawing needs,
 * and this thread, which holds the GL context, draws it in the same order while
 * the game goes on with its next frame.  It is at most one frame behind
 * (throttle): the picture is as late as a swap made it before, and no later.
 * The thread starts with the first thing asked of it. */
namespace glthread
{

/* `work`, with `renderer`'s context current: on the GL thread after everything
 * posted before it. */
void post(Renderer* renderer, std::function<void()> work);

/* Returns once everything posted has run. */
void finish();

/* Returns once everything posted has run and the GL thread holds no context,
 * so that another thread may make one current on the window -- to create a
 * renderer.  Not for an event watch, which must never wait without a limit
 * (glthread.cpp, lifecycleWatch). */
void release();

/* Whether another thread is making a context, which SDL lets it do only while
 * the app is in the foreground: it is woken when the app is back. */
void creating(bool under);

/* A present was posted, a movie's frame or not; returns once at most `frames`
 * of them are still to run -- the game thread waits here instead of in the
 * swap.  Returns how long it waited, in nanoseconds. */
unsigned long long presentPosted(int frames, bool movie);

/* Called by a posted present when it has run. */
void presentDone();

/* On the GL thread: `ns` of the work under way were spent waiting -- for the display, for another thread. */
void waited(std::uint64_t ns);
/* How long the GL thread worked on the last frame shown, its waits left out, in nanoseconds. */
std::uint64_t frameWork();

/* For work on the GL thread alone.  Whether its context is off the window --
 * the app is in the background, or the window has no surface -- where drawing
 * into textures goes on as ever and there is nothing to show a frame on; and
 * the window to be taken up anew with the next work, unless the app is in the
 * background. */
bool offWindow();
void retakeWindow();

/* What the GL thread has on hand and how far it has come, for debug mode's
 * watch over the frames (src/nfs3hp/port_log_watch.h). */
struct State
{
    std::uint64_t jobsDone = 0;    // since the start
    std::uint64_t framesDone = 0;  // the presents among them
    unsigned queued = 0;           // jobs posted and not begun
    int presents = 0;              // presents posted and not run
    bool busy = false;             // a job is being run
    bool releasing = false;        // another thread waits for the context (release)
    bool creating = false;         // another thread is making a context
    bool away = false;             // the app is in the background
    bool movie = false;            // the last present posted was a movie's frame
};

/* The state now, for any thread.  False when the queue's lock is taken at that
 * moment: it is not waited for. */
bool state(State& now);

}

}

#endif
