cmake_minimum_required(VERSION 3.20)
project(AbyssFramePacingProbe LANGUAGES CXX)

# Use the same UE4SS headers and compiler flags as the published mod.
add_subdirectory(../.. product EXCLUDE_FROM_ALL)
get_target_property(runtime_includes AbyssMultiplayer INCLUDE_DIRECTORIES)
get_target_property(runtime_definitions AbyssMultiplayer COMPILE_DEFINITIONS)
add_library(frame_pacing_probe SHARED probe.cpp)
target_compile_features(frame_pacing_probe PRIVATE cxx_std_20)
target_compile_definitions(frame_pacing_probe PRIVATE ${runtime_definitions})
target_include_directories(frame_pacing_probe PRIVATE ${runtime_includes})
target_link_libraries(frame_pacing_probe PRIVATE "${UE4SS_LIBRARY}" user32)
set_target_properties(frame_pacing_probe PROPERTIES OUTPUT_NAME main MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
