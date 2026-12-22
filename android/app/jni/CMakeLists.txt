cmake_minimum_required(VERSION 3.15)
project(nfs3hp_android)

# SDL3 is built from source (third_party/SDL).  This must configure before the root
# project below: the root CMakeLists.txt only calls find_package(SDL3) when
# the SDL3::SDL3 target does not already exist, and add_subdirectory() here is
# what makes it exist first.
# The commit the port is made with: release-3.4.2.  Another one is only warned of.
set(NFS_SDL_COMMIT 683181b47cfabd293e3ea409f838915b8297a4fd)
execute_process(
    COMMAND git -C "${CMAKE_CURRENT_SOURCE_DIR}/../../../third_party/SDL" rev-parse HEAD
    OUTPUT_VARIABLE sdl_commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT sdl_commit STREQUAL NFS_SDL_COMMIT)
    message(WARNING "third_party/SDL is at '${sdl_commit}', the port is made with ${NFS_SDL_COMMIT} (release-3.4.2)")
endif()
add_subdirectory(
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../third_party/SDL"
    "${CMAKE_CURRENT_BINARY_DIR}/SDL")

# With debug mode off nothing is written to the log, and SDL's Android code
# writes to the system log directly: sdl_quiet.h, included before every SDL
# source, lets those calls through only while NFS_LOG is not "0".
target_compile_options(SDL3-shared PRIVATE "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/sdl_quiet.h")

# One of SDL's sources is replaced: SDL_aaudio.c here, an altered copy of the one
# in SDL 3.4.2 (what is changed and why stands in it).  third_party/SDL itself
# stays as it was cloned; the copy finds its headers there.
get_target_property(sdl_sources SDL3-shared SOURCES)
set(kept "${sdl_sources}")
list(FILTER kept EXCLUDE REGEX "/aaudio/SDL_aaudio\\.c$")
if(kept STREQUAL sdl_sources)
    message(FATAL_ERROR "SDL's own SDL_aaudio.c is not among its sources: android/app/jni/SDL_aaudio.c replaces the one of SDL 3.4.2")
endif()
set_property(TARGET SDL3-shared PROPERTY SOURCES "${kept}")
target_sources(SDL3-shared PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/SDL_aaudio.c")
target_include_directories(SDL3-shared PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../third_party/SDL/src/audio/aaudio")

# The project's own CMakeLists.txt (shared with the Windows/desktop build) is
# three levels up from android/app/jni/.  It builds nfs_core plus a SHARED
# "main" library when it detects ANDROID, which is exactly the libmain.so
# SDLActivity.java expects.
add_subdirectory(
    "${CMAKE_CURRENT_SOURCE_DIR}/../../.."
    "${CMAKE_CURRENT_BINARY_DIR}/nfs3hp")
