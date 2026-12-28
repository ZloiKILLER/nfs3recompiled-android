#include "port_frames.h"

#include <SDL3/SDL.h>
#include <lib/renderer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace nfs3hp
{
namespace port
{
namespace frames
{
namespace
{

using nfs::u32;

// The cars: the list of their records and its count; a car's place (x, y, z) and its axes (right, up,
// forward), floats.
constexpr u32 kCars = 0x5efac8, kCarCount = 0x5efd9c;
constexpr u32 kCarPlace = 0x98, kCarAxes = 0xc0;
// The cameras: each mode's record for each of the two players (25 modes, two words a mode), the one in
// use and the one overriding it; a camera's place and axes, floats.
constexpr u32 kCameras = 0x552ec8, kCameraModes = 0x19;
constexpr u32 kCameraInUse = 0x5e10b0, kCameraOverride = 0x5e10b8;
constexpr u32 kCameraPlace = 0x14, kCameraAxes = 0x2c;

// A tick of the race, in nanoseconds: 64 a second.
constexpr Uint64 kTickNs = SDL_NS_PER_SECOND / 64;
// Further apart than this from one tick to the next (a car put back on the road, a camera cut), or
// turned further: no frames between, the last tick's place at once.
constexpr float kFarthest = 10.0f;
constexpr float kLeastAlike = 0.7f;

struct Pose
{
    float place[3];
    float axes[9];
};

// A car's or a camera's record and its pose at a tick.
struct Kept
{
    u32 record;
    u32 placeAt, axesAt;
    Pose pose;
};

struct Tick
{
    std::vector<Kept> kept;
    u32 cameraOf[2];  // each player's camera that counts: the one overriding, else the one in use
};

Tick s_previous, s_last;
// How many ticks are kept (two is enough).
int s_ticks = 0;
// When this pass of the race's loop began, and when the newest step was due (SDL_GetTicksNS).
Uint64 s_passNs = 0;
Uint64 s_dueNs = 0;
// From the pass before to this one.
Uint64 s_gapNs = 0;
// Whether a step ran since s_dueNs was last set right.
bool s_ran = false;
// The steps so far, and the ticks of the race in the newest (0: only the cameras moved).
Uint64 s_steps = 0;
int s_ticksOfNewest = 0;
// The frame being drawn: whether it stands between two steps, and how far from the one to the other (0 to 1).
bool s_drawing = false;
float s_along = 0.0f;
// The records' own poses while a frame between is drawn.
std::vector<Kept> s_own;

Pose poseAt(nfs::App* app, u32 placeAt, u32 axesAt)
{
    Pose pose;
    std::memcpy(pose.place, &app->getMemory<float>(placeAt), sizeof pose.place);
    std::memcpy(pose.axes, &app->getMemory<float>(axesAt), sizeof pose.axes);
    return pose;
}

void putPose(nfs::App* app, const Kept& k, const Pose& pose)
{
    std::memcpy(&app->getMemory<float>(k.placeAt), pose.place, sizeof pose.place);
    std::memcpy(&app->getMemory<float>(k.axesAt), pose.axes, sizeof pose.axes);
}

void keep(nfs::App* app, Tick& tick, u32 record, u32 placeAt, u32 axesAt)
{
    if (record == 0)
        return;
    for (const Kept& k : tick.kept)
        if (k.record == record && k.placeAt == record + placeAt)
            return;
    tick.kept.push_back({record, record + placeAt, record + axesAt, poseAt(app, record + placeAt, record + axesAt)});
}

Tick take(nfs::App* app)
{
    Tick tick;
    const u32 cars = app->getMemory<u32>(kCarCount);
    for (u32 i = 0; i < cars && i < 64; ++i)
        keep(app, tick, app->getMemory<u32>(kCars + i * 4), kCarPlace, kCarAxes);
    for (u32 player = 0; player < 2; ++player)
    {
        const u32 overriding = app->getMemory<u32>(kCameraOverride + player * 4);
        const u32 inUse = app->getMemory<u32>(kCameraInUse + player * 4);
        tick.cameraOf[player] = overriding != 0 ? overriding : inUse;
        keep(app, tick, overriding, kCameraPlace, kCameraAxes);
        keep(app, tick, inUse, kCameraPlace, kCameraAxes);
        for (u32 mode = 0; mode < kCameraModes; ++mode)
            keep(app, tick, app->getMemory<u32>(kCameras + mode * 8 + player * 4), kCameraPlace, kCameraAxes);
    }
    return tick;
}

float dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

bool normalised(float* v)
{
    const float length = std::sqrt(dot(v, v));
    if (!(length > 1e-6f))
        return false;
    for (int i = 0; i < 3; ++i)
        v[i] /= length;
    return true;
}

/* `from` to `to` by `f` (0 to 1): the place on the line between, the axes between made square again --
 * forward first, up square to it, right square to both.  False where the two are too far apart to draw
 * between. */
bool between(const Pose& from, const Pose& to, float f, Pose& out)
{
    float apart[3];
    for (int i = 0; i < 3; ++i)
        apart[i] = to.place[i] - from.place[i];
    if (!(dot(apart, apart) <= kFarthest * kFarthest) || !(dot(from.axes + 6, to.axes + 6) >= kLeastAlike))
        return false;
    for (int i = 0; i < 3; ++i)
        out.place[i] = from.place[i] + apart[i] * f;
    for (int i = 0; i < 9; ++i)
        out.axes[i] = from.axes[i] + (to.axes[i] - from.axes[i]) * f;
    float* right = out.axes;
    float* up = out.axes + 3;
    float* forward = out.axes + 6;
    if (!normalised(forward))
        return false;
    const float upAlong = dot(up, forward);
    for (int i = 0; i < 3; ++i)
        up[i] -= upAlong * forward[i];
    if (!normalised(up))
        return false;
    const float rightAlongForward = dot(right, forward), rightAlongUp = dot(right, up);
    for (int i = 0; i < 3; ++i)
        right[i] -= rightAlongForward * forward[i] + rightAlongUp * up[i];
    return normalised(right);
}

const Kept* findIn(const Tick& tick, const Kept& k)
{
    for (const Kept& other : tick.kept)
        if (other.record == k.record && other.placeAt == k.placeAt)
            return &other;
    return nullptr;
}

// Whether the frames are drawn between the ticks: in Unlimited, and in Normal on a display slower than the ticks.
bool betweenTicks()
{
    static const bool s_unlimited = [] {
        const char* cap = SDL_getenv("NFS_FPS_CAP");
        return cap != nullptr && SDL_atoi(cap) == 0;
    }();
    if (s_unlimited)
        return true;
    const float hz = nfs::displayRate();  // 0: not told
    return hz > 1.0f && hz < 64.0f;
}

}  // namespace

void passBegins()
{
    if (!betweenTicks())
    {
        forget();  // the display's rate can change in a race
        return;
    }
    const Uint64 now = SDL_GetTicksNS();
    s_gapNs = now - s_passNs;
    s_passNs = now;
}

void ticked(nfs::App* app, int ticks)
{
    if (!betweenTicks())
        return;
    s_previous = std::move(s_last);
    s_last = take(app);
    s_dueNs = s_ticks == 0 ? s_passNs : s_dueNs + kTickNs;
    s_ran = true;
    s_ticksOfNewest = ticks;
    ++s_steps;
    if (s_ticks < 2)
        ++s_ticks;
}

void forget()
{
    s_ticks = 0;
}

bool drawsBetweenTicks()
{
    return betweenTicks() && s_ticks >= 2;
}

bool drawing()
{
    return s_drawing;
}

float ticksBehind()
{
    return s_drawing ? float(s_ticksOfNewest) * (1.0f - s_along) : 0.0f;
}

double stepsDrawn()
{
    return double(s_steps) - 1.0 + double(s_along);
}

Between::Between(nfs::App* app, bool paused) : m_app(app)
{
    if (paused || !drawsBetweenTicks())
        return;
    if (s_ran)
    {
        /* Once a frame, however many steps the pass ran.  Not yet due, or a tick or more late (a stall): it counts
         * from this pass.  Else a little of the lateness is let go each time, so that steps which come later from
         * now on do not leave the frames at the newest step for good.  Where a pass is as long as a tick (60 Hz, a
         * slow phone) the newest step may well be a whole tick old: a quarter more is let by there. */
        s_ran = false;
        const Uint64 most = s_gapNs >= kTickNs ? kTickNs + kTickNs / 4 : kTickNs;
        if (s_dueNs > s_passNs || s_passNs - s_dueNs >= most)
            s_dueNs = s_passNs;
        else
            s_dueNs += std::min<Uint64>(s_passNs - s_dueNs, kTickNs / 128);
    }
    const Uint64 since = s_passNs - s_dueNs;
    const float f = since >= kTickNs ? 1.0f : float(double(since) / double(kTickNs));
    s_along = f;
    s_drawing = true;
    // A camera that changed from one tick to the other is drawn at the last tick's.
    const bool cameraCut = s_previous.cameraOf[0] != s_last.cameraOf[0] || s_previous.cameraOf[1] != s_last.cameraOf[1];
    s_own.clear();
    for (const Kept& last : s_last.kept)
    {
        const Kept* previous = findIn(s_previous, last);
        if (previous == nullptr || (cameraCut && last.placeAt == last.record + kCameraPlace))
            continue;
        Pose drawn;
        if (!between(previous->pose, last.pose, f, drawn))
            continue;
        s_own.push_back({last.record, last.placeAt, last.axesAt, poseAt(app, last.placeAt, last.axesAt)});
        putPose(app, last, drawn);
    }
    m_active = true;
}

Between::~Between()
{
    if (!m_active)
        return;
    s_drawing = false;
    for (const Kept& own : s_own)
        putPose(m_app, own, own.pose);
    s_own.clear();
}

}  // namespace frames
}  // namespace port
}  // namespace nfs3hp
