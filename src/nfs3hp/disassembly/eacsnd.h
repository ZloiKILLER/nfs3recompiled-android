#ifndef EACSND_H_
#define EACSND_H_
#include <game_types.h>
#include <lib/app.h>

/* eacsnd.dll is native: its exports are the port's functions
 * (disassemble_nfs3hp.py), and only its data is here, as it loads. */

namespace eacsnd
{

extern const nfs::u8 s_DGROUPSegment[];

}

#endif /* !EACSND_H_ */
