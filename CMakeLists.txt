cmake_minimum_required(VERSION 3.24)
project(RaceRewind VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(VISE 0.1 CONFIG REQUIRED)

add_library(race_rewind MODULE src/plugin.cpp)
target_link_libraries(race_rewind PRIVATE vise::sdk_cpp)
target_compile_features(race_rewind PRIVATE cxx_std_20)

set_target_properties(race_rewind PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    OUTPUT_NAME "race-rewind"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
    MSVC_RUNTIME_LIBRARY "MultiThreaded"
)

if(MSVC)
    target_compile_options(race_rewind PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(race_rewind PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
