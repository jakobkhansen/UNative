# monojni — the .NET host, built as an ordinary JNI library.
#
# This used to build an executable that was named like a library, because
# lib/<abi>/ is the only place in an installed app that is executable without
# targeting API 28. That trick is gone along with the reason for it: the
# runtime needs a JavaVM to do cryptography on Android (see monojni.c), so it
# is loaded into an app process by System.loadLibrary rather than exec'd, and
# a library is what a library should be.

cmake_minimum_required(VERSION 3.22.1)
project(monojni C CXX ASM)

add_library(monojni SHARED monojni.c)

# Loadable on a device with 16 KB pages.
#
# Android 15 allows them, and a shared library whose segments are aligned for
# 4 KB cannot be mapped on one -- it fails to load, which here means the whole
# build step fails on a device that is otherwise perfectly good. Everything
# else in lib/arm64-v8a already comes aligned this way, including all of the
# runtime's own libraries; this is the one built here, so it is the one that
# has to ask.
target_link_options(monojni PRIVATE "-Wl,-z,max-page-size=16384")

# log for __android_log_print, dl for the runtime itself.
target_link_libraries(monojni log dl)

# directpresent -- loaded by the GAME process (the shell's DirectPresent.java),
# not the launcher; it is here because this is where the APK's native code is
# built. See directpresent.c.
add_library(directpresent SHARED directpresent.c)
target_link_options(directpresent PRIVATE "-Wl,-z,max-page-size=16384")
target_link_libraries(directpresent android log dl)

# libshadertool -- the shader compiler bundle-surgery P/Invokes to recompile a
# Metal/D3D11 depot's shaders to Vulkan (`vulkan-shaders`, `retarget-tree
# --convert-shaders`). The launcher points $SHADERTOOL at it. Its sources and
# the pinned archives of glslang, SPIRV-Tools, SPIRV-Cross, HLSLcc and SMOL-V
# are in tools/unity/shadertool, which a PC builds too (`make shadertool`). The first
# configure downloads and compiles those, which takes a few minutes.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../tools/unity/shadertool ${CMAKE_BINARY_DIR}/shadertool)
target_link_options(shadertool PRIVATE "-Wl,-z,max-page-size=16384")

# The offline Steam API stand-in (see steamstub.c), with the shared Steam
# achievements core (core/steam: steam_core and its flat C exports) linked in.
# Deliberately NOT named
# libsteam_api.so: everything here lands in the APK's lib directory, which is
# on every game's library path, and only a game whose recipe has the
# steam-stub step should find a Steam library. That step copies this file into
# games/<id>/pkg/lib/arm64/libsteam_api.so -- the name Steamworks.NET's
# DllImport("steam_api") resolves to. The core is written without the C++
# library, so the stub still depends on nothing but libc, libdl and liblog.
set(STEAM_CORE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../core/steam)
add_library(unsteamstub SHARED steamstub.c ${STEAM_CORE}/steam_core.cpp ${STEAM_CORE}/steam_flat.cpp)
target_include_directories(unsteamstub PRIVATE ${STEAM_CORE})
set_target_properties(unsteamstub PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
target_compile_options(unsteamstub PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)
target_link_options(unsteamstub PRIVATE "-Wl,-z,max-page-size=16384" "-nostdlib++")
target_link_libraries(unsteamstub dl log)

# libfmodbridge -- loads the arm64 slice of a macOS depot's own FMOD
# (fmodstudio Mach-O, from $UNATIVE_GAME_FILES/fmod/fmodstudio) into the
# game's process and plays its output through AAudio. The game reaches it
# through libfmodstudio.so, which the fmod-bridge step compiles on the device
# from fmodstudio/exports.S and export_table.c (staged as
# assets/ondevice/fmod/) and links against this library. Logs as UNativeFmod.
add_library(fmodbridge SHARED
    fmodstudio/fmodstudio.c
    fmodstudio/macho.c
    fmodstudio/darwin.c
    fmodstudio/output.c
    fmodstudio/darwin_variadic.S)
set_target_properties(fmodbridge PROPERTIES C_VISIBILITY_PRESET hidden)
target_link_options(fmodbridge PRIVATE "-Wl,-z,max-page-size=16384")
target_link_libraries(fmodbridge aaudio log m)

# Every game's own native libraries: games/<name>/native/<target>/, each with a
# CMakeLists.txt defining <target>. The APK carries them as lib<target>.so,
# under names no game loads; a game lists the ones it uses in game.json
# ("nativeLibraries", which Gradle's target list reads) and its native-libs
# recipe step installs them into the game under the names it does load.
set(GAMES_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../games)
file(GLOB GAME_NATIVE_LISTS ${GAMES_DIR}/*/native/*/CMakeLists.txt)
foreach(list ${GAME_NATIVE_LISTS})
    get_filename_component(dir ${list} DIRECTORY)
    file(RELATIVE_PATH rel ${GAMES_DIR} ${dir})
    add_subdirectory(${dir} ${CMAKE_BINARY_DIR}/games/${rel})
endforeach()

# Shared ones the same way: core/unity/native/<target>/, for libraries that are not
# about one game (a stand-in for a middleware SDK, say). A game lists them in
# "nativeLibraries" exactly like its own.
set(CORE_NATIVE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../core/unity/native)
file(GLOB CORE_NATIVE_LISTS ${CORE_NATIVE_DIR}/*/CMakeLists.txt)
foreach(list ${CORE_NATIVE_LISTS})
    get_filename_component(dir ${list} DIRECTORY)
    get_filename_component(name ${dir} NAME)
    add_subdirectory(${dir} ${CMAKE_BINARY_DIR}/core/${name})
endforeach()
