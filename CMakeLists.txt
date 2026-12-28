cmake_minimum_required(VERSION 3.22)
project(AbyssMultiplayer VERSION 0.2.0 LANGUAGES CXX)

set(MIA_SDK_DIR "" CACHE PATH "Made in Abyss Modding Kit")
set(UE4SS_SDK "" CACHE PATH "RE-UE4SS checkout matching the installed loader")
set(UE4SS_LIBRARY "" CACHE FILEPATH "Import library for the matching UE4SS.dll")
set(FMT_SDK "" CACHE PATH "fmt checkout matching the UE4SS 4 headers")
set(ZYDIS_SDK "" CACHE PATH "Zydis checkout with its Zycore dependency for UE4SS headers")
set(STEAMWORKS_SDK "" CACHE PATH "Steamworks SDK containing public/steam")
set(STEAM_API_DLL "" CACHE FILEPATH "Matching Windows x64 Steamworks redistributable")
set(EMOTE_PAK "" CACHE FILEPATH "Cooked in-place player gestures for the release package")

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Build with Microsoft Visual C++ for Windows x64.")
endif()
if(MSVC_VERSION LESS 1943)
    message(FATAL_ERROR "UE4SS 4 requires MSVC toolset 14.43 (Visual Studio 2022 17.13) or newer.")
endif()

foreach(input IN ITEMS
    "${MIA_SDK_DIR}/MadeInAbyss_SDK.uproject"
    "${MIA_SDK_DIR}/Source/MadeInAbyss/Public/LibLevel.h"
    "${UE4SS_SDK}/UE4SS/include/Mod/CppUserModBase.hpp"
    "${UE4SS_LIBRARY}"
    "${FMT_SDK}/include/fmt/format.h"
    "${FMT_SDK}/include/fmt/chrono.h"
    "${ZYDIS_SDK}/include/Zydis/Zydis.h"
    "${ZYDIS_SDK}/dependencies/zycore/include/Zycore/Zycore.h"
    "${STEAMWORKS_SDK}/public/steam/steam_api.h"
    "${STEAMWORKS_SDK}/redistributable_bin/win64/steam_api64.lib"
    "${STEAM_API_DLL}")
    if(NOT EXISTS "${input}")
        message(FATAL_ERROR "Missing build input: ${input}. See CONTRIBUTING.md.")
    endif()
endforeach()

# The SDK is the reflection contract. The runtime calls the shipping functions.
file(STRINGS "${MIA_SDK_DIR}/Source/MadeInAbyss/Public/LibLevel.h" map_id_declaration
    REGEX "GetMapIdByName")
if(NOT map_id_declaration)
    message(FATAL_ERROR "The supplied Made in Abyss SDK does not declare LibLevel::GetMapIdByName.")
endif()

# The pinned loader includes its debugger from GUITab. Retain the exact class
# declaration and omit the unused debugger header in this target.
set(tab_header "${UE4SS_SDK}/UE4SS/include/GUI/GUITab.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${tab_header}")
file(READ "${tab_header}" tab)
string(REPLACE "#include <GUI/GUI.hpp>" "" tab "${tab}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/include/GUI/GUITab.hpp" "${tab}")

# Retain the pinned Windows compiler setup except for the two optional union
# diagnostics it promotes to errors. fmt constructs and destroys its union member manually.
set(compiler_setup "Unreal/Core/Windows/WindowsPlatformCompilerSetup.hpp")
set(compiler_setup_header "${UE4SS_SDK}/deps/first/Unreal/include/${compiler_setup}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${compiler_setup_header}")
file(READ "${compiler_setup_header}" compiler_setup_contents)
string(REGEX REPLACE "4582 +4583" "         " compiler_setup_contents "${compiler_setup_contents}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/include/${compiler_setup}" "${compiler_setup_contents}")

file(GLOB dependency_dirs LIST_DIRECTORIES true "${UE4SS_SDK}/deps/first/*")
set(runtime_includes "")
foreach(dependency IN LISTS dependency_dirs)
    if(IS_DIRECTORY "${dependency}/include")
        list(APPEND runtime_includes "${dependency}/include")
    endif()
endforeach()

add_library(AbyssMultiplayer SHARED
    src/mod.cpp
    src/update_notice.cpp
    src/game_bridge.cpp
    src/position_store.cpp
    src/session.cpp
    src/steam_transport.cpp)
set_target_properties(AbyssMultiplayer PROPERTIES
    OUTPUT_NAME main
    MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
target_compile_features(AbyssMultiplayer PRIVATE cxx_std_23)
target_compile_options(AbyssMultiplayer PRIVATE /W4 /Zc:__cplusplus /utf-8)
target_compile_definitions(AbyssMultiplayer PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE
    UE_BUILD_SHIPPING=1 UBT_COMPILED_PLATFORM=Win64
    OVERRIDE_PLATFORM_HEADER_NAME=Windows
    PLATFORM_WINDOWS=1 PLATFORM_MICROSOFT=1 PLATFORM_64BITS=1
    ZYDIS_STATIC_BUILD ZYCORE_STATIC_BUILD FMT_HEADER_ONLY)
target_include_directories(AbyssMultiplayer PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/include"
    "${UE4SS_SDK}/UE4SS/include"
    "${UE4SS_SDK}/UE4SS/generated_include"
    "${UE4SS_SDK}/deps/first/Unreal/include/Unreal"
    "${UE4SS_SDK}/deps/first/Unreal/include/Unreal/Core"
    "${UE4SS_SDK}/deps/first/Unreal/generated_include"
    ${runtime_includes}
    "${FMT_SDK}/include"
    "${ZYDIS_SDK}/include"
    "${ZYDIS_SDK}/dependencies/zycore/include"
    "${STEAMWORKS_SDK}/public")
target_link_libraries(AbyssMultiplayer PRIVATE
    "${UE4SS_LIBRARY}"
    "${STEAMWORKS_SDK}/redistributable_bin/win64/steam_api64.lib"
    user32 winhttp)

install(TARGETS AbyssMultiplayer RUNTIME DESTINATION Mods/AbyssMultiplayer/dlls)
install(FILES "${STEAM_API_DLL}" DESTINATION Mods/AbyssMultiplayer/dlls RENAME steam_api64.dll)
# UE4SS checks only presence. The distribution channel travels with the installed files.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/AbyssMultiplayerRuntime/enabled.txt" CONTENT "GitHub")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/AbyssMultiplayerRuntime/enabled.txt" DESTINATION Mods/AbyssMultiplayer)
configure_file(LICENSE release/LICENSE COPYONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/release/LICENSE" DESTINATION Mods/AbyssMultiplayer)
if(EMOTE_PAK)
    install(FILES "${EMOTE_PAK}" DESTINATION Content/Paks/~mods RENAME AbyssMultiplayerEmotes_P.pak)
endif()

set(CPACK_GENERATOR ZIP)
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
set(CPACK_PACKAGE_FILE_NAME "AbyssMultiplayer-v${PROJECT_VERSION}")
include(CPack)
