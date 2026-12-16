#include "port_snd_binaural.h"
#include "port_snd_mixer.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <cmath>
#include <cstring>

#ifdef __ANDROID__
#include <jni.h>
#endif

/* The head model of port_snd_binaural.h.  For a source at azimuth az (0
 * ahead, positive to the right), s = sin az and c = cos az:
 *
 * - the far ear hears it later by Woodworth's (a / v)(phi + sin phi), phi the
 *   lateral angle asin |s|: at most 0.66 ms, 14.5 frames at the mixer's
 *   22050 Hz, read from the channel's history between two frames;
 * - each ear through Brown and Duda's head shadow, the shelf
 *   (1 + j alpha w / 2w0) / (1 + j w / 2w0), w0 = v / a, by the bilinear
 *   transform; alpha from 2 (the source on that ear's side: highs up 6 dB) to
 *   0.1 (shadowed: highs down) by the angle theta between the source and the
 *   ear's axis, alpha = 1.05 + 0.95 cos(theta * 180 / 150); low frequencies
 *   pass as they are;
 * - a broadband level a little higher at the near ear, lower at the far one;
 * - from behind (c < 0) the highs taken down a little, both ears alike.
 *
 * a = 8.75 cm, v = 343 m/s.  The levels the voice was given (even, its
 * volume) scale the result as the game's mono add scales a sample: level *
 * sample / 256. */
