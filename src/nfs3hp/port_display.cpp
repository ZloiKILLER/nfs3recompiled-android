#include "menu_handlers.h"
#include "menu_records.h"
#include "native_frontend.h"
#include "port.h"
#include <nfs3hp.h>

#include <lib/renderer.h>
#include <lib/app.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

#ifdef __ANDROID__
#include <jni.h>
#endif

/* Gamma, brightness and contrast as sliders of the game's own Advanced Graphics
 * screen, advgrph; the sliders come from menu_data.cpp.  The pause menu's
 * graphics, psgraph, had them too until the user took them off (2026-11-13).
 *
 * The game's handlers of that screen are left as they are.  What these sliders need runs after each of them, put
 * in their place in the menus' handlers (menu::replace, menu_handlers.h) as the application is built, each
 * running the game's first: as the
 * screen opens the sliders are found and set, on each pass of the menu loop what
 * they show goes to the final blit, so the picture follows the finger, and as it
 * closes Cancel puts back what was there and anything else keeps it.
 *
 * The launcher's preferences stay where these values live: it hands them to the
 * game as it starts (NFS3Activity) and carries them in its settings file, and
 * the game gives them back when they change. */
namespace nfs3hp
{

namespace
{

using App = nfs::App;
using nfs::u32;

/* Percentages, as in the launcher's preferences; in step with ScreenAdjustment.java.
 * Each slider's step in menu_data.cpp lands on 100. */
struct Range
{
    const char* codelink;
    int least, most;
};
constexpr int kAdjustments = 3;
constexpr Range kRanges[kAdjustments] = {
    { "DISPLAY_GAMMA", 100, 250 },
    { "DISPLAY_BRIGHTNESS", 50, 150 },
    { "DISPLAY_CONTRAST", 50, 200 },
};


u32 s_sliders[kAdjustments];   // of the screen open, 0 where there is none
int s_percent[kAdjustments];     // as the sliders show them
int s_kept[kAdjustments];        // as the screen found them

void currentPercents(int (&percent)[kAdjustments])
{
    const nfs::DisplayAdjustment now = nfs::displayAdjustment();
    percent[0] = int(std::lround(now.gamma * 100.f));
    percent[1] = int(std::lround(now.brightness * 200.f)) + 100;
    percent[2] = int(std::lround(now.contrast * 100.f));
}

/* What the launcher's ScreenAdjustment hands the shader for these percentages. */
void applyPercents(const int (&percent)[kAdjustments])
{
    nfs::setDisplayAdjustment({ percent[0] / 100.f, (percent[1] - 100) / 200.f, percent[2] / 100.f });
}

bool holds(App* app, u32 string, const char* text)
{
    return string != 0 && std::strcmp(&app->getMemory<char>(string), text) == 0;
}

u32 itemAt(App* app, u32 screen, std::int32_t index)
{
    const std::int32_t first = port::record<menu::Screen>(app, screen).firstItem;
    return menu::kItems + menu::kItemSize * u32(first + index);
}

/* The screen's item with this codelink, 0 without one.  Read directly and not
 * through the game's lookup (the whole codelink, not one of its names). */
u32 findSlider(App* app, u32 screen, const char* codelink)
{
    for (std::int32_t i = 0;; ++i)
    {
        const u32 item = itemAt(app, screen, i);
        const menu::Item& it = port::record<menu::Item>(app, item);
        if (it.type == menu::kEnd)
            return 0;
        if (holds(app, it.codelink, codelink))
            return item;
    }
}

/* A slider's value, 0 to 1 (its first end's, SliderItem::values[0]: a float's bits). */
float sliderValue(App* app, u32 slider)
{
    float value;
    std::memcpy(&value, &port::record<menu::SliderItem>(app, slider).values[0], sizeof value);
    return value;
}

void setSliderValue(App* app, u32 slider, float value)
{
    std::memcpy(&port::record<menu::SliderItem>(app, slider).values[0], &value, sizeof value);
}

void opened(App* app, u32 menu)
{
    currentPercents(s_kept);
    for (int i = 0; i < kAdjustments; ++i)
    {
        const Range& range = kRanges[i];
        s_percent[i] = s_kept[i];
        s_sliders[i] = findSlider(app, menu, range.codelink);
        if (s_sliders[i] != 0)
            setSliderValue(app, s_sliders[i],
                           float(std::clamp(s_kept[i], range.least, range.most) - range.least)
                               / float(range.most - range.least));
    }
}

void followSliders(App* app)
{
    bool changed = false;
    for (int i = 0; i < kAdjustments; ++i)
    {
        if (s_sliders[i] == 0)
            continue;
        const Range& range = kRanges[i];
        const float value = sliderValue(app, s_sliders[i]);
        const int percent = range.least + int(std::lround(value * float(range.most - range.least)));
        changed = changed || percent != s_percent[i];
        s_percent[i] = percent;
    }
    if (changed)
        applyPercents(s_percent);
}

/* Handed to the launcher's preferences, on the thread it is called from (SDL
 * gives each its JNIEnv); NFS3Activity puts them on the disk by itself. */
void remember(const int (&percent)[kAdjustments])
{
#ifdef __ANDROID__
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity)
        return;
    jclass cls = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(cls, "onDisplayAdjusted", "(III)V");
    if (method)
        env->CallVoidMethod(activity, method, jint(percent[0]), jint(percent[1]), jint(percent[2]));
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
#else
    (void)percent;
#endif
}

/* The button the screen is left by is the selected item, as for the game's own
 * handlers of Cancel. */
bool leftByCancel(App* app, u32 screen, const char* cancel)
{
    const menu::Item& it = port::record<menu::Item>(app, itemAt(app, screen, port::record<menu::Screen>(app, screen).selected));
    return it.type == menu::kButton && holds(app, it.codelink, cancel);
}

void closed(App* app, u32 menu, const char* cancel)
{
    if (s_sliders[0] == 0 && s_sliders[1] == 0 && s_sliders[2] == 0)
        return;
    if (leftByCancel(app, menu, cancel))
        applyPercents(s_kept);
    else if (!std::equal(std::begin(s_percent), std::end(s_percent), std::begin(s_kept)))
        remember(s_percent);
    std::fill(std::begin(s_sliders), std::end(s_sliders), 0);
}

// The game's handlers of advgrph, which these run first.
menu::Fn<menu::Kind::ScreenEnter> s_gameEnter;
menu::Fn<menu::Kind::ScreenFrame> s_gameFrame;
menu::Fn<menu::Kind::ScreenExit> s_gameExit;

u32 advancedEnter(App* app, u32 menu)
{
    const u32 result = s_gameEnter != nullptr ? s_gameEnter(app, menu) : 0;
    opened(app, menu);
    return result;
}

u32 advancedFrame(App* app, u32 menu)
{
    const u32 result = s_gameFrame != nullptr ? s_gameFrame(app, menu) : 0;
    followSliders(app);
    return result;
}

u32 advancedExit(App* app, u32 menu, u32 action)
{
    const u32 result = s_gameExit != nullptr ? s_gameExit(app, menu, action) : 0;
    closed(app, menu, "CANCEL_ADVGRAPHICS_OPTIONS");
    return result;
}

}

void installDisplaySliders(App* app)
{
    (void)app;
    s_gameEnter = menu::replace(menu::id::advgrphEnter, &advancedEnter);
    s_gameFrame = menu::replace(menu::id::advgrphFrame, &advancedFrame);
    s_gameExit = menu::replace(menu::id::advgrphExit, &advancedExit);
}

}
