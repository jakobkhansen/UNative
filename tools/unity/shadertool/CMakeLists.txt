cmake_minimum_required(VERSION 3.22.1)
project(shadertool C CXX)
option(SHADERTOOL_BUILD_PROBE "Build the standalone HLSL-to-SPIR-V diagnostic" OFF)

if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

include(FetchContent)

macro(shadertool_fetch name url sha256)
    FetchContent_Declare(${name} URL ${url} URL_HASH SHA256=${sha256})
    FetchContent_GetProperties(${name})
    if(NOT ${name}_POPULATED)
        FetchContent_Populate(${name})
    endif()
endmacro()

shadertool_fetch(spirv_headers
    https://github.com/KhronosGroup/SPIRV-Headers/archive/cb42dec3830d3ac67fa449ecdc0c0f73d5e74498.tar.gz
    117010e525fe36b1ce006e0e58a6e0a3b415aabc9179d912b92737f41f3f994f)
shadertool_fetch(spirv_tools
    https://github.com/KhronosGroup/SPIRV-Tools/archive/1d0401cd2b68ae34cda9ff625bedd1be4ed6214a.tar.gz
    9c4c7151a5a07d5e920f5a0a5db2486014fa52af80b29f27d20e4ea63bdf3983)
shadertool_fetch(glslang
    https://github.com/KhronosGroup/glslang/archive/2ff6f609379ce43c4291c732cf6a19dd2461a680.tar.gz
    7e282507c4e1ab0ebd0b363f184c2fc45589f11b1e2958d42133e314fa686359)
shadertool_fetch(hlslcc
    https://github.com/Unity-Technologies/HLSLcc/archive/3ea1fcd6bd0ac445bc078de0bf32f0950188577b.tar.gz
    f07b9c04c1090216b0d434d3b87ad986b2231257ecb76f42de9dd4c12224f2a0)
shadertool_fetch(smolv
    https://github.com/aras-p/smol-v/archive/55000efe742f56d8b51223b9ea7775a8f0501881.tar.gz
    8b9db8b37fe1a2a6db154b0753e3a6c0309778bb89b7d2cab8fa8a764c598b5f)
shadertool_fetch(spirv_cross
    https://github.com/KhronosGroup/SPIRV-Cross/archive/aa217aeb6c9f0ace7a0ab233b28807edf45eb165.tar.gz
    b99db6ee6182dbeb102257e755bf6d4978c23dcfd3329033304779279bc27212)

set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_MSL OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_CPP OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_REFLECT OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_UTIL OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
add_subdirectory(${spirv_cross_SOURCE_DIR} ${spirv_cross_BINARY_DIR} EXCLUDE_FROM_ALL)
configure_file(${spirv_cross_SOURCE_DIR}/LICENSE ${CMAKE_BINARY_DIR}/SPIRV-Cross-LICENSE COPYONLY)

add_subdirectory(${spirv_headers_SOURCE_DIR} ${spirv_headers_BINARY_DIR} EXCLUDE_FROM_ALL)

set(SPIRV_SKIP_TESTS ON CACHE BOOL "" FORCE)
set(SPIRV_SKIP_EXECUTABLES ON CACHE BOOL "" FORCE)
set(SPIRV_WERROR OFF CACHE BOOL "" FORCE)
set(SKIP_SPIRV_TOOLS_INSTALL ON CACHE BOOL "" FORCE)
set(SPIRV_TOOLS_BUILD_STATIC ON CACHE BOOL "" FORCE)
add_subdirectory(${spirv_tools_SOURCE_DIR} ${spirv_tools_BINARY_DIR} EXCLUDE_FROM_ALL)

set(ENABLE_OPT ON CACHE BOOL "" FORCE)
set(ENABLE_HLSL ON CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
add_subdirectory(${glslang_SOURCE_DIR} ${glslang_BINARY_DIR} EXCLUDE_FROM_ALL)

set(HLSLCC_LIBRARY_SHARED OFF CACHE BOOL "" FORCE)
add_subdirectory(${hlslcc_SOURCE_DIR} ${hlslcc_BINARY_DIR} EXCLUDE_FROM_ALL)
target_compile_definitions(hlslcc PRIVATE _CRT_SECURE_NO_WARNINGS)

add_library(shadertool SHARED shadertool.cpp ${smolv_SOURCE_DIR}/source/smolv.cpp)
target_include_directories(shadertool PRIVATE ${smolv_SOURCE_DIR}/source ${glslang_SOURCE_DIR})
target_compile_definitions(shadertool PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(shadertool PRIVATE hlslcc glslang glslang-default-resource-limits SPIRV-Tools-static spirv-cross-glsl)
if(SHADERTOOL_BUILD_PROBE)
    add_executable(shaderprobe shaderprobe.cpp)
    target_include_directories(shaderprobe PRIVATE ${glslang_SOURCE_DIR})
    target_link_libraries(shaderprobe PRIVATE glslang glslang-default-resource-limits SPIRV-Tools-static)
    add_executable(specialization_test specialization_test.cpp ${smolv_SOURCE_DIR}/source/smolv.cpp)
    target_include_directories(specialization_test PRIVATE ${smolv_SOURCE_DIR}/source)
    target_link_libraries(specialization_test PRIVATE shadertool)
endif()
if(ANDROID)
    target_link_options(shadertool PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL)
    set_target_properties(shadertool PROPERTIES CXX_VISIBILITY_PRESET hidden)
endif()