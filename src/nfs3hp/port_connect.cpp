#include "menu_handlers.h"
#include "menu_records.h"
#include "native_frontend.h"
#include "port.h"
#include <nfs3hp.h>

#include "os_net.h"
#include <lib/app.h>
#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>

#ifdef __ANDROID__
#include <jni.h>
#endif

/* The connection screen's own additions: the Network Mode, switched by its button
 * between the Modern Patch's and the original's -- the TCP/IP port, and what
 * precision a TCP/IP race is worked out at (native_frontend_gamesession.cpp) --
 * and the address the others find this phone at, or why there is none: no network,
 * only mobile data, or Android keeps the game from the Wi-Fi.  Android 17 does until
 * the player allows it, asked for as the screen opens (NFS3Activity.onConnectPlayers).
 * The items come from menu_data.cpp, without them nothing here does anything.
 *
 * The game's handler of the screen stays as it is; this runs after it, put in its
 * place in the menus' handlers (menu::replace, menu_handlers.h) as the application
 * is built (port_display.cpp does the same), and adds its own for the port's
 * button and the screen's every pass (menu::add).  A text item draws the string its text field
 * points at, so the two values are written over the placeholders the menu file
 * gave them, which is the room they have. */
namespace nfs3hp
{

// nfs3hp_main.cpp.
nfs::u32 networkPort();
void setNetworkPort(nfs::u32 port);
bool networkModern();

namespace
{

using App = nfs::App;
using nfs::u32;

constexpr u32 kPortModern = 9803, kPortOriginal = 1030;

constexpr std::size_t kModeRoom = 20, kAddressRoom = 15;
constexpr Uint64 kAddressEveryMs = 2000;

u32 s_modeText, s_addressText;  // where the two values are written
u32 s_gameFrame;                // the screen's own handler for each pass (an ID), if any
Uint64 s_nextAddress;

// The port's own handlers' IDs, and the game's opening of the screen, which this one runs first.
menu::ButtonClickId s_modeClicked{0};
menu::ScreenFrameId s_screenFrame{0};
menu::Fn<menu::Kind::ScreenEnter> s_gameEnter;

void writeText(App* app, u32 to, const char* text, std::size_t room)
{
    if (to == 0)
        return;
    char* place = &app->getMemory<char>(to);
    std::strncpy(place, text, room);
    place[room] = 0;
}

void showMode(App* app)
{
    writeText(app, s_modeText, networkModern() ? "Modern Patch" : "Original", kModeRoom);
}

/* The game's activity asked: `question` a method without arguments, its answer, or `without` where there is
 * no such activity. */
bool activityAnswers(const char* question, bool without)
{
#ifdef __ANDROID__
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity)
        return without;
    bool answer = without;
    jclass cls = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(cls, question, "()Z");
    if (method)
        answer = env->CallBooleanMethod(activity, method) != JNI_FALSE;
    if (env->ExceptionCheck())
    {
        env->ExceptionClear();
        answer = without;
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return answer;
#else
    (void)question;
    return without;
#endif
}

/* The screen is up: Android 17's leave for the local network asked for, if it is not given. */
void askLocalNetwork()
{
#ifdef __ANDROID__
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity)
        return;
    jclass cls = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(cls, "onConnectPlayers", "()V");
    if (method)
        env->CallVoidMethod(activity, method);
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
#endif
}

void showAddress(App* app)
{
    std::uint32_t address = 0;
    const os::net::Network network = os::net::addressToShow(address);
    char text[kAddressRoom + 1];
    if (network == os::net::Network::None)
        std::snprintf(text, sizeof text, "No network");
    else if (network == os::net::Network::Mobile)
        std::snprintf(text, sizeof text, "No Wi-Fi");
    else if (!activityAnswers("localNetworkAllowed", true))
        std::snprintf(text, sizeof text, "No Wi-Fi access");
    else
        std::snprintf(text, sizeof text, "%u.%u.%u.%u", address & 0xff, (address >> 8) & 0xff, (address >> 16) & 0xff,
                      address >> 24);
    writeText(app, s_addressText, text, kAddressRoom);
    s_nextAddress = SDL_GetTicks() + kAddressEveryMs;
}

/* Kept in the launcher's preferences, as the game starts from them. */
void rememberPort(u32 port)
{
#ifdef __ANDROID__
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity)
        return;
    jclass cls = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(cls, "onNetworkPortChosen", "(I)V");
    if (method)
        env->CallVoidMethod(activity, method, jint(port));
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
#else
    (void)port;
#endif
}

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

/* The Network Mode button's handler: the mode switched.  2: the key is spent. */
u32 modeClicked(App* app, u32)
{
    const u32 port = networkModern() ? kPortOriginal : kPortModern;
    setNetworkPort(port);
    rememberPort(port);
    showMode(app);
    return fe::kDialogHandled;
}

/* Each pass of the menu loop: the address looked at again now and then, the
 * phone may join a network while the screen is up.  0 stays on the screen. */
u32 screenFrame(App* app, u32 menu)
{
    if (SDL_GetTicks() >= s_nextAddress)
        showAddress(app);
    if (s_gameFrame != 0)
    {
        // The game's own handler, which this one took the place of.  None is known: the connect screen's
        // row of the handler table (0x555c48) has none for each pass.
        return menu::onFrame(app, s_gameFrame, menu);
    }
    return 0;
}

u32 screenEnter(App* app, u32 screen)
{
    const u32 result = s_gameEnter != nullptr ? s_gameEnter(app, screen) : 0;
    const u32 button = findItem(app, screen, "NET_MODE");
    const u32 modeValue = findItem(app, screen, "NET_MODE_VALUE");
    const u32 address = findItem(app, screen, "NET_ADDRESS_VALUE");
    if (button == 0 || modeValue == 0 || address == 0)
        return result;
    port::record<menu::ButtonItem>(app, button).onClick = s_modeClicked;
    s_modeText = port::record<menu::TextItem>(app, modeValue).text;
    s_addressText = port::record<menu::TextItem>(app, address).text;
    showMode(app);
    showAddress(app);
    askLocalNetwork();
    menu::Screen& s = port::record<menu::Screen>(app, screen);
    if (s.onFrame != s_screenFrame)
    {
        s_gameFrame = s.onFrame;
        s.onFrame = s_screenFrame;
    }
    return result;
}

}

void installConnectScreen(App* app)
{
    (void)app;
    s_gameEnter = menu::replace(menu::id::connectEnter, &screenEnter);
    s_modeClicked = menu::add<menu::Kind::ButtonClick>("port::connect::modeClicked", &modeClicked);
    s_screenFrame = menu::add<menu::Kind::ScreenFrame>("port::connect::screenFrame", &screenFrame);
}

}

#ifdef __ANDROID__
/* The Wi-Fi's network handle while the Wi-Fi is not the default network, else 0, for a TCP/IP join to go over it.
 * Called on Android's threads. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeSetWifiNetwork(JNIEnv*, jclass, jlong handle)
{
    nfs3hp::os::net::setWifiNetwork(std::uint64_t(handle));
}
#endif
