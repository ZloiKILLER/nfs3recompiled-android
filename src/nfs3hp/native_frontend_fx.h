#ifndef NFS3HP_NATIVE_FRONTEND_FX_H
#define NFS3HP_NATIVE_FRONTEND_FX_H

#include "native_frontend.h"
#include "native_arena.h"
#include "crt.h"

/* What the native functions of native_frontend_{dialogs,raceloading,gamesession,raceloop,simopponents,simroad,simviews,simcameras,simeffects,racemain}.cpp share
 * now that none of them touches the registers or the thread's x87 (nfs::ThreadState): the game's single-precision arithmetic
 * (fp::, fpu.h) in the shape fe::X87 had it. */
namespace nfs3hp
{
namespace fx
{

class Arith
{
public:
    explicit Arith(fe::Arena& arena) : m_guest(arena) {}

    // fild
    static nfs::Float integer(std::int32_t value) { return nfs::Float(nfs::s32(value)); }
    // fld dword
    nfs::Float load(nfs::u32 address) const { return nfs::Float(m_guest.floatAt(address)); }

    nfs::Float add(const nfs::Float& a, const nfs::Float& b) { return fp::add(a, b); }
    nfs::Float sub(const nfs::Float& a, const nfs::Float& b) { return fp::sub(a, b); }
    nfs::Float mul(const nfs::Float& a, const nfs::Float& b) { return fp::mul(a, b); }

    /* fcom a, b and what a jump after it reads: ja, and jb (true unordered). */
    bool above(const nfs::Float& a, const nfs::Float& b) { return (fp::compare(a, b) & 0x4100) == 0; }
    bool below(const nfs::Float& a, const nfs::Float& b) { return (fp::compare(a, b) & 0x0100) != 0; }

    /* 0x4dfd56 and fistp: `value` cut to an integer towards zero. */
    std::int32_t truncated(const nfs::Float& value)
    {
        const double chopped =
            crt::chop(m_guest.app(), double(value));
        return fp::toInteger<nfs::s32>(chopped);
    }

private:
    fe::Arena& m_guest;
};

}  // namespace fx
}  // namespace nfs3hp

#endif
