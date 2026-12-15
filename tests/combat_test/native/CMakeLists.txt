cmake_minimum_required(VERSION 3.22)
project(AbyssTitleProbe LANGUAGES CXX)
if(NOT MSVC OR MSVC_VERSION LESS 1943 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Use Visual Studio 2022 17.13+ x64.")
endif()

set(reference "" CACHE PATH "Existing configured main project build")
set(scratch "" CACHE PATH "Root of disposable combat runs")
if(NOT EXISTS "${reference}/CMakeCache.txt" OR NOT IS_ABSOLUTE "${scratch}")
    message(FATAL_ERROR "Set reference and an absolute scratch directory. See ../README.md.")
endif()
load_cache("${reference}" READ_WITH_PREFIX base_ UE4SS_SDK UE4SS_LIBRARY FMT_SDK ZYDIS_SDK)
get_filename_component(src "${CMAKE_CURRENT_SOURCE_DIR}/../../../src" ABSOLUTE)
include(probe_view.cmake)
file(GLOB dependencies LIST_DIRECTORIES true "${base_UE4SS_SDK}/deps/first/*")
foreach(dependency IN LISTS dependencies)
    if(IS_DIRECTORY "${dependency}/include")
        list(APPEND runtime_includes "${dependency}/include")
    endif()
endforeach()

add_library(AbyssTitleProbe SHARED probe.cpp "${src}/session.cpp" "${src}/position_store.cpp" )
set_target_properties(AbyssTitleProbe PROPERTIES OUTPUT_NAME main MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
target_compile_features(AbyssTitleProbe PRIVATE cxx_std_23)
target_compile_options(AbyssTitleProbe PRIVATE /W4 /Zc:__cplusplus /utf-8)
target_compile_definitions(AbyssTitleProbe PRIVATE
    COMBAT_SCRATCH=L"${scratch}"
    WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE
    UE_BUILD_SHIPPING=1 UBT_COMPILED_PLATFORM=Win64 OVERRIDE_PLATFORM_HEADER_NAME=Windows
    PLATFORM_WINDOWS=1 PLATFORM_MICROSOFT=1 PLATFORM_64BITS=1
    ZYDIS_STATIC_BUILD ZYCORE_STATIC_BUILD FMT_HEADER_ONLY)
target_include_directories(AbyssTitleProbe PRIVATE "${src}" "${reference}/include"
    "${base_UE4SS_SDK}/UE4SS/include" "${base_UE4SS_SDK}/UE4SS/generated_include"
    "${base_UE4SS_SDK}/deps/first/Unreal/include/Unreal"
    "${base_UE4SS_SDK}/deps/first/Unreal/include/Unreal/Core"
    "${base_UE4SS_SDK}/deps/first/Unreal/generated_include" ${runtime_includes}
    "${base_FMT_SDK}/include" "${base_ZYDIS_SDK}/include" "${base_ZYDIS_SDK}/dependencies/zycore/include")
target_link_libraries(AbyssTitleProbe PRIVATE "${base_UE4SS_LIBRARY}" user32 shell32)
