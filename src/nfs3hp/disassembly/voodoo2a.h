#ifndef VOODOO2A_H_
#define VOODOO2A_H_
#include <game_types.h>
#include <lib/app.h>

/* voodoo2a.dll is native: its exports are the port's functions
 * (disassemble_nfs3hp.py), and only its data is here, as it loads. */

namespace voodoo2a
{

extern const nfs::u8 s_DGROUPSegment[];

}

#endif /* !VOODOO2A_H_ */
