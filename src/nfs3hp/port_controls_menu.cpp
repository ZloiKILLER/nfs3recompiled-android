#include "menu_handlers.h"
#include "menu_records.h"
#include "native_frontend.h"
#include "port.h"
#include <nfs3hp.h>

#include <lib/app.h>
#include <lib/gamepad.h>
#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>
#include <string>

#ifdef __ANDROID__
#include <jni.h>
#endif

/* The port's buttons on the game's controls screens; they come from
 * menu_data.cpp, without them nothing here does anything.
 *
 * - Touchscreen and Gamepads, on the Controllers screens, the front end's
 *   (control1) and the pause menu's (pscntl1): they open the launcher's touch
 *   settings and its Gamepads screen over the game (NFS3Activity's
 *   openTouchSettings, openGamepadSettings), and the game reads the settings
 *   back as it comes to the front again.
 * - Vibration, on the Force Feedback screens (force, psforce): where the
 *   effects are felt, the launcher's own setting (GamePreferences.FORCE_FEEDBACK)
 *   and its three choices in its order -- off, the phone, the gamepad -- read
 *   from it as the screen opens and written back to it on each press, and
 *   felt at once: the phone asks the setting at every effect, the pads are
 *   told (Gamepad::setRumbleOn).
 *
 * The game's openings of the screens stay as they are; these run after them,
 * put in their place (menu::replace), and give the buttons their handlers. */
