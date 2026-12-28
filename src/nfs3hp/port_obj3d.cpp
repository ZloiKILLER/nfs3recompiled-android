#include "game_settings.h"
#include "native_load_carmodels.h"
#include "port_obj3d.h"
#include "native_frontend_loop.h"
#include "port_draw2d.h"
#include "port_fields.h"
#include "port_snd_stream_calls.h"
#include "native_collide.h"
#include "native_decompiled.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_frontend_renderobjects.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_rendereffects.h"
#include "native_render.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_glue.h"
#include "port_snd.h"
#include "native_frontend_simcameras.h"
#include "native_graphics.h"
#include "native_load_cardb.h"
#include "native_loading.h"
#include "native_raceload.h"
#include "native_vertices.h"
#include "crt.h"

#include <cstring>
#include "native_arena.h"

/* Each sum and product rounds as the x87 code rounds it: none fused. */
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

/* The menus' 3D object, rewritten (port_obj3d.h): the obj3d widget's
 * handlers (0x466cf0 drawn, 0x4675b0 a key, 0x4675d0 passed over, 0x467650
 * the mouse let go, 0x467700 shown, 0x467930 hidden), which the menus call by
 * their handler IDs (menu_handlers.cpp); its loader, which
 * reads the car's .viv a part at a time through EA's asynchronous reads while
 * the screen runs (0x467ac0-0x468410, 0x468860), the fade between two cars
 * (0x468580, 0x4685e0), the car's colour and texture (0x468da0, 0x468f00);
 * the object dragged round (0x4667d0), its rectangle (0x4668b0), its lights'
 * flares (0x465eb0-0x466740); a car's .viv path (0x439360); the logo's quad
 * (0x4d79b0).
 *
 * Each is a typed core that gives back what the game's code leaves in eax;
 * the registers it leaves otherwise no caller of the cores reads.
 *
 * The x87 is the game's: a value the code loads and stores as a float goes
 * through nfs::Float as the code has it, a word it moves by mov is copied as
 * it is (a float's bits, NaN or not). */