namespace nfs3hp
{
namespace port
{
namespace binaural
{

namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr double kHeadRadius = 0.0875;  // metres
constexpr double kSoundSpeed = 343.0;   // metres a second
constexpr double kRearCorner = 2500.0;  // Hz: what "behind" dulls above
constexpr float kDelayStep = 0.05f;     // the most a delay moves in a frame, in frames
constexpr unsigned kHistory = 64;       // frames of a channel's sound kept, a power of 2
constexpr int32_t kChannels = 16;

constexpr Var<int32_t> kSetup3d{0x5525a4};  // the game's 3D setup on
constexpr Var<u32> kMixOutput{0x9f6b20};    // the mixer's output, a Mix

/* What the head does to a source at one angle. */
struct Shape
{
    float delayLeft, delayRight;           // frames
    float b0Left, b1Left, a1Left;          // the left ear's shelf
    float b0Right, b1Right, a1Right;       // the right ear's
    float gainLeft, gainRight;             // the broadband levels
    float rear, rearPole;                  // how much the highs go from behind; its low pass's step
};

/* A channel's state between blocks. */
struct Head
{
    bool live = false;
    int32_t handle = 0;
    u32 angle = 0;
    u32 rate = 0;
    Shape shape{};
    float history[kHistory] = {};
    u32 at = 0;
    float rearLow = 0;
    float delayLeft = 0, delayRight = 0;
    float inLeft = 0, outLeft = 0, inRight = 0, outRight = 0;
};

std::atomic<bool> s_headphones{false};
std::atomic<bool> s_centered[kChannels];
Head s_heads[kChannels];

double alphaAt(double theta)
{
    return 1.05 + 0.95 * std::cos(theta * (180.0 / 150.0));
}

/* An ear's shelf for `alpha` at `rate`: b0, b1, a1. */
void shelf(double alpha, double rate, float& b0, float& b1, float& a1)
{
    const double beta = rate * kHeadRadius / kSoundSpeed;  // K / 2w0, K = 2 * rate
    b0 = float((1 + alpha * beta) / (1 + beta));
    b1 = float((1 - alpha * beta) / (1 + beta));
    a1 = float((1 - beta) / (1 + beta));
}

Shape shapeAt(u32 angle, u32 rate)
{
    const double az = double(angle & 0xffff) * (2 * kPi / 65536.0);
    const double s = std::sin(az), c = std::cos(az);
    const double side = std::fabs(s) > 1 ? 1 : std::fabs(s);
    const double itd = kHeadRadius / kSoundSpeed * (std::asin(side) + side) * double(rate);
    Shape h{};
    h.delayLeft = s > 0 ? float(itd) : 0.0f;
    h.delayRight = s < 0 ? float(itd) : 0.0f;
    const double clamped = s > 1 ? 1 : s < -1 ? -1 : s;
    shelf(alphaAt(std::acos(-clamped)), rate, h.b0Left, h.b1Left, h.a1Left);
    shelf(alphaAt(std::acos(clamped)), rate, h.b0Right, h.b1Right, h.a1Right);
    const double nearer = 1 + 0.12 * side, farther = 1 - 0.25 * side;
    h.gainLeft = float(s < 0 ? nearer : farther);
    h.gainRight = float(s > 0 ? nearer : farther);
    h.rear = float(c < 0 ? -0.6 * c : 0.0);
    h.rearPole = float(1 - std::exp(-2 * kPi * kRearCorner / double(rate)));
    return h;
}

/* The history `delay` frames before the frame at `at`, between two frames. */
float delayed(const Head& h, u32 at, float delay)
{
    const u32 whole = u32(delay);
    const float part = delay - float(whole);
    const float a = h.history[(at - whole) & (kHistory - 1)];
    const float b = h.history[(at - whole - 1) & (kHistory - 1)];
    return a + (b - a) * part;
}

float toward(float now, float wanted)
{
    const float d = wanted - now;
    return d > kDelayStep ? now + kDelayStep : d < -kDelayStep ? now - kDelayStep : wanted;
}

int16_t addSaturated(int16_t a, float b)
{
    const long v = long(a) + std::lrintf(b);
    return int16_t(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

}  // namespace

void setHeadphones(bool on)
{
    if (s_headphones.exchange(on, std::memory_order_relaxed) != on)
        SDL_Log("[SND] 3D: headphones %s", on ? "out" : "off");
}

bool placing(App* app)
{
    return s_headphones.load(std::memory_order_relaxed) && kSetup3d(app) != 0
           && kMixOutput(app) == u32(Mix::OutputStereo16);
}

void setCentered(int32_t index, bool centered)
{
    if (index >= 0 && index < kChannels)
        s_centered[index].store(centered, std::memory_order_relaxed);
}

bool centered(int32_t index)
{
    return index >= 0 && index < kChannels && s_centered[index].load(std::memory_order_relaxed);
}

Sides placedSides(App* app, int32_t index, u32 volume, const Sides& panned)
{
    if (!placing(app))
    {
        setCentered(index, false);
        return panned;
    }
    setCentered(index, true);
    const int32_t v = int32_t(volume) < 0 ? 0 : int32_t(volume) > 0x7f ? 0x7f : int32_t(volume);
    return {v, v};
}

void added(App* app, int32_t index, int32_t left, int32_t right, bool eightBit, int32_t count, u32 source,
           u32 target)
{
    if (index < 0 || index >= kChannels || count <= 0)
        return;
    Head& h = s_heads[index];
    const u32 angle = kPlatform(app, index).position;
    const u32 rate = kMixRate(app) != 0 ? kMixRate(app) : 22050;
    const int32_t handle = kVoices(app, index).handle;
    if (!h.live || h.handle != handle || h.rate != rate || h.angle != angle)
    {
        const bool fresh = !h.live || h.handle != handle || h.rate != rate;
        h.shape = shapeAt(angle, rate);
        h.angle = angle;
        h.rate = rate;
        if (fresh)
        {
            std::memset(h.history, 0, sizeof h.history);
            h.at = 0;
            h.rearLow = 0;
            h.inLeft = h.outLeft = h.inRight = h.outRight = 0;
            h.delayLeft = h.shape.delayLeft;
            h.delayRight = h.shape.delayRight;
            h.handle = handle;
            h.live = true;
        }
    }
    const Shape& k = h.shape;
    const float level = float((left < 0 ? -left : left) + (right < 0 ? -right : right)) * (0.5f / 256.0f);
    const float gainLeft = k.gainLeft * level, gainRight = k.gainRight * level;
    uint8_t* const m = &app->getMemory<uint8_t>(0);
    for (int32_t i = 0; i < count; ++i)
    {
        float x;
        if (eightBit)
            x = float(int16_t(uint16_t(m[source + u32(i)]) << 8));
        else
        {
            int16_t v;
            std::memcpy(&v, m + source + 2 * u32(i), 2);
            x = float(v);
        }
        h.rearLow += k.rearPole * (x - h.rearLow);
        x -= k.rear * (x - h.rearLow);
        h.history[h.at & (kHistory - 1)] = x;
        h.delayLeft = toward(h.delayLeft, k.delayLeft);
        h.delayRight = toward(h.delayRight, k.delayRight);
        const float l = delayed(h, h.at, h.delayLeft), r = delayed(h, h.at, h.delayRight);
        ++h.at;
        const float yl = k.b0Left * l + k.b1Left * h.inLeft - k.a1Left * h.outLeft;
        const float yr = k.b0Right * r + k.b1Right * h.inRight - k.a1Right * h.outRight;
        h.inLeft = l;
        h.outLeft = yl;
        h.inRight = r;
        h.outRight = yr;
        const u32 t = target + 4 * u32(i);
        int16_t a, b;
        std::memcpy(&a, m + t, 2);
        std::memcpy(&b, m + t + 2, 2);
        a = addSaturated(a, yl * gainLeft);
        b = addSaturated(b, yr * gainRight);
        std::memcpy(m + t, &a, 2);
        std::memcpy(m + t + 2, &b, 2);
    }
}

void idle(int32_t index)
{
    if (index >= 0 && index < kChannels)
        s_heads[index].live = false;
}

}  // namespace binaural
}  // namespace port
}  // namespace nfs3hp

#ifdef __ANDROID__
/* Whether the sound goes out to headphones -- wired, USB, Bluetooth -- as
 * NFS3Activity's audio device callback finds it, again on every change.
 * Called on the Android UI thread. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeSetHeadphones(JNIEnv*, jclass, jboolean on)
{
    nfs3hp::port::binaural::setHeadphones(on != JNI_FALSE);
}
#endif