namespace nfs3hp
{

// menu_data.cpp: the Vibration button's text in the menu file, the room there is.
extern const char kVibrationPlaceholder[];

namespace
{

using App = nfs::App;
using nfs::u32;

menu::ButtonClickId s_touchClicked{0}, s_gamepadsClicked{0}, s_vibrationClicked{0};
menu::Fn<menu::Kind::ScreenEnter> s_controlsEnter, s_pauseControlsEnter, s_forceEnter;

/* The launcher's choices (GamePreferences.FORCE_FEEDBACK_OUTPUTS), in its
 * order, and what the button says for each: the launcher's own names. */
struct Output
{
    const char* value;
    const char* label;
};
constexpr Output kOutputs[3] = {
    { "off", "Vibration: Off" },
    { "phone", "Vibration: Phone" },
    { "gamepad", "Vibration: Gamepad" },
};
constexpr int kGamepad = 2;

int s_output = kGamepad;  // the launcher's default
u32 s_vibrationText;      // where the button's text is written

/* The screen's item with this codelink (the whole of it), 0 without one. */
u32 findItem(App* app, u32 screen, const char* codelink)
{
    const std::int32_t first = port::record<menu::Screen>(app, screen).firstItem;
    for (std::int32_t i = 0;; ++i)
    {
        const u32 item = menu::kItems + menu::kItemSize * u32(first + i);
        const menu::Item& it = port::record<menu::Item>(app, item);
        if (it.type == menu::kEnd)
            return 0;
        if (it.codelink != 0 && std::strcmp(&app->getMemory<char>(it.codelink), codelink) == 0)
            return item;
    }
}

#ifdef __ANDROID__
/* NFS3Activity's method `name` of signature `signature` called with `argument`
 * (a string, or none); what it returns if a string, else empty. */
std::string callActivity(const char* name, const char* signature, const char* argument)
{
    std::string result;
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity)
        return result;
    jclass cls = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(cls, name, signature);
    if (method && argument)
    {
        jstring text = env->NewStringUTF(argument);
        env->CallVoidMethod(activity, method, text);
        env->DeleteLocalRef(text);
    }
    else if (method && std::strstr(signature, ")Ljava/lang/String;"))
    {
        jstring text = static_cast<jstring>(env->CallObjectMethod(activity, method));
        if (!env->ExceptionCheck() && text)
        {
            const char* chars = env->GetStringUTFChars(text, nullptr);
            if (chars)
                result = chars;
            env->ReleaseStringUTFChars(text, chars);
        }
        if (text)
            env->DeleteLocalRef(text);
    }
    else if (method)
    {
        env->CallVoidMethod(activity, method);
    }
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return result;
}
#endif

/* The Touchscreen button's handler: the touch settings opened.  2: the key is spent. */
u32 touchClicked(App*, u32)
{
#ifdef __ANDROID__
    callActivity("openTouchSettings", "()V", nullptr);
#endif
    return fe::kDialogHandled;
}

/* The Gamepads button's, likewise. */
u32 gamepadsClicked(App*, u32)
{
#ifdef __ANDROID__
    callActivity("openGamepadSettings", "()V", nullptr);
#endif
    return fe::kDialogHandled;
}

void giveHandler(App* app, u32 screen, const char* codelink, menu::ButtonClickId handler)
{
    const u32 button = findItem(app, screen, codelink);
    if (button != 0)
        port::record<menu::ButtonItem>(app, button).onClick = handler;
}

void giveHandlers(App* app, u32 screen)
{
    giveHandler(app, screen, "CTRL1_TOUCH", s_touchClicked);
    giveHandler(app, screen, "CTRL1_GAMEPADS", s_gamepadsClicked);
}

void showOutput(App* app)
{
    if (s_vibrationText == 0)
        return;
    const std::size_t room = std::strlen(kVibrationPlaceholder);
    char* place = &app->getMemory<char>(s_vibrationText);
    std::snprintf(place, room + 1, "%s", kOutputs[s_output].label);
}

/* The Vibration button's handler: the next of the three, kept in the
 * launcher's setting and felt at once.  2: the key is spent. */
u32 vibrationClicked(App* app, u32)
{
    s_output = (s_output + 1) % 3;
#ifdef __ANDROID__
    callActivity("onForceFeedbackChosen", "(Ljava/lang/String;)V", kOutputs[s_output].value);
#endif
    nfs::Gamepad::setRumbleOn(s_output == kGamepad);
    showOutput(app);
    return fe::kDialogHandled;
}

u32 forceEnter(App* app, u32 screen)
{
    const u32 result = s_forceEnter != nullptr ? s_forceEnter(app, screen) : 0;
    const u32 button = findItem(app, screen, "FF_OUTPUT");
    if (button == 0)
        return result;
    menu::ButtonItem& item = port::record<menu::ButtonItem>(app, button);
    item.onClick = s_vibrationClicked;
    s_vibrationText = item.text;
#ifdef __ANDROID__
    // The setting as the launcher has it now: GamePreferences.forceFeedback.
    const std::string chosen = callActivity("forceFeedbackOutput", "()Ljava/lang/String;", nullptr);
    for (int i = 0; i < 3; ++i)
        if (chosen == kOutputs[i].value)
            s_output = i;
#endif
    // What the button says is what is felt, also after the launcher changed it under a running game.
    nfs::Gamepad::setRumbleOn(s_output == kGamepad);
    showOutput(app);
    return result;
}

u32 controlsEnter(App* app, u32 screen)
{
    const u32 result = s_controlsEnter != nullptr ? s_controlsEnter(app, screen) : 0;
    giveHandlers(app, screen);
    return result;
}

u32 pauseControlsEnter(App* app, u32 screen)
{
    const u32 result = s_pauseControlsEnter != nullptr ? s_pauseControlsEnter(app, screen) : 0;
    giveHandlers(app, screen);
    return result;
}

}

void installControlsButtons(App* app)
{
    (void)app;
    s_controlsEnter = menu::replace(menu::id::control1Enter, &controlsEnter);
    s_pauseControlsEnter = menu::replace(menu::id::pscntl1Enter, &pauseControlsEnter);
    s_forceEnter = menu::replace(menu::id::forceEnter, &forceEnter);
    s_touchClicked = menu::add<menu::Kind::ButtonClick>("port::controls::touchClicked", &touchClicked);
    s_gamepadsClicked = menu::add<menu::Kind::ButtonClick>("port::controls::gamepadsClicked", &gamepadsClicked);
    s_vibrationClicked = menu::add<menu::Kind::ButtonClick>("port::controls::vibrationClicked", &vibrationClicked);
}

}
