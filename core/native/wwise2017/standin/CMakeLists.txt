cmake_minimum_required(VERSION 3.10)
project(AkStandin C)

# libAkSoundEngine.so: a Wwise 2017.2 stand-in exporting the Unity integration's CSharp_* C API.
#
# Android (the product):
#   cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
#         -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 -DCMAKE_BUILD_TYPE=Release ..
# As a subproject: add_subdirectory(<this dir>) gives the target `AkSoundEngine`; set AKSTANDIN_TARGET first
# to name it otherwise (UnityNative: `wwise2017`, see README.md). The output is lib<target>.so.
# Other hosts (Linux/macOS) build it with the null output (no device; the host test renders).

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(AKSTANDIN_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(AKSTANDIN_SOURCES
  ${AKSTANDIN_DIR}/src/platform.c
  ${AKSTANDIN_DIR}/src/bank.c
  ${AKSTANDIN_DIR}/src/decode.c
  ${AKSTANDIN_DIR}/src/wvorbis.c
  ${AKSTANDIN_DIR}/src/stb_vorbis_impl.c
  ${AKSTANDIN_DIR}/src/engine.c
  ${AKSTANDIN_DIR}/src/ak_api.c
  ${AKSTANDIN_DIR}/src/ak_callbacks.c
  ${AKSTANDIN_DIR}/gen/ak_generated.c
  ${AKSTANDIN_DIR}/gen/codebooks_aotuv603.c)
if(ANDROID)
  list(APPEND AKSTANDIN_SOURCES ${AKSTANDIN_DIR}/src/output_aaudio.c)
else()
  list(APPEND AKSTANDIN_SOURCES ${AKSTANDIN_DIR}/src/output_null.c)
endif()

if(NOT AKSTANDIN_TARGET)
  set(AKSTANDIN_TARGET AkSoundEngine)
endif()
set(AKSTANDIN_T ${AKSTANDIN_TARGET})
add_library(${AKSTANDIN_T} SHARED ${AKSTANDIN_SOURCES})
set_target_properties(${AKSTANDIN_T} PROPERTIES OUTPUT_NAME ${AKSTANDIN_T} C_VISIBILITY_PRESET hidden)
target_include_directories(${AKSTANDIN_T} PRIVATE ${AKSTANDIN_DIR}/src ${AKSTANDIN_DIR}/gen)

if(MSVC)
  target_compile_definitions(${AKSTANDIN_T} PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(${AKSTANDIN_T} PRIVATE -O2 -fvisibility=hidden -ffunction-sections -fdata-sections
    -Wall -Wno-unused-function -fno-strict-aliasing)
  if(NOT APPLE)
    # exactly the CSharp_* symbols are global (gen/exports.map), everything else stays local
    target_link_options(${AKSTANDIN_T} PRIVATE
      -Wl,--version-script=${AKSTANDIN_DIR}/gen/exports.map
      -Wl,--gc-sections -Wl,-z,defs -Wl,--build-id=sha1)
    set_property(TARGET ${AKSTANDIN_T} APPEND PROPERTY LINK_DEPENDS ${AKSTANDIN_DIR}/gen/exports.map)
  endif()
endif()

if(ANDROID)
  # 16 KB pages (Android 15+ devices)
  target_link_options(${AKSTANDIN_T} PRIVATE -Wl,-z,max-page-size=16384)
  target_link_libraries(${AKSTANDIN_T} PRIVATE aaudio log m)
elseif(UNIX)
  find_package(Threads REQUIRED)
  target_link_libraries(${AKSTANDIN_T} PRIVATE Threads::Threads m)
endif()
