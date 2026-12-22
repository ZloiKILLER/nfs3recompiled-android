#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_snd.h"
#include "port_snd.h"
#include "port_snd_calls.h"
#include "port_sound_speech.h"

#include <string>

/* The speech's description bank loaded, which has SND's SNDbankadd add the
 * bank of the file it loads.  The rest of the speech is
 * port_sound_speech.cpp's. */
namespace nfs3hp
{
namespace port
{

/* 0x4c9240's: the description bank `base` (".bnk" added) loaded, if it is
 * there and none is: its handle kept (0x7dd844), the header copied out of the
 * file where SND asks (0x7dd84c); 1, or 0 (for an empty file too).  SNDbankadd
 * writes the handle on every way it is read. */
int32_t descriptionLoaded(App* app, const char* base)
{
    if (arena::at(app, 0x55290c) == 0)
        return 0;
    const std::string name = std::string(base) + arena::text(app, 0x54033c);
    const bool there = ea::host::fileThere(app, name.c_str());
    if (!there || arena::at(app, 0x7dd838) != 0)
        return 0;
    const u32 file = ea::host::loadWhole(app, name.c_str(), 0);
    if (file == 0)
        return 0;
    u32 handle = 0;
    const int32_t added = addBank(app, file, handle);
    u32 kept = file;
    if (added == 7)
    {
        // SNDbankheadersize of the handle; the copy reserved with the flags the code has 0 in (the file's
        // address xor itself), the header copied there and the file freed.
        const int32_t size = bankHeaderSize(app, int32_t(handle));
        const u32 copy = ea::reserved(app, 0x540344u, u32(size), 0u);
        copyBankHeader(app, copy, int32_t(handle));
        ea::purgeBlock(app, file);
        kept = copy;
    }
    if (added < 0)
        return 0;
    arena::put(app, 0x7dd84c, kept);
    arena::put(app, 0x7dd844, handle);
    arena::put(app, 0x7dd838, 1);
    return 1;
}

}  // namespace port

}  // namespace nfs3hp
