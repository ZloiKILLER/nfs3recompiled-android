#ifndef NFS3HP_PORT_VERTEX_H
#define NFS3HP_PORT_VERTEX_H

#include "port.h"
#include "thrash.h"

#include <lib/thrashrenderer.h>

#include <cmath>
#include <cstring>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

/* The game's vertices as the driver reads them, for the driver itself (port_thrash.cpp) and for the models' parts,
 * which go to the renderer without it (vertices::submitPartsOf). */
namespace nfs3hp
{
namespace port
{
namespace driver
{

constexpr float kDepthScale = 65536.0f;      // voodoo2a's, z to Glide's 1/z: [0xa9235c]
constexpr float kTexelScale = 256.0f;        // and w to the scale of s and t: [0xa92358]

// A colour of the game's, bytes b, g, r, a, as the renderer takes it: r, g, b, a.
inline u32 coloured(u32 bgra)
{
#if defined(__GNUC__) || defined(__clang__)
    const u32 argb = __builtin_bswap32(bgra);
    return argb >> 8 | argb << 24;
#else
    return (bgra & 0xff00ff00) | (bgra >> 16 & 0xff) | (bgra & 0xff) << 16;
#endif
}

#if defined(__ARM_NEON)
// Four at once.
inline uint32x4_t colouredFour(uint32x4_t bgra)
{
    const uint32x4_t argb = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(bgra)));
    return vsliq_n_u32(vshrq_n_u32(argb, 8), argb, 24);
}
#endif

/* One of the game's vertices as voodoo2a reads it, into a slot of the renderer's batch: x and y,
 * Glide's 1/z (z times kDepthScale), s/w and t/w (u and v times w times kTexelScale), 1/w as it is,
 * and the colour's bytes b, g, r, a turned to r | g << 8 | b << 16 | a << 24 (its colour table only
 * ever held each byte's own value); u and v before finishTriangle brings far ones back.
 * voodoo2a's x87 code worked in the FPU's own type, without the precision control's rounding: each
 * product of two floats exact in a double and rounded once to a float by the store.  A float's
 * product is that same rounding, and the scalings by powers of two are exact, so floats give its
 * bits -- but where 1/w times kTexelScale goes past a float's range (1/w of 2^120 or more), which
 * the double held: that one the double's way. */
inline void readVertex(const u32* in, nfs::ThrashVertex& out)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    float field[8];
    std::memcpy(field, in, sizeof field);
    const float wk = field[thrash::kVertexRhw / 4] * kTexelScale;
    out.x = field[thrash::kVertexX / 4];
    out.y = field[thrash::kVertexY / 4];
    out.z = field[thrash::kVertexZ / 4] * kDepthScale;
    out.color = coloured(in[thrash::kVertexColour / 4]);
    // By its bits: 2^120 up to the infinities, either sign.
    if ((in[thrash::kVertexRhw / 4] & 0x7fffffff) - 0x7b800000u >= 0x7f800000u - 0x7b800000u)
    {
        out.u = field[thrash::kVertexU / 4] * wk;
        out.v = wk * field[thrash::kVertexV / 4];
    }
    else
    {
        const double wide = double(field[thrash::kVertexRhw / 4]) * double(kTexelScale);
        out.u = float(double(field[thrash::kVertexU / 4]) * wide);
        out.v = float(wide * double(field[thrash::kVertexV / 4]));
    }
    out.oow = field[thrash::kVertexRhw / 4];
}

/* Where the driver puts a corner on the window: the port's 4:3 rectangle (fitFourThree), or as it is. */
struct Fit
{
    float scale = 1.0f, offset = 0.0f, scaleY = 1.0f, offsetY = 0.0f;

    // Whether it leaves every corner where it is.
    bool nothing() const { return scale == 1.0f && offset == 0.0f && scaleY == 1.0f && offsetY == 0.0f; }

    void operator()(nfs::ThrashVertex& v) const
    {
#if defined(__clang__)
#pragma clang fp contract(on)
#endif
        if (scale != 1.0f || offset != 0.0f)
            v.x = offset + v.x * scale;
        if (scaleY != 1.0f || offsetY != 0.0f)
            v.y = offsetY + v.y * scaleY;
    }
};

}  // namespace driver
}  // namespace port
}  // namespace nfs3hp

#endif
