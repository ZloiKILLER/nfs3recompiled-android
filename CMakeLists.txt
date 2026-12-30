cmake_minimum_required(VERSION 3.15)
project(nfs3hp LANGUAGES C CXX)

# CMAKE_SOURCE_DIR is the *top-level* project's source dir, not this file's
# own directory.  This file doubles as a standalone project (Windows/Linux
# desktop builds) and as a subproject add_subdirectory()'d from
# android/app/jni/CMakeLists.txt; in the latter case CMAKE_SOURCE_DIR would
# incorrectly point at android/app/jni.  CMAKE_CURRENT_SOURCE_DIR is correct
# in both cases at the point this line runs.
set(NFS_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

# The project uses C++17 features ([[fallthrough]], etc.) but never pinned the
# standard, so MSVC silently fell back to C++14.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# options
option(NFS_TRACE_MSG "Trace the window's events and the game's timers to the log" OFF)
option(NFS2_ASSERT_TRAP "Make NFS2_ASSERT a hard trap (debugger break) instead of logging and continuing" OFF)
option(NFS_MEMORY_CHECK "Watch what moved out of the arena: the settings block reached by address, writes where it and the constants were (a diagnostic build)" OFF)

# add compile definitions based on options
if(NFS2_ASSERT_TRAP)
    add_compile_definitions(NFS2_ASSERT_TRAP)
endif()
if(NFS_MEMORY_CHECK)
    add_compile_definitions(NFS_MEMORY_CHECK)
endif()

# Warning policy is per target, not global:
#   nfs_core  -- hand-written runtime, warnings are errors.
#   nfs3hp -- the game: C++ over the game's data at its own addresses, with
#     thousands of truncation/conversion warnings from that data's integer
#     widths; warnings stay on, they just do not fail.
# -fno-strict-aliasing is global and mandatory: the game's code reaches the game's
# memory through reinterpret_cast of a flat byte array.
if (MSVC)
    add_compile_options(/W4)
    # C4201 unnamed unions and C4458 shadowing: the bit-field unions of
    # include/game_float.h's FloatEnv and the port's structures.
    #   C4127 constant conditional -- inherent to the NFS2_ASSERT macro.
    #   C4702 unreachable code -- for the Glide renderer's texture upload,
    #     gone since; kept, as no desktop build says what else may need it.
    #   C4245 signed/unsigned in return -- the port returns -1 as the
    #     game's sentinel from functions with unsigned return types.
    set(NFS_STRICT_FLAGS /EHsc /WX /wd4201 /wd4458 /wd4127 /wd4702 /wd4245)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    add_compile_options(-Wall -Wextra -fno-strict-aliasing)
    set(NFS_STRICT_FLAGS -Werror)
endif()

# On Android android/app/jni/CMakeLists.txt add_subdirectory()s SDL3 from
# source (cloned into third_party/SDL) before this file, so SDL3::SDL3 already exists by the
# time we get here.  find_package() would try to redefine that target and
# fail with "target already exists" -- only call it when nothing did this yet.
if(NOT TARGET SDL3::SDL3)
    find_package(SDL3 REQUIRED)
endif()

# Android has no desktop OpenGL: link GLESv3 directly instead of going through
# find_package(OpenGL), which has no Android-CMake config to find anyway.
# The game's data keeps floats at any address, as x86 allows.  32-bit ARM faults
# on a float or a pair of words loaded from one that is not aligned (arm64 does
# not), and the natives read through float pointers: every pointer is taken as
# possibly unaligned, on this ABI only.
if(ANDROID AND ANDROID_ABI STREQUAL "armeabi-v7a")
    add_compile_options(-fmax-type-align=1)
endif()

if(ANDROID)
    # EGL: the renderer's context off the window while the app is in the background (renderer.cpp).
    set(NFS_GL_LIBS GLESv3 EGL)
else()
    find_package(OpenGL REQUIRED)
    set(NFS_GL_LIBS OpenGL::GL)
endif()

# prefer modern imported targets if available
if(TARGET SDL3::SDL3)
    set(SDL3_LIB_TARGET SDL3::SDL3)
else()
    include_directories(${SDL3_INCLUDE_DIRS})
    set(SDL3_LIB_TARGET ${SDL3_LIBRARIES})
endif()

# SDL3main provides the WinMain→main entry-point shim required on Windows.
# The modern config exposes it as a separate target; the legacy FindSDL3.cmake
# already folds it into SDL3_LIBRARIES, so we only add it on top for the
# imported-target path.
if(TARGET SDL3::SDL3main)
    set(SDL3_MAIN_TARGET SDL3::SDL3main)
else()
    set(SDL3_MAIN_TARGET "")
endif()

# The game's data (its memory image) and the tables that register the port's functions at the
# game's addresses (src/nfs3hp/disassembly).
file(GLOB NFS3HP_DISASM_SOURCES CONFIGURE_DEPENDS
     "${NFS_ROOT_DIR}/src/nfs3hp/disassembly/*.cpp")
file(GLOB NFS3HP_DISASM_HEADERS CONFIGURE_DEPENDS
     "${NFS_ROOT_DIR}/src/nfs3hp/disassembly/*.h")

# ---------------------------------------------------------------------------
# core static library
# ---------------------------------------------------------------------------

file(GLOB LIB_CPP_SOURCES CONFIGURE_DEPENDS
     "${NFS_ROOT_DIR}/src/lib/*.cpp"
     "${NFS_ROOT_DIR}/src/lib/sdl-backend/*.cpp")

add_library(nfs_core STATIC ${LIB_CPP_SOURCES})
target_include_directories(nfs_core PRIVATE
    ${NFS_ROOT_DIR}/include)
target_link_libraries(nfs_core PRIVATE ${SDL3_MAIN_TARGET} ${SDL3_LIB_TARGET} ${NFS_GL_LIBS})
target_compile_options(nfs_core PRIVATE ${NFS_STRICT_FLAGS})

# ThinLTO on Android: the game and its core library optimised across their files at the link -- inlining
# and dead code across translation units, where the profile is flat and no one function is hot.  The
# floating-point results stay the compiler's own: -ffp-contract=off leaves no multiply-add to fuse in the
# bitcode, and the link's code generator is told the same.
option(NFS_THINLTO "Link the Android game with ThinLTO" ON)
if(ANDROID AND NFS_THINLTO)
    set(NFS_LTO_COMPILE "-flto=thin")
    set(NFS_LTO_LINK "-flto=thin" "-Wl,--thinlto-cache-dir=${CMAKE_BINARY_DIR}/thinlto-cache"
        "-Wl,-mllvm,-fp-contract=off")
    target_compile_options(nfs_core PRIVATE ${NFS_LTO_COMPILE})
else()
    set(NFS_LTO_COMPILE "")
    set(NFS_LTO_LINK "")
endif()
# The game is optimised by a profile of its ABI (tools/profile/<abi>.profdata): how often each branch and call was
# taken in recorded races, so that the compiler inlines and lays out what a race runs.  The one ABI's does not fit
# the other: the NEON code and the pointers differ, and with them the functions' control flow.  It decides
# speed alone, never a result, and what has changed since it was made is compiled as without it.  A build with
# NFS_PROFILE_RECORD counts them instead and writes the counts at a replay's end (replay_trace.cpp); TECHNICAL.md
# has the steps.  -pgso=false: what the recorded races never ran is not made small and slow for that.
# -static-func-full-module-prefix=false: a file's own functions are known by the file's name without its folder, so
# that the profile is right in any clone.
option(NFS_PROFILE_RECORD "Make the Android game record its profile" OFF)
set(NFS_PROFILE "${NFS_ROOT_DIR}/tools/profile/${ANDROID_ABI}.profdata")
set(NFS_PROFILE_COMPILE "")
set(NFS_PROFILE_LINK "")
if(ANDROID)
    set(NFS_PROFILE_NAMES "SHELL:-mllvm -static-func-full-module-prefix=false")
    if(NFS_PROFILE_RECORD)
        set(NFS_PROFILE_COMPILE "-fprofile-generate" "-DNFS_PROFILE_RECORD" "${NFS_PROFILE_NAMES}")
        set(NFS_PROFILE_LINK "-fprofile-generate")
    elseif(EXISTS "${NFS_PROFILE}")
        # The file's sum among the flags: another profile makes everything be compiled again.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NFS_PROFILE}")
        file(MD5 "${NFS_PROFILE}" NFS_PROFILE_SUM)
        set(NFS_PROFILE_COMPILE "-fprofile-use=${NFS_PROFILE}" "-DNFS_PROFILE_SUM=${NFS_PROFILE_SUM}"
            "-Wno-profile-instr-unprofiled" "-Wno-profile-instr-out-of-date" "-Wno-backend-plugin"
            "SHELL:-mllvm -pgso=false" "${NFS_PROFILE_NAMES}")
        set(NFS_PROFILE_LINK "-fprofile-use=${NFS_PROFILE}" "-Wl,-mllvm,-pgso=false")
    endif()
endif()
target_compile_options(nfs_core PRIVATE ${NFS_PROFILE_COMPILE})
# The instructions put in the order a Cortex-A53 takes them best, two at a time and none ahead of its turn: a slow
# phone's or tablet's cores; the quick ones find an order of their own.  It takes no instruction that an arm64 phone
# may lack.  On 32 bits it changes nothing.
set(NFS_TUNE_COMPILE "")
if(ANDROID AND ANDROID_ABI STREQUAL "arm64-v8a")
    set(NFS_TUNE_COMPILE "-mtune=cortex-a53")
endif()
target_compile_options(nfs_core PRIVATE ${NFS_TUNE_COMPILE})
if(NFS_TRACE_MSG)
    target_compile_definitions(nfs_core PRIVATE NFS_TRACE_MSG)
endif()

# helper function for adding the game executables
function(add_game_exe name)
    # script and directories
    set(game_src_dir "${NFS_ROOT_DIR}/src/${name}")

    # collect sources
    file(GLOB GAME_SOURCES CONFIGURE_DEPENDS "${game_src_dir}/*.cpp")

    # The movies: the MAD decoder and player decompiled to C (decomp/mad),
    # called from src/nfs3hp/native_movie.cpp.  Without fused multiply-adds:
    # the inverse DCT rounds through x87 arithmetic it has to match.
    if(name STREQUAL "nfs3hp")
        set(MAD_SOURCES
            "${NFS_ROOT_DIR}/decomp/mad/src/mad_decoder.c"
            "${NFS_ROOT_DIR}/decomp/mad/src/mad_player.c")
        if(NOT MSVC)
            set_source_files_properties(${MAD_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
        endif()
        list(APPEND GAME_SOURCES ${MAD_SOURCES})
    endif()

    # the game's data and its function tables
    if(name STREQUAL "nfs3hp")
        set(DISASM_SOURCES ${NFS3HP_DISASM_SOURCES})
        set(DISASM_HEADERS ${NFS3HP_DISASM_HEADERS})
    else()
        set(DISASM_SOURCES "")
        set(DISASM_HEADERS "")
    endif()

    # adding the headers to the executable source list is what makes CMake
    # aware that the custom command must run before compilation starts.
    if(ANDROID)
        # SDLActivity.java (getMainSharedObject/getLibraries) loads a fixed
        # "libmain.so" and dlsym()s SDL_main out of it; the CMake target name
        # matters only for build-tree bookkeeping, so it is renamed to "main"
        # below.
        add_library(${name} SHARED ${GAME_SOURCES} ${DISASM_SOURCES} ${DISASM_HEADERS})
        set_target_properties(${name} PROPERTIES OUTPUT_NAME "main")
        # Required for Play Store submission on a 16 KB-page kernel regardless
        # of what page size this build's host happens to use; see
        # src/lib/memmap.cpp for the matching runtime-side fix.
        target_link_options(${name} PRIVATE "-Wl,-z,max-page-size=16384")
        # A call from one function of the game to another stays inside the
        # library, and the linker is told so: without this every one of them
        # -- a guest call is a C++ call -- went through the PLT, an extra
        # indirect jump each, since the library exports every symbol and any
        # of them might have been replaced by another library's.  Nothing is
        # ever interposed on it; SDL_main is still exported for SDL to find.
        target_link_options(${name} PRIVATE "-Wl,-Bsymbolic-functions")
        target_compile_options(${name} PRIVATE ${NFS_LTO_COMPILE} ${NFS_PROFILE_COMPILE} ${NFS_TUNE_COMPILE})
        target_link_options(${name} PRIVATE ${NFS_LTO_LINK} ${NFS_PROFILE_LINK})
    else()
        add_executable(${name} ${GAME_SOURCES} ${DISASM_SOURCES} ${DISASM_HEADERS})
    endif()
    set_source_files_properties(${DISASM_HEADERS} PROPERTIES HEADER_FILE_ONLY TRUE)
    # The game's data and function tables have no use for C++ exceptions:
    # nothing in them throws or catches.
    if(NOT MSVC)
        set_property(SOURCE ${DISASM_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -fno-exceptions)
        # A function that can run off its end without returning a value is
        # undefined behaviour the optimiser turns into anything at all: a
        # native stand-in missing its "return true" drew without end (2026-10-03).
        set_property(SOURCE ${GAME_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -Werror=return-type)
    endif()
    target_include_directories(${name} PRIVATE
        ${game_src_dir}
        ${NFS_ROOT_DIR}/src/${name}/disassembly
        ${NFS_ROOT_DIR}/decomp/mad/src
        ${NFS_ROOT_DIR}/include)
    target_link_libraries(${name} PRIVATE ${SDL3_MAIN_TARGET} nfs_core ${SDL3_LIB_TARGET} ${NFS_GL_LIBS})
endfunction()

add_game_exe(nfs3hp)