namespace nfs3hp
{
namespace port
{

namespace obj3d
{

namespace
{

using nfs::Float;

#pragma pack(push, 1)
/* A corner of a quad as the clipper and the drivers take it. */
struct Vertex
{
    float x, y, z, w;
    uint32_t colour;
    uint8_t code;
    uint8_t unused[3];
    float u, v;
};
/* The obj3d widget: a menu item (its head the menus' own) and the object's
 * state after it. */
struct Object
{
    uint8_t head[5];
    uint8_t flags;              // 0x05: 1 its rectangle unknown, 4 dragged
    uint8_t unused06[0x14];
    int16_t rect[4];            // 0x1a: on the screen
    uint8_t unused22[0x1a];
    u32 model;                // 0x3c: the model drawn
    u32 shadow;               // 0x40: its copy, the shadow's
    float angles[3];            // 0x44: degrees
    float spins[3];             // 0x50: degrees a tick
    u32 position[3];          // 0x5c: floats' bits
    float turn[3];              // 0x68: turns
    float spin[3];              // 0x74: turns a millisecond
    int16_t kind;               // 0x80: whose car, or a track's, the generic one's
    int16_t shadowed;           // 0x82
    int16_t unused84;
    int16_t number;             // 0x86: the generic car's
    uint8_t dragging;           // 0x88
    uint8_t unused89;
    int16_t grabX;              // 0x8a: where the mouse took hold
    int32_t alpha;              // 0x8c: 0 to 0xff, faded
    int32_t lastClock;          // 0x90
    int32_t fadeClock;          // 0x94
    int32_t mouseClock;         // 0x98
    int16_t loadingId;          // 0x9c: the car loading
    int16_t shownId;            // 0x9e: the car shown
    int32_t checkClock;         // 0xa0
    u32 texture;              // 0xa4
    u32 modelData;            // 0xa8
    u32 textureData;          // 0xac
    uint8_t wanted;             // 0xb0: another car to load
    uint8_t loading;            // 0xb1
    uint8_t automatic;          // 0xb2
    uint8_t textureStale;       // 0xb3
    uint8_t logo;               // 0xb4
    uint8_t unusedB5[3];
    u32 loader;               // 0xb8
};
/* What the loader keeps while it reads the car's .viv (0x1a0 bytes). */
struct Loader
{
    char viv[0x100];
    char modelName[0x20];       // 0x100
    char textureName[0x20];     // 0x120
    char shapesName[0x20];      // 0x140
    u32 reads[5];             // 0x160: EA's reads, the .viv's first bytes to the shapes
    u32 head[4];              // 0x174: the .viv's first bytes, big-endian
    u32 modelSize;            // 0x184
    u32 vivHead;              // 0x188
    u32 modelData;            // 0x18c
    u32 textureData;          // 0x190
    u32 shapesData;           // 0x194
    int32_t state;              // 0x198
    int32_t waiting;            // 0x19c
};
#pragma pack(pop)
static_assert(sizeof(Vertex) == 0x20, "a vertex is 0x20 bytes");
static_assert(sizeof(Object) == 0xbc, "the object is 0xbc bytes");
static_assert(sizeof(Loader) == 0x1a0, "the loader is 0x1a0 bytes");

/* The clock; the mouse's x (a word of it read); no mouse. */
constexpr Var<int32_t> kClock{0x79c1a4}, kMouseX{0x55e5e4}, kNoMouse{0x555748};
/* The menus over a race (0x40 of the flags), the pause's states, its turn. */
constexpr Var<uint8_t> kMenuFlags{0x55eb2f};
constexpr Var<int32_t> kPaused{0x553030}, kPauseShown{0x553034};
constexpr Var<u32> kPauseTurn{0x55302c};
/* Whose cars and which track: players' (the cars' menu's 1 and 2), the
 * track, the generic car's count of players, the cars shown, the random car
 * last drawn. */
constexpr Var<int32_t> kCarShown9{0x664788}, kCarShown10{0x664784}, kRandomCar{0x55a4dc};
/* The projection: the scale and centre of x and y. */
constexpr Var<float> kScaleX{0x56009c}, kScaleY{0x5600a0}, kCentreX{0x5600a4}, kCentreY{0x5600a8};
/* The clip's bounds, compared as the floats' bits. */
constexpr Var<int32_t> kClipFar{0x7d34f8}, kClipLeft{0x7d34fc}, kClipBottom{0x7d3500}, kClipTop{0x7d3504};
constexpr Var<int32_t> kClipRight{0x7d350c};
/* The flares' texture and its record's tag. */
constexpr Var<u32> kFlareTexture{0x678a54};
constexpr u32 kFlareTag = 0x678a50;
/* The logo: its texture, palette, place; the 2D screens' quad, depth, w. */
constexpr Var<u32> kLogoTexture{0x55a4d4}, kLogoPalette{0x55a4d8};
constexpr Var<int32_t> kLogoX{0x678a80}, kLogoY{0x678a7c};
constexpr u32 kQuadAt = 0x563ab0;
constexpr Records<Vertex> kQuad{kQuadAt};
constexpr Var<float> kScreenDepth{0x563aa8}, kScreenW{0x563aac};
/* The shadow's pass, the lights' list and its tail; the driver's flags; the
 * mirror's state set after. */
constexpr u32 kShadowPass = 0x554e4c, kLights = 0x55a4c4;
constexpr Var<u32> kLightsTail{0x55a4d0};
constexpr Var<uint8_t> kDriverFlags{0x7a3a58};
constexpr Var<u32> kAfterState{0x7a3a60};
/* The code's tables (nfs3.exe 0x465d10..): the light's direction (1, 0, -1), the identity, and the colour
 * that starts as zeros (0x465d40 and 0x465d50, four words each). */
constexpr u32 kLightDirection[3] = { 0x3f800000, 0, 0xbf800000 };
constexpr u32 kIdentity[9] = { 0x3f800000, 0, 0, 0, 0x3f800000, 0, 0, 0, 0x3f800000 };
/* Folders and names: the cars', the generic car's .viv folder, the track's. */
constexpr u32 kCarsFolder = 0x7a28b4, kGenericFolder = 0x7a2db4, kTrackFolder = 0x7a31b4;
constexpr u32 kBackslash = 0x537698, kViv = 0x53769c, kNul = 0x53ac80, kEmpty = 0x53ac68;
constexpr u32 kGenericViv = 0x53ac84, kModelNumber = 0x53ac90, kTrackViv = 0x53ac98;
constexpr u32 kFce = 0x53aca4, kTwo = 0x53acac, kTga = 0x53acb4, kFsh = 0x53acbc, kLogo = 0x53acc8;
constexpr u32 kGenericName = 0x678a84, kTrackName = 0x678a94;
constexpr u32 kStartFailed = 0x53acd0, kPreheadFailed = 0x53acf4, kHeadFailed = 0x53ad18;
constexpr u32 kModelFailed = 0x53ad38, kTextureFailed = 0x53ad58;
/* The x87's constants. */
constexpr u32 kQuarterA = 0x53abc8, kQuarterB = 0x53abcc, kWhite = 0x53abf0, kHeadAlpha = 0x53abf4;
constexpr u32 kTailFacing = 0x53abf8, kQuarterC = 0x53ac20, kTailScale = 0x53ac38, kTailAlpha = 0x53ac3c;
constexpr u32 kDragTurn = 0x53ac40, kDragSpin = 0x53ac44, kPerDegree = 0x53ac50, kSlowing = 0x53ac54;
constexpr u32 kHeadA = 0x53abd0, kHeadB = 0x53abd8, kHeadNear = 0x53abe0, kHeadFour = 0x53abe8;
constexpr u32 kTailMinus = 0x53ac00, kTailOver = 0x53ac08, kTailNear = 0x53ac10, kTailFour = 0x53ac18;
constexpr u32 kTailA = 0x53ac28, kTailB = 0x53ac30, kDragDamp = 0x53ac48, kPerMillisecond = 0x53ac58;
constexpr u32 kTwice = 0x53ac60, kDegrees = 0x53ac70, kHalfBack = 0x53ac78;

/* The light types of a model's lights. */
constexpr uint8_t kHeadlight = 0x48, kTaillight = 0x54;
/* The kinds whose logo is drawn, whose texture is the cars'. */
constexpr int32_t kPlayer1 = 1, kPlayer2 = 2, kRandom3 = 3, kTrackKind = 5, kSplit = 8;

uint32_t bitsOf(float f)
{
    uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}

float fromBits(uint32_t b)
{
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}

u32 word(App* app, u32 at)
{
    return app->getMemory<u32>(at);
}

void setWord(App* app, u32 at, u32 value)
{
    app->getMemory<u32>(at) = value;
}

Float F(App* app, u32 at)
{
    return Float(app->getMemory<float>(at));
}

Float D(App* app, u32 at)
{
    return Float(app->getMemory<double>(at));
}

void putF(App* app, u32 at, const Float& value)
{
    app->getMemory<float>(at) = float(value);
}

Float bitsF(u32 bits)
{
    return Float(fromBits(bits));
}

/* A float through the x87's fld and fstp. */
float viaX87(float f)
{
    return float(Float(f));
}

void copyWords(App* app, u32 to, u32 from, u32 count)
{
    for (u32 i = 0; i < count; ++i)
        setWord(app, to + 4 * i, word(app, from + 4 * i));
}

/* The matrix `matrix` a rotation about x by the angle of the float bits `angleBits` (0x4dfd80, which
 * the code hands the angle's slot on its stack: ea's rotateAboutX on the angle as a float of its own). */
void rotatedAboutX(App* app, float* matrix, u32 angleBits)
{
    const float angle = fromBits(angleBits);
    ea::host::rotateAboutX(app, matrix, &angle);
}

/* fcom and fnstsw: the x87's compare, CF (c0) and ZF (c3) as sahf leaves them. */
struct Compared
{
    bool cf, zf;
    bool above() const { return !cf && !zf; }
    bool belowOrEqual() const { return cf || zf; }
};

Compared fcom(const Float& a, const Float& b)
{
    const nfs::u16 word = fp::compare(double(a), double(b));
    return {(word & 0x100) != 0, (word & 0x4000) != 0};
}

/* The clip code of a vertex: 0x10 behind the eye or past the far clip, else
 * 8 above the clip, 4 below, 1 left of it, 2 right of it. */
uint8_t clipCode(App* app, const Vertex& v)
{
    const int32_t w = int32_t(bitsOf(v.w));
    if (w < 0 || w >= kClipFar(app))
        return 0x10;
    uint8_t code = 0;
    const int32_t y = int32_t(bitsOf(v.y));
    if (y < 0 || y < kClipTop(app))
        code |= 8;
    else if (y > kClipBottom(app))
        code |= 4;
    const int32_t x = int32_t(bitsOf(v.x));
    if (x < 0 || x < kClipLeft(app))
        code |= 1;
    else if (x > kClipRight(app))
        code |= 2;
    return code;
}

void markCode(App* app, u32 at)
{
    record<Vertex>(app, at).code = clipCode(app, load<Vertex>(app, at));
}

/* A point (floats' bits) projected: its w (1 over its depth), x and y
 * scaled by it about the centre, its depth's bits as they are -- into `v`
 * (x, y, z, w only). */
void project(App* app, u32 xBits, u32 yBits, u32 zBits, Vertex& v)
{
    const float w = float(fp::div(Float(1.0), bitsF(zBits)));
    const Float a = fp::mul(Float(kScaleX(app)), Float(w));
    const Float b = fp::mul(Float(kScaleY(app)), Float(w));
    const Float y = fp::mul(b, bitsF(yBits));
    const Float x = fp::mul(a, bitsF(xBits));
    v.w = w;
    v.x = float(fp::add(x, Float(kCentreX(app))));
    v.z = fromBits(zBits);
    v.y = float(fp::add(y, Float(kCentreY(app))));
}

/* A colour's channels scaled by `scale` of 0xff (the code's mul and its two
 * halves of the colour). */
uint32_t faded(uint32_t colour, uint32_t scale)
{
    const uint32_t low = (colour & 0xff00ffu) * scale;
    const uint32_t high = ((colour & 0xff00ff00u) >> 8) * scale;
    return (high & 0xff00ff00u) | ((low >> 8) & 0xff00ffu);
}

/* An alpha as the code takes it for that scale: shifted up a byte, past 0xff
 * held at 0xff. */
uint32_t fadeOf(int32_t alpha)
{
    const int32_t shifted = int32_t(uint32_t(alpha) << 8);
    const uint32_t s = shifted >= 0x10000 ? 0xffffu : uint32_t(shifted);
    return (s >> 8) & 0xff;
}

/* fistp of an alpha, as the flares round it: below 0 none, past 0xff all of
 * it, else the float kept at `kept` rounded again. */
int32_t flareAlpha(const Float& value, float kept)
{
    if (fp::toInteger<int32_t>(value) < 0)
        return 0;
    if (fp::toInteger<int32_t>(Float(kept)) > 0xff)
        return 0xff;
    return fp::toInteger<int32_t>(Float(kept));
}

/* strcpy and strcat as the code has them inline. */
void copyString(App* app, u32 to, u32 from)
{
    for (;; ++to, ++from)
    {
        const uint8_t c = app->getMemory<uint8_t>(from);
        app->getMemory<uint8_t>(to) = c;
        if (c == 0)
            return;
    }
}

void appendString(App* app, u32 to, u32 from)
{
    while (app->getMemory<uint8_t>(to) != 0)
        ++to;
    copyString(app, to, from);
}

/* The model drawn: part `part` of it through the renderer, the light's matrix `lights` (nullptr for none), the
 * model's place for the part at `partPlace`, its matrix and place; the lights' place, the tail; the depth it gives
 * back not wanted. */
void drawModel(App* app, u32 model, u32 part, const float* lights, u32 partPlace, const float* matrix,
               const float* place, u32 tail)
{
    frontend::renderobjects::modelTransformPart(app, model, part, lights, vertices::vec::floats(app, partPlace), matrix,
                                        place, nullptr, vertices::vec::floats(app, kLights), tail);
}

}  // namespace

/* ---- 0x439360 ---- */

int32_t carVivPathOf(App* app, int32_t car, u32 buffer)
{
    u32 record, prefix;
    record = load::recordAt(app, u32(car));
    app->getMemory<uint8_t>(buffer) = 0;
    copyString(app, buffer, kCarsFolder);
    load::slashAdded(app, buffer);
    appendString(app, buffer, record + 0x110);
    appendString(app, buffer, kBackslash);
    prefix = load::prefixOf(app, u32(car));
    appendString(app, buffer, prefix);
    appendString(app, buffer, kViv);
    return int32_t(prefix & 0xffffff00u);
}

/* ---- 0x467bc0, 0x467be0, 0x467c00, 0x467c20 ---- */

namespace
{

/* sprintf from a function that pushes ebp alone. */
int32_t printed(App* app, std::initializer_list<u32> words)
{
    // sprintf's buffer and format, then the words after them.
    const u32* const word = words.begin();
    arena::Words rest({});
    for (const u32* w = word + 2; w != words.end(); ++w)
        rest.word[rest.count++] = *w;
    u32 r;
    r = crt::sprintf(app, word[0], word[1], rest);
    return int32_t(r);
}

}  // namespace

int32_t genericVivPathOf(App* app, u32 buffer)
{
    return printed(app, {buffer, kGenericViv, kGenericFolder});
}

int32_t genericModelNameOf(App* app, int32_t n)
{
    printed(app, {kGenericName, kModelNumber, u32(n)});
    return int32_t(kGenericName);
}

int32_t trackVivPathOf(App* app, u32 buffer)
{
    return printed(app, {buffer, kTrackViv, kTrackFolder});
}

int32_t trackModelNameOf(App* app, int32_t n)
{
    printed(app, {kTrackName, kModelNumber, u32(n)});
    return int32_t(kTrackName);
}

/* ---- 0x465eb0 ---- */

int32_t flare(App* app, u32 x, u32 y, u32 z, uint32_t colour, u32 size, u32 zSlot)
{
    // The point's vertex, zero to start.
    Vertex vertex{};
    u32 room = 0;
    if (kFlareTexture(app) == 0)
        return 0;
    if (!fcom(Float(0.0), bitsF(size)).cf)
        return 0;
    if (!fcom(Float(0.0), bitsF(z)).cf)
        return 0;
    if ((z & 0x7fffffff) == 0)
    {
        z = 0x37800080;
        if (zSlot != 0)
            setWord(app, zSlot, z);
    }
    // The point projected (u and v not set: the quads' own are set below).
    project(app, x, y, z, vertex);
    Vertex& v = vertex;
    v.code = clipCode(app, v);
    if (v.code != 0)
        return 0;
    v.colour = colour;
    u32 r;
    r = frontend::rendercars::host::arenaTake(app, &room, 0xa0u);
    if (r == 0)
        return 0;
    const Float w = Float(vertex.w);
    const Float sx = fp::mul(Float(kScaleX(app)), w);
    const Float sy = fp::mul(Float(kScaleY(app)), w);
    const u32 q0 = room + 0x20, q1 = room + 0x40, q2 = room + 0x60, q3 = room + 0x80;
    const Float distance = fp::div(bitsF(x), bitsF(z));
    app->getMemory<uint16_t>(room + 4) = 0;
    setWord(app, room, 0);
    app->getMemory<uint16_t>(room + 6) = 1;
    setWord(app, room + 0x18, kFlareTag);
    setWord(app, room + 8, q0);
    setWord(app, room + 0xc, q1);
    setWord(app, room + 0x10, q2);
    setWord(app, room + 0x14, q3);
    setWord(app, room + 0x1c, bitsOf(vertex.z));
    const Float size_ = bitsF(size);
    const Float across = fp::mul(sx, size_), down = fp::mul(size_, sy);
    const float d = float(distance);
    std::memcpy(&app->getMemory<uint8_t>(q3), &vertex, sizeof vertex);
    const Float turned = fp::mul(fp::add(Float(1.0), Float(d)), F(app, kQuarterA));
    copyWords(app, q2, q3, 8);
    const float acrossF = float(across), downF = float(down);
    copyWords(app, q1, q2, 8);
    const u32 angle = bitsOf(float(turned));
    copyWords(app, q0, q1, 8);
    // The texture corner to corner, as the sky's quads (rendersky's kU, kV): the code never sets u and v, and the
    // original draws the flare with what its stack held there.
    static const u32 kU[4] = {0, 0x3f800000, 0x3f800000, 0}, kV[4] = {0, 0, 0x3f800000, 0x3f800000};
    for (u32 k = 0; k < 4; ++k)
    {
        setWord(app, room + 0x20 * (k + 1) + 0x18, kU[k]);
        setWord(app, room + 0x20 * (k + 1) + 0x1c, kV[k]);
    }
    const double sine = frontend::simcameras::sineValue(app, angle);
    const float s = float(fp::mul(Float(sine), Float(acrossF)));
    const double cosine = frontend::simcameras::cosineValue(app, angle);
    const Float c = fp::mul(Float(cosine), Float(downF));
    {
        const Float x0 = F(app, q0), y0 = F(app, q0 + 4);
        putF(app, q0, fp::sub(x0, Float(s)));
        putF(app, q0 + 4, fp::add(y0, c));
    }
    {
        const Float y1 = F(app, q1 + 4), x1 = F(app, q1);
        const Float nx = fp::add(x1, c), ny = fp::add(y1, Float(s));
        putF(app, q1, nx);
        putF(app, q1 + 4, ny);
    }
    {
        const Float y2 = F(app, q2 + 4), x2 = F(app, q2);
        const Float nx = fp::add(x2, Float(s)), ny = fp::sub(y2, c);
        putF(app, q2, nx);
        putF(app, q2 + 4, ny);
    }
    {
        const Float y3 = F(app, q3 + 4), x3 = F(app, q3);
        const Float nx = fp::sub(x3, c), ny = fp::sub(y3, Float(s));
        putF(app, q3, nx);
        putF(app, q3 + 4, ny);
    }
    for (const u32 q : {q0, q1, q2, q3})
        markCode(app, q);
    return int32_t(room);
}

/* ---- 0x466330 ---- */

int32_t lightPlace(App* app, u32 model, int32_t index, float out[3], const float* matrix,
                   const u32 offset[3])
{
    if (index >= int32_t(word(app, model + 0x34)))
        return 0;
    // The light's place turned by the matrix (0x4e03b0's work).
    float from[3], turned[3];
    std::memcpy(from, &app->getMemory<u32>(model + 0x38 + 12 * u32(index)), sizeof from);
    vertices::vec::turn(1, from, matrix, turned);
    out[0] = float(fp::add(Float(turned[0]), bitsF(offset[0])));
    out[1] = float(fp::add(Float(turned[1]), bitsF(offset[1])));
    out[2] = float(fp::add(Float(turned[2]), bitsF(offset[2])));
    return 1;
}

/* ---- 0x4663a0, 0x466580 ---- */

namespace
{

/* What both flares do once the light is placed and its facing known: the
 * flare at `place` in `colour`, `size` across, joined to the list `pair`.
 * (The code's z argument, which it writes over for a z of 0, is not read
 * after: no slot is handed.)  1, or what flare gives when it draws none. */
int32_t flareJoined(App* app, u32 pair[2], const float place[3], uint32_t colour, u32 size)
{
    const int32_t room =
        flare(app, bitsOf(place[0]), bitsOf(place[1]), bitsOf(place[2]), colour, size, 0);
    if (room == 0)
        return room;
    // The flare's list (listOfOne, 0x4bbe90, rendercars's).
    u32 list[2];
    frontend::rendercars::host::listOfOne(app, u32(room), list);
    // The pair and the list joined, the pair's two words first.
    u32 joined[2];
    frontend::rendercars::host::joinLists(app, joined, pair[0], pair[1], list[0], list[1]);
    pair[0] = joined[0];
    pair[1] = joined[1];
    return 1;
}

/* The light placed into `place` and its direction from the eye made a unit
 * long into `toward`: 0 when it is not there (`placed` 0). */
int32_t lightFacing(App* app, u32 model, const float* matrix, u32 position, int32_t index, float place[3],
                   float toward[3])
{
    const u32 offset[3] = {word(app, position), word(app, position + 4), word(app, position + 8)};
    const int32_t placed = lightPlace(app, model, index, place, matrix, offset);
    if (placed == 0)
        return placed;
    vertices::vec::offset<false>(1, place, vertices::vec::floats(app, position), toward);
    vertices::vec::unit(toward, toward);
    return 1;
}

}  // namespace

int32_t headlightFlare(App* app, u32 pair[2], u32 model, const float* matrix, u32 position, int32_t index,
                      u32 alpha)
{
    float place[3], toward[3];
    const int32_t facing = lightFacing(app, model, matrix, position, index, place, toward);
    if (facing == 0)
        return facing;
    // How far the light faces the eye, against the lights' threshold (a
    // brighter one for models of more than 12 parts).
    const float faced = float(-Float(toward[2]));
    u32 threshold = 0xbe4ccccd, scale = 0x3f555555;
    if (int32_t(word(app, model + 0xf8)) > 0xc)
    {
        scale = 0x3fa00000;
        threshold = 0x3e4ccccd;
    }
    const Compared facedCompared = fcom(Float(faced), bitsF(threshold));
    if (facedCompared.belowOrEqual())
        return 0;
    const float strength = float(fp::mul(fp::sub(Float(faced), bitsF(threshold)), bitsF(scale)));
    const u32 least = fcom(F(app, kQuarterB), Float(strength)).belowOrEqual() ? bitsOf(strength) : 0x3e800000;
    const Float size = fp::mul(fp::mul(bitsF(least), D(app, kHeadA)), D(app, kHeadB));
    const double strong = double(Float(strength));
    const float sizeF = float(size);
    double brightness = 1.0;
    if (!fcom(Float(strength), D(app, kHeadNear)).above())
        brightness = double(fp::mul(Float(strong), D(app, kHeadFour)));
    const Float a = fp::mul(fp::mul(Float(brightness), F(app, kWhite)), F(app, kHeadAlpha));
    const int32_t opacity = flareAlpha(a, float(a));
    const uint32_t colour = faded(uint32_t(opacity & 0xff) << 24 | 0xffffff, fadeOf(int32_t(alpha & 0xff)));
    return flareJoined(app, pair, place, colour, bitsOf(sizeF));
}

int32_t taillightFlare(App* app, u32 pair[2], u32 model, const float* matrix, u32 position, int32_t index,
                      u32 alpha)
{
    float place[3], toward[3];
    const int32_t facing = lightFacing(app, model, matrix, position, index, place, toward);
    if (facing == 0)
        return facing;
    const Float faced = -Float(toward[2]);
    const float facedF = float(faced);
    const Compared facedCompared = fcom(faced, F(app, kTailFacing));
    if (facedCompared.belowOrEqual())
        return 0;
    const Float over = fp::mul(fp::add(Float(facedF), D(app, kTailMinus)), D(app, kTailOver));
    const float overF = float(over);
    const double overD = double(over);
    double brightness = 1.0;
    if (!fcom(over, D(app, kTailNear)).above())
        brightness = double(fp::mul(Float(overD), D(app, kTailFour)));
    const float brightF = float(Float(brightness));
    const u32 least = fcom(F(app, kQuarterC), Float(overF)).belowOrEqual() ? bitsOf(overF) : 0x3e800000;
    const Float p = fp::mul(bitsF(least), D(app, kTailA));
    const Float q = fp::mul(Float(brightF), F(app, kTailScale));
    const Float size = fp::mul(p, D(app, kTailB));
    const Float a = fp::mul(q, F(app, kTailAlpha));
    const float sizeF = float(size);
    const int32_t opacity = flareAlpha(a, float(a));
    const uint32_t colour = faded(uint32_t(opacity & 0xff) << 24 | 0xff0000, fadeOf(int32_t(alpha & 0xff)));
    return flareJoined(app, pair, place, colour, bitsOf(sizeF));
}

/* ---- 0x466740 ---- */

void lightFlares(App* app, u32 model, const float* matrix, u32 position, u32 alpha, u32* out)
{
    u32 pair[2];
    frontend::rendercars::host::emptyList(pair);
    for (int32_t i = 0; i < int32_t(word(app, model + 0x34)); ++i)
    {
        if (app->getMemory<uint8_t>(model + 0xa04 + 64 * u32(i)) == kHeadlight)
            headlightFlare(app, pair, model, matrix, position, i, alpha & 0xff);
        if (app->getMemory<uint8_t>(model + 0xa04 + 64 * u32(i)) == kTaillight)
            taillightFlare(app, pair, model, matrix, position, i, alpha & 0xff);
    }
    out[0] = pair[0];
    out[1] = pair[1];
}

/* ---- 0x4667d0 ---- */

void dragSpin(App* app, u32 item, u32 pressed)
{
    Object& o = record<Object>(app, item);
    const int32_t clock = kClock(app);
    if (clock < int32_t(uint32_t(o.mouseClock) + 4))
        return;
    o.mouseClock = clock;
    u32 key;
    key = frontend::glue::mouseKey(app);
    if (key != 0xd || o.loading != 0)
    {
        const uint8_t flags = o.flags;
        o.dragging = 0;
        o.flags = uint8_t(flags & 0xfb);
        return;
    }
    if (pressed != 0 && o.dragging == 0)
    {
        o.dragging = 1;
        const uint16_t mouse = app->getMemory<uint16_t>(kMouseX.at);
        const uint8_t flags = o.flags;
        o.spin[1] = fromBits(0);
        o.grabX = int16_t(mouse);
        o.flags = uint8_t(flags | 4);
    }
    if (o.dragging == 0)
        return;
    const int32_t grabbed = o.grabX;
    const int32_t moved = int32_t(uint32_t(kMouseX(app)) - uint32_t(grabbed));
    const Float turn = fp::mul(Float(moved), F(app, kDragTurn));
    const Float spin = fp::mul(turn, F(app, kDragSpin));
    const uint16_t mouse = app->getMemory<uint16_t>(kMouseX.at);
    const Float was = Float(o.turn[1]);
    o.grabX = int16_t(mouse);
    const Float now = fp::add(turn, was);
    const Float damped = fp::mul(spin, D(app, kDragDamp));
    o.turn[1] = float(now);
    o.spin[1] = float(damped);
    return;
}

/* ---- 0x4668b0 ---- */

int32_t screenBounds(App* app, u32 item, u32 rect)
{
    Object& o = record<Object>(app, item);
    const u32 model = o.model;
    // The object's matrix (zero as the arena's room started).
    float matrix[9] = {};
    u32 centre[3];
    std::memcpy(centre, &app->getMemory<u32>(item + 0x5c), sizeof centre);
    if ((centre[2] & 0x7fffffff) == 0)
        centre[2] = 0x37800080;
    Vertex v{};
    project(app, centre[0], centre[1], centre[2], v);
    v.code = clipCode(app, v);
    uint32_t maxX = bitsOf(v.x), minX = maxX, maxY = bitsOf(v.y), minY = maxY;
    rotatedAboutX(app, matrix, bitsOf(o.turn[0]));
    frontend::simcameras::host::rotateY(app, matrix, bitsOf(o.turn[1]), matrix);
    frontend::simcameras::host::rotateZ(app, matrix, bitsOf(o.turn[2]), matrix);
    // The model's box: its half sizes, each corner's signs.
    const u32 hx = word(app, model + 0x28), hy = word(app, model + 0x2c), hz = word(app, model + 0x30);
    const u32 nx = bitsOf(float(-Float(fromBits(hx)))), ny = bitsOf(float(-Float(fromBits(hy))));
    const u32 nz = bitsOf(float(-Float(fromBits(hz))));
    const u32 box[24] = {nx, hy, hz, hx, hy, hz, hx, hy, nz, nx, hy, nz,
                           nx, ny, hz, hx, ny, hz, hx, ny, nz, nx, ny, nz};
    float corners[24], centreFloats[3], turnedFloats[24];
    std::memcpy(corners, box, sizeof corners);
    std::memcpy(centreFloats, centre, sizeof centreFloats);
    vertices::vec::transform(8, corners, matrix, centreFloats, turnedFloats);
    u32 turned[24];
    std::memcpy(turned, turnedFloats, sizeof turned);
    Vertex corner[8];
    for (u32 i = 0; i < 8; ++i)
    {
        u32* const p = turned + 3 * i;
        if ((p[2] & 0x7fffffff) == 0)
            p[2] = 0x37800080;
        corner[i] = Vertex{};
        project(app, p[0], p[1], p[2], corner[i]);
        corner[i].code = clipCode(app, corner[i]);
    }
    for (u32 i = 0; i < 8; ++i)
    {
        const float x = corner[i].x, y = corner[i].y;
        if (fcom(Float(x), Float(fromBits(maxX))).above())
            maxX = bitsOf(x);
        if (fcom(Float(x), Float(fromBits(minX))).cf)
            minX = bitsOf(x);
        if (fcom(Float(y), Float(fromBits(maxY))).above())
            maxY = bitsOf(y);
        if (fcom(Float(y), Float(fromBits(minY))).cf)
            minY = bitsOf(y);
    }
    const Float top = Float(fromBits(minY)), left = Float(fromBits(minX));
    const Float right = Float(fromBits(maxX)), bottom = Float(fromBits(maxY));
    const int32_t y0 = chopped<int32_t>(top), x0 = chopped<int32_t>(left);
    const int32_t width = chopped<int32_t>(fp::sub(right, left));
    const int32_t height = chopped<int32_t>(fp::sub(bottom, top));
    app->getMemory<uint16_t>(rect) = uint16_t(y0);
    app->getMemory<uint16_t>(rect + 2) = uint16_t(x0);
    app->getMemory<uint16_t>(rect + 4) = uint16_t(width);
    app->getMemory<uint16_t>(rect + 6) = uint16_t(height);
    return height;
}

/* ---- 0x4d79b0 ---- */

int32_t drawLogoOf(App* app, u32 texture, int32_t x, int32_t y, int32_t width, int32_t height,
                  uint32_t colour)
{
    const float depth = kScreenDepth(app), w = kScreenW(app);
    for (int32_t corner = 0; corner < 4; ++corner)
    {
        kQuad(app, corner).z = viaX87(depth);
        kQuad(app, corner).w = viaX87(w);
    }
    for (int32_t corner = 0; corner < 4; ++corner)
        kQuad(app, corner).colour = colour;
    kQuad(app, 3).x = float(Float(x));
    kQuad(app, 1).y = float(Float(y));
    const Float left = Float(kQuad(app, 3).x), top = Float(kQuad(app, 1).y);
    kQuad(app, 0).x = float(left);
    kQuad(app, 0).y = float(top);
    kQuad(app, 2).x = float(fp::add(left, Float(width)));
    const Float bottom = fp::add(Float(height), top);
    const float right = viaX87(kQuad(app, 2).x);
    kQuad(app, 3).y = float(bottom);
    kQuad(app, 1).x = right;
    kQuad(app, 2).y = float(bottom);
    graphics::sendState(app, 1u, texture);
    for (u32 corner = 0; corner < 4; ++corner)
        markCode(app, kQuadAt + 0x20 * corner);
    const u32 r = vertices::quadClipped(app, kQuadAt, kQuadAt + 0x20, kQuadAt + 0x40,
                                                             kQuadAt + 0x60);
    return int32_t(r);
}

/* ---- 0x467ac0 ---- */

int32_t resetLoaderOf(App* app, u32 loader)
{
    if (loader == 0)
        return 0;
    u32 r;
    r = frontend::appfiles::asyncSetFile(app, kNul);
    Loader& l = record<Loader>(app, loader);
    for (int i = 0; i < 4; ++i)
        l.reads[i] = 0;
    l.viv[0] = 0;
    l.modelName[0] = 0;
    l.textureName[0] = 0;
    l.shapesName[0] = 0;
    l.state = 0;
    l.waiting = 0;
    r = crt::memset(app, loader + 0x174, 0u, 0x10u);
    for (const u32 at : {0x188u, 0x18cu, 0x190u, 0x194u})
    {
        const u32 block = word(app, loader + at);
        if (block == 0)
            continue;
        r = ea::purgeBlock(app, block);
        setWord(app, loader + at, 0);
    }
    return int32_t(r);
}

/* ---- 0x467c40 ---- */

int32_t chooseFilesOf(App* app, u32 item)
{
    if (item == 0)
        return 0;
    Object& o = record<Object>(app, item);
    if (o.loader == 0)
        return 0;
    resetLoaderOf(app, o.loader);
    const int32_t kind = o.kind;
    u32 prefix = 0;
    bool identified = false;
    int16_t id = 0;
    // A car's: its .viv path and its files' prefix.
    auto car = [&](int32_t number) {
        carVivPathOf(app, number, o.loader);
        prefix = load::prefixOf(app, u32(number));
    };
    if (kind == 9 || kind == 10 || kind == kPlayer1 || kind == kPlayer2)
    {
        const u32& global = kind == 9 ? *&app->getMemory<u32>(kCarShown9.at) : kind == 10 ? *&app->getMemory<u32>(kCarShown10.at)
                            : gameSettings(app).players[kind == kPlayer1 ? 0 : 1].car;
        car(int32_t(global));
        identified = true;
        id = int16_t(global);
    }
    else if (kind == kTrackKind)
    {
        trackVivPathOf(app, o.loader);
        prefix = u32(trackModelNameOf(app, std::int32_t(gameSettings(app).track)));
        identified = true;
        id = int16_t(gameSettings(app).track);
    }
    else if (kind == 4 || kind == 6)
    {
        genericVivPathOf(app, o.loader);
        prefix = u32(genericModelNameOf(app, o.number));
    }
    else if (kind == kRandom3)
    {
        // A car at random, not the one drawn last if there are more than two.
        u32 count;
        count = load::carsListed(app);
        u32 chosen = 0;
        if (count != 0)
        {
            u32 r;
            r = port::nextRandom(app);
            chosen = r % count;
            if (int32_t(count) > 2)
                do
                {
                    r = port::nextRandom(app);
                    chosen = r % count;
                } while (chosen == u32(kRandomCar(app)));
        }
        kRandomCar.set(app, int32_t(chosen));
        car(int32_t(chosen));
        if (prefix == 0)
            return 0;
    }
    else if (kind == kSplit)
    {
        if (std::int32_t(gameSettings(app).opponentClass) < 4)
            return 0;
        car(std::int32_t(gameSettings(app).opponentClass) - 4);
        identified = true;
        id = int16_t(gameSettings(app).opponentClass);
    }
    else
    {
        return 0;
    }
    if (identified)
        o.loadingId = id;
    if (prefix == 0)
        return 0;
    crt::sprintf(app, o.loader + 0x100, kTwo, arena::Words{prefix, kFce});
    crt::sprintf(app, o.loader + 0x120, kTwo, arena::Words{prefix, kTga});
    crt::sprintf(app, o.loader + 0x140, kFsh, arena::Words({}));
    return 1;
}

/* ---- 0x467ea0, 0x467ef0 ---- */

namespace
{

/* The .viv's header's three words byte-swapped where they lie. */
void swapHead(App* app, u32 at)
{
    for (const u32 off : {0u, 0xcu, 8u})
    {
        const u32 v = word(app, at + off);
        setWord(app, at + off, (v << 24) | ((v & 0xff00) << 8) | ((v & 0xff0000) >> 8) | (v >> 24));
    }
}

}  // namespace

int32_t readPreheadOf(App* app, u32 loader)
{
    if (loader == 0)
        return 0;
    u32 r;
    r = crt::memset(app, loader + 0x174, 0u, 0x10u);
    r = frontend::appfiles::asyncSetFile(app, loader);
    r = frontend::appfiles::asyncRead(app, 0u, loader + 0x174, 0x10u);
    record<Loader>(app, loader).reads[0] = r;
    return r != 0 ? 1 : 0;
}

int32_t readHeadOf(App* app, u32 loader)
{
    if (loader == 0)
        return 0;
    Loader& l = record<Loader>(app, loader);
    if (l.reads[0] == 0)
        return 0;
    swapHead(app, loader + 0x174);
    u32 r;
    r = ea::reserved(app, kEmpty, l.head[3] + 0x20, 0x10u);
    l.vivHead = r;
    if (r == 0)
        return 0;
    r = frontend::appfiles::asyncSetFile(app, loader);
    r = frontend::appfiles::asyncRead(app, 0u, l.vivHead, l.head[3] + 0x20);
    l.reads[1] = r;
    return r != 0 ? 1 : 0;
}

/* ---- 0x468010, 0x468170, 0x4682c0 ---- */

int32_t readPartOf(App* app, u32 loader, int part)
{
    if (loader == 0)
        return 0;
    Loader& l = record<Loader>(app, loader);
    if (l.vivHead == 0)
        return 0;
    // port: the header's words turned round once.  The code did it again for each part, so every second look-up
    // had the count and the size the wrong way round, and with some sizes vivEntry's bound found nothing.
    constexpr u32 kVivMark = 0x42494746;  // 'BIGF', turned round
    if (word(app, l.vivHead) != kVivMark)
        swapHead(app, l.vivHead);
    // The entry's offset and size (0x4679f0: the entry named at the loader's +0x100 + 0x20 * part looked for in the header).
    u32 offset = 0, size = 0;
    ea::host::vivEntryNamed(app, l.vivHead, arena::text(app, loader + 0x100 + 0x20 * u32(part)), &offset, &size);
    if (offset == 0 || size == 0)
        return 0;
    u32 r;
    r = ea::reserved(app, kEmpty, size, 0x10u);
    setWord(app, loader + 0x18c + 4 * u32(part), r);
    if (part == 0)
        l.modelSize = size;
    if (r == 0)
        return 0;
    r = frontend::appfiles::asyncSetFile(app, loader);
    r = frontend::appfiles::asyncRead(app, offset, word(app, loader + 0x18c + 4 * u32(part)), size);
    l.reads[2 + part] = r;
    return r != 0 ? 1 : 0;
}

/* ---- 0x468410 ---- */

int32_t takeModelOf(App* app, u32 item)
{
    if (item == 0)
        return 0;
    Object& o = record<Object>(app, item);
    if (o.loader == 0)
        return 0;
    // The logo among the shapes read, made the logo's texture.
    const u32 shapes = record<Loader>(app, o.loader).shapesData;
    if (shapes != 0 && kLogoTexture(app) != 0)
    {
        u32 shape;
        shape = ea::shapeLocated(app, shapes, kLogo);
        if (shape != 0)
        {
            const u32 place = word(app, shape + 0xc);
            kLogoX.set(app, int32_t(place << 20) >> 20);
                        kLogoY.set(app, int32_t(place << 4) >> 20);
            graphics::shapeIntoTextureOf(app, u32(kLogoTexture(app)), shape, 0x100u,
                                                                      u32(kLogoPalette(app)));
            o.logo = 1;
        }
        else
            o.logo = 0;
    }
    else
        o.logo = 0;
    Loader& l = record<Loader>(app, o.loader);
    if (l.modelData == 0 || l.textureData == 0)
        return 0;
    if (o.modelData != 0)
    {
        frontend::renderobjects::modelFree(app, o.modelData);
        o.modelData = 0;
        o.model = 0;
    }
    if (o.shadow != 0)
    {
        frontend::renderobjects::modelFree(app, o.shadow);
        o.shadow = 0;
    }
    if (o.textureData != 0)
    {
        ea::purgeBlock(app, o.textureData);
        o.textureData = 0;
    }
    o.modelData = record<Loader>(app, o.loader).modelData;
    o.textureData = record<Loader>(app, o.loader).textureData;
    record<Loader>(app, o.loader).modelData = 0;
    record<Loader>(app, o.loader).textureData = 0;
    return 1;
}

/* ---- 0x468580, 0x4685e0 ---- */

namespace
{

/* The object's alpha a step on (16 a tick of the clock), held to 0..0xff. */
void fadeStep(App* app, Object& o, int32_t step)
{
    const int32_t clock = kClock(app);
    if (clock == o.fadeClock)
        return;
    int32_t a = int32_t(uint32_t(o.alpha) + uint32_t(step));
    if (a < 0)
        a = 0;
    else if (a > 0xff)
        a = 0xff;
    o.fadeClock = clock;
    o.alpha = a;
}

}  // namespace

int32_t fadeInOf(App* app, u32 item)
{
    Object& o = record<Object>(app, item);
    fadeStep(app, o, 0x10);
    return o.alpha == 0xff ? 1 : 0;
}

int32_t fadeOutOf(App* app, u32 item)
{
    Object& o = record<Object>(app, item);
    fadeStep(app, o, -0x10);
    return o.alpha == 0 ? 1 : 0;
}

/* ---- 0x468670 ---- */

void wantedChangedOf(App* app, u32 item)
{
    Object& o = record<Object>(app, item);
    const u32 clock = u32(kClock(app));
    if (int32_t(uint32_t(o.checkClock) + 0x80) < int32_t(clock))
    {
        o.checkClock = int32_t(clock);
        const u32 kindIndex = (((clock & 0xffff0000u) | uint16_t(o.kind)) - 1) & 0xffff;
        if (kindIndex <= 9)
        {
            // Each kind's car (or track) against the one shown: another one
            // wanted, unless one is loading already.
            GameSettings& settings = gameSettings(app);
            const u32* const globals[10] = {&settings.players[0].car, &settings.players[1].car, nullptr, nullptr, &settings.track, nullptr, nullptr,
                                              &settings.opponentClass, &app->getMemory<u32>(0x664788), &app->getMemory<u32>(0x664784)};
            const u32* const global = globals[kindIndex];
            if (global != nullptr)
            {
                if (int32_t(o.shownId) != int32_t(*global) && o.loading == 0)
                    o.wanted = 1;
            }
            else if (kindIndex == 2 && o.loading == 0 && o.wanted == 0)
                o.wanted = 1;
        }
    }
    if (o.automatic != 0 && o.wanted != 0 && o.loading == 0)
    {
        o.loading = 1;
        o.wanted = 0;
        record<Loader>(app, o.loader).state = 1;
    }
    return;
}

/* ---- 0x468860 ---- */

int32_t runLoaderOf(App* app, u32 item)
{
    u32 r;
    r = frontend::loop::shownNow(app, item);
    if (r == 0)
        return 0;
    if (item == 0)
        return 0;
    Object& o = record<Object>(app, item);
    if (o.loader == 0)
        return 0;
    wantedChangedOf(app, item);
    if (o.loading == 0)
        return 1;
    stream::runDueTasks(app, 0u);
    int32_t result = 1;
    const u32 loader = o.loader;
    const int32_t state = record<Loader>(app, loader).state;
        // A step failed: traced, the loader started afresh, the load given up.
    auto failed = [&](u32 text) {
        // The hook takes nothing: the text the code pushes for it is not read.
        raceload::noHook(app);
        result = 0;
        resetLoaderOf(app, o.loader);
        o.loading = 0;
    };
    // A step asked for: its read waited on next.
    auto asked = [&](int32_t waiting) {
        record<Loader>(app, o.loader).state = 0;
        record<Loader>(app, o.loader).waiting = waiting;
    };
    switch (state)
    {
    case 1:
    {
        const int32_t chosen = chooseFilesOf(app, item);
        if (chosen != 0)
            record<Loader>(app, o.loader).state = 2;
        else
            failed(kStartFailed);
        break;
    }
    case 2:
    case 3:
    case 4:
    case 5:
    {
        static const u32 texts[4] = {kPreheadFailed, kHeadFailed, kModelFailed, kTextureFailed};
        const int32_t read = state == 2 ? readPreheadOf(app, loader)
                           : state == 3 ? readHeadOf(app, loader)
                                        : readPartOf(app, loader, state - 4);
        if (read != 0)
            asked(state - 1);
        else
            failed(texts[state - 2]);
        break;
    }
    case 6:
    {
        const int32_t read = readPartOf(app, loader, 2);
        if (read != 0)
            asked(5);
        else
        {
            record<Loader>(app, o.loader).waiting = 0;
            record<Loader>(app, o.loader).state = 7;
        }
        break;
    }
    case 7:
    case 8:
    case 9:
        record<Loader>(app, loader).state = 0;
        record<Loader>(app, o.loader).waiting = state - 1;
        break;
    default:
        break;
    }
    const int32_t waiting = record<Loader>(app, o.loader).waiting;
    switch (waiting)
    {
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    {
        // A read waited on: once it is done, the step after it.
        stream::runDueTasks(app, 0u);
        u32 done;
        done = frontend::appfiles::asyncReadStatus(app, record<Loader>(app, o.loader).reads[waiting - 1]);
        if (done == 0)
            break;
        record<Loader>(app, o.loader).waiting = 0;
        int32_t next = waiting + 2;
        if (waiting == 4)
            next = o.kind == kPlayer1 || o.kind == kPlayer2 || o.kind == kSplit ? 6 : 7;
        else if (waiting == 5)
            next = 7;
        record<Loader>(app, o.loader).state = next;
        break;
    }
    case 6:
    {
        const int32_t gone = fadeOutOf(app, item);
        if (gone != 0)
        {
            record<Loader>(app, o.loader).waiting = 0;
            record<Loader>(app, o.loader).state = 8;
        }
        break;
    }
    case 7:
    {
        const int32_t taken = takeModelOf(app, item);
        if (taken != 0)
        {
            record<Loader>(app, o.loader).waiting = 0;
            record<Loader>(app, o.loader).state = 9;
            makeTextureOf(app, item);
        }
        break;
    }
    case 8:
    {
        const int32_t there = fadeInOf(app, item);
        if (there != 0)
        {
            record<Loader>(app, o.loader).waiting = 0;
            record<Loader>(app, o.loader).state = 0;
            o.shownId = o.loadingId;
            objectUp(app, item);
            o.loading = 0;
        }
        break;
    }
    default:
        break;
    }
    return result;
}

/* ---- 0x468da0 ---- */

int32_t carColourOf(App* app, u32 item, u32* out)
{
    Object& o = record<Object>(app, item);
    const u32 index = u32(uint16_t(o.kind) - 1) & 0xffff;
    if (index > 9)
        return 0;
    switch (index)
    {
    case 8:
    case 9:
        // The generic car's and the cars shown: the model's first colour.
        for (u32 i = 0; i < 4; ++i)
            out[i] = word(app, record<Object>(app, item).model + 0x800 + 4 * i);
        return 1;
    case 2:
    case 7:
    {
        // A random car's: one of the model's colours at random.
        const u32 model = o.model;
        if (word(app, model + 0x7fc) == 0)
            return 0;
        u32 r;
        r = port::nextRandom(app);
        const u32 chosen = (r % word(app, model + 0x7fc)) << 4;
        for (u32 i = 0; i < 4; ++i)
            out[i] = word(app, record<Object>(app, item).model + chosen + 0x800 + 4 * i);
        return 1;
    }
    case 0:
    case 1:
    {
        // The players': the colour they chose, as hue, saturation and value.
        const auto car = [&] { return int32_t(gameSettings(app).players[index == 0 ? 0 : 1].car); };
        // The colour's four bytes (fields' carColourBytes), zero when the car has none, turned to hue,
        // saturation and value (load's colourToHsv) into the four words at `out`.
        std::uint8_t bytes[4] = {};
        const u32 r = u32(fields::chosenColour(app, u32(car()), int32_t(index)));
        fields::carColourBytes(app, u32(car()), int32_t(r), int32_t(index), bytes);
        const u32 rgb[4] = {bytes[0], bytes[1], bytes[2], bytes[3]};
        load::host::colourToHsv(rgb, out);
        return 1;
    }
    default:
        return 0;
    }
}

/* ---- 0x468f00 ---- */

int32_t makeTextureOf(App* app, u32 item)
{
    // The colour's four words: carColourOf writes them (load's colourToHsv) and the texture's load (load's
    // tgaLoaded) reads them.  The default first.
    u32 colour[4] = {};
    if (item == 0)
        return 0;
    Object& o = record<Object>(app, item);
    if (o.modelData == 0 || o.textureData == 0 || o.texture == 0)
        return int32_t(item);
    u32 r;
    if (o.model == 0)
    {
        r = loader::fceModelReady(app, o.modelData);
        o.model = r;
    }
    if (o.model == 0)
        return int32_t(item);
    // The object pushed back far enough for the model to be in front of the eye.
    const float back = float(fp::add(Float(1.0), F(app, o.model + 0x30)));
    if (fcom(Float(fromBits(o.position[2])), Float(back)).cf)
        o.position[2] = bitsOf(back);
    const int32_t coloured = carColourOf(app, item, colour);
    if (coloured != 0)
        load::host::tgaLoaded(app, o.model, o.textureData, 0x100, o.texture, colour, 1, 0);
    else
        load::host::tgaLoaded(app, o.model, o.textureData, 0x100, o.texture, nullptr, 1, 0);
    if (o.shadow != 0)
        return int32_t(item);
    // The model's copy for the shadow.
    r = ea::reserved(app, kEmpty, record<Loader>(app, o.loader).modelSize, 0x10u);
    o.shadow = r;
    ea::moveMemory(app, o.shadow, o.model, record<Loader>(app, o.loader).modelSize);
    r = loader::fceModelReady(app, o.shadow);
    o.shadow = r;
    return int32_t(r);
}

/* ---- 0x466cf0 ---- */

int32_t drawObject(App* app, u32 item, u32 pressed)
{
    // The matrices, the light, the place and the lists, as the code's frame has them, zero as it started.
    float identity[9] = {}, matrix[9] = {}, mirrored[9] = {};
    float light[3] = {}, place[3] = {};
    u32 drawn[2] = {}, shadows[2] = {}, flares[2] = {};
    u32 r;
    std::memcpy(light, kLightDirection, sizeof light);
    for (u32* const list : {drawn, shadows, flares})
    {
        frontend::rendercars::host::emptyList(list);
    }
    r = frontend::loop::shownNow(app, item);
    if (r == 0)
        return 0;
    Object& o = record<Object>(app, item);
    if (o.kind == kSplit && std::int32_t(gameSettings(app).opponentClass) < 4)
    {
        // The split screen's object with fewer than 4 players: no car.
        o.shownId = -1;
        if (o.modelData != 0)
        {
            frontend::renderobjects::modelFree(app, o.modelData);
            o.modelData = 0;
            o.model = 0;
        }
        return 0;
    }
    runLoaderOf(app, item);
    if (o.model == 0)
        return 0;
    if (o.textureStale != 0)
    {
        o.textureStale = 0;
        makeTextureOf(app, item);
    }
    if (o.logo != 0 && (o.kind == kPlayer1 || o.kind == kPlayer2 || o.kind == kSplit))
    {
        if (kLogoTexture(app) != 0)
            drawLogoOf(app, kLogoTexture(app), kLogoX(app), kLogoY(app), 0x100, 0x100,
                       uint32_t(o.alpha) << 24 | 0xffffff);
    }
    // The clock: the time since the object was last drawn.
    const int32_t clock = kClock(app);
    if (o.lastClock == 0)
        o.lastClock = clock;
    const int32_t elapsed = int32_t(uint32_t(clock) - uint32_t(o.lastClock));
    o.lastClock = clock;
    const float dt = float(Float(elapsed));
    if (kNoMouse(app) == 0)
        dragSpin(app, item, pressed);
    // A spin faster than the object's own turn slowed, a step a tick.
    const float own = float(fp::mul(F(app, item + 0x54), F(app, kPerDegree)));
    const float ownSize = fcom(Float(0.0), Float(own)).belowOrEqual() ? own : float(-Float(own));
    const float spinSize = fcom(Float(0.0), Float(o.spin[1])).belowOrEqual() ? o.spin[1] : float(-Float(o.spin[1]));
    if (fcom(Float(spinSize), Float(ownSize)).above())
        for (int32_t n = 0; n < chopped<int32_t>(Float(dt)); ++n)
            o.spin[1] = float(fp::mul(Float(o.spin[1]), F(app, kSlowing)));
    if ((kMenuFlags(app) & 0x40) != 0)
    {
        // Over a race: the screen cleared behind it, its turn the pause's.
        const u32 colour = kPaused(app) != 0 && kPauseShown(app) == 0 ? 0xff00ff00 : 0xff000000;
        draw2d::filled(app, 0, 0, 0x27f, 0x1df, colour);
        o.turn[1] = fromBits(kPauseTurn(app));
    }
    else if (o.dragging == 0)
    {
        const Float t = Float(dt);
        const Float a = fp::mul(t, Float(o.spin[0]));
        const Float b = fp::mul(t, Float(o.spin[1]));
        const Float c = fp::mul(t, Float(o.spin[2]));
        const Float k = D(app, kPerMillisecond);
        const Float x = fp::add(fp::mul(a, k), Float(o.turn[0]));
        const Float y = fp::add(fp::mul(b, k), Float(o.turn[1]));
        const Float z = fp::add(fp::mul(k, c), Float(o.turn[2]));
        o.turn[0] = float(x);
        o.turn[1] = float(y);
        o.turn[2] = float(z);
    }
    // The object's matrix, the renderer's states, the light.
    rotatedAboutX(app, matrix, bitsOf(o.turn[0]));
    frontend::simcameras::host::rotateY(app, matrix, bitsOf(o.turn[1]), matrix);
    frontend::simcameras::host::rotateZ(app, matrix, bitsOf(o.turn[2]), matrix);
    collide::hudStates(app);
    graphics::sendState(app, 0x15u, 0u);
    decompiled::sunLightingReset(app);
    frontend::renderobjects::modelSetShading(app, 1u);
    vertices::vec::unit(light, light);
    frontend::renderobjects::host::modelSetLight(app, light);
    frontend::renderobjects::modelSetColour(app, 0xffafafafu);
    {
        const uint32_t white = faded(0xffffffff, fadeOf(o.alpha));
        const uint32_t grey = faded(0x7f7f7f7f, fadeOf(o.alpha));
        render::glareColoursSet(app, grey, white);
    }
    const int32_t kind = o.kind;
    setWord(app, kShadowPass, 0);
    if ((kind >= 1 && kind <= 3) || (kind >= kSplit && kind <= 10))
    {
        std::memcpy(identity, kIdentity, sizeof identity);
        std::memcpy(place, &app->getMemory<float>(item + 0x5c), sizeof place);
        std::memcpy(mirrored, matrix, sizeof mirrored);
        // The second row's signs turned.
        for (float* const sign : {&mirrored[3], &mirrored[5], &mirrored[4]})
            *sign = fromBits(bitsOf(*sign) ^ 0x80000000u);
        std::memcpy(place, &app->getMemory<float>(item + 0x5c), sizeof place);
        // The shadow's place: the object's, below it by the model's height.
        place[1] = float(fp::sub(Float(place[1]), fp::mul(F(app, o.model + 0x2c), D(app, kTwice))));
        frontend::renderobjects::objectsBegin(app);
        frontend::renderobjects::modelSetAlphas(app, uint32_t(o.alpha) & 0xff, uint32_t(o.alpha >> 1) & 0xff);
        if ((kMenuFlags(app) & 0x40) == 0 || (kPaused(app) != 0 && kPauseShown(app) == 0))
        {
            // The car: its body, its glass, its four wheels.
            const float* const at = vertices::vec::floats(app, item + 0x5c);
            drawModel(app, o.model, 0, nullptr, o.model + 0xfc, matrix, at, kLightsTail(app));
            drawModel(app, o.model, 0xc, nullptr, o.model + 0x18c, matrix, at, kLightsTail(app));
            drawModel(app, o.model, 1, identity, o.model + 0x108, matrix, at, 0);
            drawModel(app, o.model, 2, identity, o.model + 0x114, matrix, at, 0);
            drawModel(app, o.model, 3, identity, o.model + 0x120, matrix, at, 0);
            drawModel(app, o.model, 4, identity, o.model + 0x12c, matrix, at, 0);
        }
        frontend::renderobjects::host::objectsEnd(app, drawn);
        frontend::renderobjects::objectsBegin(app);
        if (((kMenuFlags(app) & 0x40) == 0 || kPauseShown(app) != 0) && o.shadowed != 0
            && (kDriverFlags(app) & 6) == 0)
        {
            // The shadow: the copy of the model mirrored below the car, dim.
            const int32_t scaled = int32_t(uint32_t(o.alpha) * 155u);
            const int32_t dim = scaled < 0 ? int32_t(uint32_t(scaled) + 0xff) >> 8 : scaled >> 8;
            frontend::renderobjects::modelSetAlphas(app, uint32_t(dim) & 0xff, uint32_t(dim >> 2) & 0xff);
            frontend::renderobjects::modelSetColour(app, 0xff4f5f7fu);
            // The light's y turned.
            light[1] = fromBits(bitsOf(light[1]) ^ 0x80000000u);
            frontend::renderobjects::host::modelSetLight(app, light);
            const u32 tail = kLightsTail(app);
            app->getMemory<uint8_t>(kShadowPass) ^= 1;
            drawModel(app, o.shadow, 0, nullptr, o.model + 0xfc, mirrored, place, tail);
            drawModel(app, o.shadow, 1, identity, o.model + 0x108, mirrored, place, 0);
            drawModel(app, o.shadow, 2, identity, o.model + 0x114, mirrored, place, 0);
            drawModel(app, o.shadow, 3, identity, o.model + 0x120, mirrored, place, 0);
            drawModel(app, o.shadow, 4, identity, o.model + 0x12c, mirrored, place, 0);
            app->getMemory<uint8_t>(kShadowPass) ^= 1;
            frontend::renderobjects::modelSetAlphas(app, 0xffu, 0x7fu);
            frontend::renderobjects::host::objectsEnd(app, shadows);
        }
        if ((kMenuFlags(app) & 0x40) == 0 || (kPaused(app) == 0 && kPauseShown(app) == 0))
        {
            lightFlares(app, o.model, matrix, item + 0x5c, uint32_t(o.alpha) & 0xff, flares);
        }
        if (kAfterState(app) == 0)
        {
            frontend::rendereffects::host::polygonsSorted(app, shadows, shadows[0]);
            frontend::rendereffects::host::polygonsSorted(app, drawn, drawn[0]);
        }
        frontend::rendercars::host::joinLists(app, drawn, shadows[0], shadows[1], drawn[0], drawn[1]);
    }
    else
    {
        // The generic car, the track: the model alone, its glass after it.
        frontend::renderobjects::modelSetAlphas(app, uint32_t(o.alpha) & 0xff, uint32_t(o.alpha >> 1) & 0xff);
        frontend::renderobjects::objectsBegin(app);
        const float* const at = vertices::vec::floats(app, item + 0x5c);
        drawModel(app, o.model, 1, nullptr, o.model + 0x108, matrix, at, 0);
        frontend::renderobjects::host::objectsEnd(app, shadows);
        frontend::renderobjects::objectsBegin(app);
        drawModel(app, o.model, 0, nullptr, o.model + 0xfc, matrix, at, 0);
        frontend::renderobjects::host::objectsEnd(app, drawn);
        frontend::rendercars::host::joinLists(app, drawn, shadows[0], shadows[1], drawn[0], drawn[1]);
    }
    collide::drawList(app, drawn[0]);
    graphics::sendState(app, 4u, 0u);
    collide::drawList(app, flares[0]);
    graphics::sendState(app, 4u, kAfterState(app));
    frontend::rendercars::arenaRewind(app);
    collide::screenStates(app);
    return 0;
}

/* ---- 0x4675b0 ---- */

int32_t objectKey(App* app, u32 item)
{
    frontend::loop::shownNow(app, item);
    return 0;
}

/* ---- 0x4675d0 ---- */

int32_t objectPass(App* app, u32 item)
{
    u32 r;
    r = frontend::loop::shownNow(app, item);
    if (r == 0)
        return 0;
    if (kNoMouse(app) != 0)
        return 0;
    const Object& o = record<Object>(app, item);
    if (o.kind == kSplit && std::int32_t(gameSettings(app).opponentClass) < 4)
        return 0;
    if (o.loading != 0 || o.wanted != 0)
        return 4;
    if (o.dragging != 0)
        return 2;
    return 1;
}

/* ---- 0x467650 ---- */

int32_t objectUp(App* app, u32 item)
{
    u32 r;
    r = frontend::loop::shownNow(app, item);
    if (r == 0)
        return 0;
    Object& o = record<Object>(app, item);
    if (o.kind == kSplit && std::int32_t(gameSettings(app).opponentClass) < 4)
    {
        o.rect[1] = 0;
        o.rect[2] = 0;
        o.rect[3] = 0;
        const uint8_t flags = uint8_t(o.flags | 1);
        o.rect[0] = 0;
        o.flags = flags;
        return int32_t((r & 0xffff00ffu) | u32(flags) << 8);
    }
    if (o.model != 0 && o.unused84 != 0)
    {
        const int32_t bounds = screenBounds(app, item, item + 0x1a);
        o.flags &= 0xfe;
        return bounds;
    }
    o.rect[1] = 0;
    o.rect[2] = 0;
    o.rect[3] = 0;
    const uint8_t flags = uint8_t(o.flags | 1);
    o.rect[0] = 0;
    o.flags = flags;
    return int32_t(r);
}

/* ---- 0x467700, 0x467930 ---- */

namespace
{

/* What showing and hiding both let go: the loader, the models, the texture. */
void letGo(App* app, u32 item, u32& r, bool hidden)
{
    Object& o = record<Object>(app, item);
    if (o.loader != 0)
    {
        resetLoaderOf(app, o.loader);
        r = ea::purgeBlock(app, o.loader);
        o.loader = 0;
    }
    if (o.modelData != 0)
    {
        r = frontend::renderobjects::modelFree(app, o.modelData);
        o.modelData = 0;
        o.model = 0;
    }
    if (o.shadow != 0)
    {
        r = frontend::renderobjects::modelFree(app, o.shadow);
        o.shadow = 0;
    }
    r = o.textureData;
    if (o.textureData != 0)
    {
        r = ea::purgeBlock(app, o.textureData);
        o.textureData = 0;
    }
    return;
}

}  // namespace

int32_t objectShown(App* app, u32 item)
{
    u32 r;
    r = frontend::loop::shownNow(app, item);
    if (r == 0)
        return 0;
    Object& o = record<Object>(app, item);
    o.texture = 0;
    o.alpha = 0xff;
    o.textureStale = 0;
    o.loading = 0;
    o.wanted = 0;
    o.automatic = 1;
    o.dragging = 0;
    o.rect[0] = -1;
    o.rect[1] = -1;
    o.rect[2] = 0;
    o.rect[3] = 0;
    o.shownId = -1;
    o.checkClock = 0;
    o.loadingId = -1;
    const uint8_t flags = uint8_t(o.flags | 1);
    r = (r & 0xffff00ffu) | u32(flags) << 8;
    o.logo = 0;
    o.flags = flags;
    letGo(app, item, r, false);
    // A loader afresh, a texture of the object's own, the first car loaded
    // as far as the screen lets it.
    r = ea::reserved(app, kEmpty, 0x1a0u, 0x10u);
    o.loader = r;
    if (r != 0)
    {
        r = graphics::allocatedTexture(app, 0x100u, 0x100u);
        o.texture = r;
        if (r != 0)
        {
            r = crt::memset(app, o.loader, 0u, 0x1a0u);
            o.wanted = 1;
            for (;;)
            {
                r = u32(runLoaderOf(app, item));
                if (o.loading == 0 || r == 0)
                    break;
                r = o.loader;
                if (record<Loader>(app, o.loader).waiting == 8)
                    break;
            }
        }
    }
    // Its turn from its angles in degrees, less half a turn; its spins.
    const Float k = D(app, kDegrees);
    const Float a = fp::mul(Float(o.angles[0]), k), b = fp::mul(Float(o.angles[1]), k);
    const Float c = fp::mul(Float(o.angles[2]), k), d = fp::mul(Float(o.spins[0]), k);
    const Float e = fp::mul(Float(o.spins[1]), k), f = fp::mul(k, Float(o.spins[2]));
    const uint8_t menuFlags = kMenuFlags(app);
    o.spin[0] = float(d);
    o.spin[1] = float(e);
    o.spin[2] = float(f);
    const Float half = D(app, kHalfBack);
    const Float x = fp::add(a, half), y = fp::add(b, half), z = fp::add(half, c);
    o.turn[1] = float(y);
    o.turn[2] = float(z);
    o.turn[0] = float(x);
    if ((menuFlags & 0x40) != 0)
    {
        // Over a race: still, and up where the pause's screens want it.
        if (o.kind != kTrackKind)
            o.position[1] = 0x3f3d70a4;
        o.spin[1] = fromBits(0);
        o.spin[2] = fromBits(0);
        o.spin[0] = fromBits(0);
    }
    o.mouseClock = 0;
    o.fadeClock = 0;
    o.lastClock = 0;
    return int32_t(r);
}

int32_t objectHidden(App* app, u32 item)
{
    u32 r;
    r = frontend::loop::shownNow(app, item);
    if (r == 0)
        return 0;
    Object& o = record<Object>(app, item);
    const uint8_t flags = uint8_t(o.flags & 0xfb);
    o.dragging = 0;
    r = (r & 0xffff00ffu) | u32(flags) << 8;
    o.flags = flags;
    letGo(app, item, r, true);
    o.model = 0;
    o.texture = 0;
    return int32_t(r);
}

}  // namespace obj3d
}  // namespace port
}  // namespace nfs3hp
