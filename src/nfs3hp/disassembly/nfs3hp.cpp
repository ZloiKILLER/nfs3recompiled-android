#include "nfs3hp.h"
#include <game_types.h>
#include <lib/app.h>
#include "eacsnd.h"
#include "voodoo2a.h"
#include "crt.h"
#include "native_controls_host.h"
#include "os_threads.h"
#include "os_time.h"
#include "os_video.h"
#include "os_window.h"
#include "port_thrash.h"
#include <lib/memmap.h>

namespace nfs3hp
{

Application::Application()
    /* The arena's sections: nfs3.exe's data (DGROUP) and BSS; eacsnd.dll's and voodoo2a.dll's data and BSS,
     * which the port's sound and THRASH driver keep their state in.  None of the three files' code is in
     * memory: an address outside these is closed, and whatever reads it stops there. */
    :   App(0x536000, { { s_DGROUPSegment, 0x536000, 226816 }, { nullptr, 0x56e000, 4891648 }, { eacsnd::s_DGROUPSegment, 0xa3b800, 6656 }, { nullptr, 0xa3d800, 2560 }, { voodoo2a::s_DGROUPSegment, 0xa91200, 7680 }, { nullptr, 0xa93200, 6656 } })
{
}

/* The game's end.  What the port holds for the game is let go while the arena is still there, in
 * an order that leaves nothing using what is gone: the game's threads stopped first (they and the
 * timer's callbacks run the game's code, which draws, plays and reads the pads), then the timers,
 * the pads and their effects, the THRASH picture (its renderer before the screen it draws in),
 * the display's surfaces, palettes and renderers, and the window last. */
Application::~Application()
{
    os::threads::shutdown();
    os::timers::shutdown();
    controls::di::shutdown();
    port::driver::shutdown();
    os::video::shutdown();
    os::window::shutdown();
}

void Application::execute()
{
    // The program's start, the C runtime's (crt::start), on the main thread.
    runThreadFunction(&crt::start);
}

}
