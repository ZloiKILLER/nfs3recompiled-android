#ifndef NFS3HP_H_
#define NFS3HP_H_
#include <game_types.h>
#include <lib/app.h>
#include <lib/memmap.h>
#include <map>

namespace nfs3hp
{

/* The game's functions the port has natively, where their code was
 * (disassemble_nfs3hp.py): the generated code calls them by name. */

class Application : public nfs::App
{
public:
    Application();
    ~Application();
    void execute();
private:
    static const nfs::u8 s_DGROUPSegment[];
};

}

#endif /* !NFS3HP_H_ */
