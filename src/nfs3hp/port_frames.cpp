#include "port_frames.h"
#include "game_settings.h"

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
// A camera's mode; the car it looks at; whether its head turns with the steering (carstate's turnHead); whether it turns
// to its car only as it is drawn (carstate's lookAt).
constexpr u32 kCameraMode = 0, kCameraTarget = 8, kCameraHead = 0x104, kCameraLooks = 0x108;
// Mode 0x13 is no camera of its own but the way from one to another: its time (0 to 1), the mode it goes to.
constexpr u32 kModeBlend = 0x13, kBlendTime = 0x110, kBlendTarget = 0x11c;
// A blend's time at the end of its first tick, at the most (a tick is a hundredth), with room for its rounding.
constexpr float kBlendBegun = 0.015f;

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
    int player;  // whose camera it is; -1 for a car
};

struct Tick
{
    u32 blendAt[2] = {};  // where the game keeps the time of each player's blend (below), if there is one
    std::vector<Kept> kept;
    // Each player's camera that counts: the one overriding, else the one in use, for a blend the one it goes to; and
    // the blend's time, -1 without one; and the car it looks at.
    u32 cameraOf[2] = {};
    u32 recordOf[2] = {};  // (the same, but for a blend its own record)
    float blend[2] = {-1.0f, -1.0f};
    u32 carOf[2] = {};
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

void keep(nfs::App* app, Tick& tick, u32 record, u32 placeAt, u32 axesAt, int player = -1)
{
    if (record == 0)
        return;
    for (const Kept& k : tick.kept)
        if (k.record == record && k.placeAt == record + placeAt)
            return;
    tick.kept.push_back({record, record + placeAt, record + axesAt,
                         poseAt(app, record + placeAt, record + axesAt), player});
}

bool normalised(float* v);

/* A player's camera kept.  One that turns to its car only as it is drawn has old axes in its record: its way to the
 * car is kept as its forward, or each cut would be taken for two, and a look back from near the car for none. */
void keepCamera(nfs::App* app, Tick& tick, u32 camera, int player)
{
    const std::size_t before = tick.kept.size();
    keep(app, tick, camera, kCameraPlace, kCameraAxes, player);
    if (tick.kept.size() == before || app->getMemory<u32>(camera + kCameraLooks) == 0)
        return;
    const u32 car = app->getMemory<u32>(camera + kCameraTarget);
    if (car == 0)
        return;
    Pose& pose = tick.kept.back().pose;
    for (u32 i = 0; i < 3; ++i)
        pose.axes[6 + i] = app->getMemory<float>(car + kCarPlace + i * 4) - pose.place[i];
    normalised(pose.axes + 6);
}

Tick take(nfs::App* app)
{
    Tick tick;
    const u32 cars = app->getMemory<u32>(kCarCount);
    for (u32 i = 0; i < cars && i < 64; ++i)
        keep(app, tick, app->getMemory<u32>(kCars + i * 4), kCarPlace, kCarAxes);
    const u32 players = gameSettings(app).playMode == 1 ? 2 : 1;
    for (u32 player = 0; player < players; ++player)
    {
        const u32 overriding = app->getMemory<u32>(kCameraOverride + player * 4);
        const u32 inUse = app->getMemory<u32>(kCameraInUse + player * 4);
        const auto cameraOfMode = [&](u32 mode) { return app->getMemory<u32>(kCameras + mode * 8 + player * 4); };
        u32& camera = tick.cameraOf[player] = tick.recordOf[player] = overriding != 0 ? overriding : inUse;
        if (camera != 0 && app->getMemory<u32>(camera + kCameraMode) == kModeBlend)
        {
            tick.blendAt[player] = camera + kBlendTime;
            tick.blend[player] = app->getMemory<float>(camera + kBlendTime);
            camera = cameraOfMode(app->getMemory<u32>(camera + kBlendTarget));
        }
        tick.carOf[player] = camera != 0 ? u32(app->getMemory<u32>(camera + kCameraTarget)) : 0;
        keepCamera(app, tick, overriding, int(player));
        keepCamera(app, tick, inUse, int(player));
        for (u32 mode = 0; mode < kCameraModes; ++mode)
            keepCamera(app, tick, cameraOfMode(mode), int(player));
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

/* Whether the player's camera is another than the tick before, or on another car, or stands or looks where it cannot have
 * moved to.  A blend is no jump, neither as it begins, where the camera before stood, nor as it comes to its end: only
 * one cut short is, and one come back to half way, when a camera that overrode it (an arrest's) is gone. */
bool cameraJumped(int player)
{
    const u32 camera = s_last.cameraOf[player];
    const float blendBefore = s_previous.blend[player], blendNow = s_last.blend[player];
    if (camera != s_previous.cameraOf[player])
        return blendBefore >= 0.0f || blendNow < 0.0f || blendNow > kBlendBegun;
    if (s_last.carOf[player] != s_previous.carOf[player])
        return true;
    if (blendBefore >= 0.0f && blendBefore <= 1.0f && blendNow < 0.0f)
        return true;
    for (const Kept& last : s_last.kept)
    {
        if (last.record != camera || last.player != player)
            continue;
        const Kept* previous = findIn(s_previous, last);
        Pose drawn;  // (a camera never set, all zeros, is no pose at all)
        return previous != nullptr && between(last.pose, last.pose, 1.0f, drawn)
               && !between(previous->pose, last.pose, 1.0f, drawn);
    }
    return false;
}

/* Whether a player's camera is another than the newest tick left, or its blend begun again: a camera key in a pass that runs
 * no tick, as a network race's may, waiting for the other phone.  A camera just taken stands where it was last used until a
 * tick moves it, hundreds of metres away maybe. */
bool cameraTakenSince(nfs::App* app)
{
    const u32 players = gameSettings(app).playMode == 1 ? 2 : 1;
    for (u32 player = 0; player < players; ++player)
    {
        const u32 overriding = app->getMemory<u32>(kCameraOverride + player * 4);
        const u32 camera = overriding != 0 ? overriding : u32(app->getMemory<u32>(kCameraInUse + player * 4));
        if (camera != s_last.recordOf[player])
            return true;
        if (s_last.blend[player] >= 0.0f && app->getMemory<float>(s_last.blendAt[player]) != s_last.blend[player])
            return true;
    }
    return false;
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

bool drawsBetweenTicks(nfs::App* app)
{
    return betweenTicks() && s_ticks >= 2 && !cameraTakenSince(app);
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
    if (paused || !drawsBetweenTicks(app))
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
    /* A player's camera that changed or jumped from one tick to the other is drawn at the last tick's: the whole frame
     * is, or the cars would stand up to a tick behind their place in the new view and jump into it with the next tick.
     * In split screen the other player's half goes on between the ticks, and only that camera does not. */
    const bool jumped = gameSettings(app).playMode != 1 && cameraJumped(0);
    const float f = jumped || since >= kTickNs ? 1.0f : float(double(since) / double(kTickNs));
    s_along = f;
    s_drawing = true;
    const auto cut = [](int player) {
        return player >= 0
               && (s_previous.cameraOf[player] != s_last.cameraOf[player]
                   || s_previous.carOf[player] != s_last.carOf[player]);
    };
    s_own.clear();
    for (const Kept& last : s_last.kept)
    {
        const Kept* previous = findIn(s_previous, last);
        Pose drawn;
        const bool goes = previous != nullptr && !cut(last.player) && between(previous->pose, last.pose, f, drawn);
        // One that turns the head turns its own axes as it is drawn: put back too, or a tick's second frame turned again.
        if (!goes && (last.player < 0 || app->getMemory<u32>(last.record + kCameraHead) == 0))
            continue;
        s_own.push_back({last.record, last.placeAt, last.axesAt, poseAt(app, last.placeAt, last.axesAt), last.player});
        if (goes)
            putPose(app, last, drawn);
    }
    // A blend's time too, or the view stood still between the ticks against the car and went twice as far with each.
    for (int player = 0; player < 2; ++player)
        if (!cut(player) && s_previous.blend[player] >= 0.0f && s_last.blend[player] >= s_previous.blend[player])
            app->getMemory<float>(s_last.blendAt[player]) =
                s_previous.blend[player] + (s_last.blend[player] - s_previous.blend[player]) * f;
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
    for (int player = 0; player < 2; ++player)
        if (s_last.blend[player] >= 0.0f)
            m_app->getMemory<float>(s_last.blendAt[player]) = s_last.blend[player];
}

}  // namespace frames
}  // namespace port
}  // namespace nfs3hp
