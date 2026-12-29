# Builds on its own (copy this folder and include/mikudancestudio/plugin/mds_plugin.h):
#   cmake -B build -A x64 -DMDS_INCLUDE_DIR=<folder that contains "mikudancestudio/plugin">
#   cmake --build build --config Release
# or as part of MikuDanceStudio, which puts the DLL into "plugins" beside the EXE.
cmake_minimum_required(VERSION 3.20)
project(composition_tools CXX)

if (NOT MDS_INCLUDE_DIR)
    set(MDS_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../include")
endif()

add_library(composition_tools SHARED composition_tools.cpp)
target_include_directories(composition_tools PRIVATE "${MDS_INCLUDE_DIR}")
target_compile_features(composition_tools PRIVATE cxx_std_17)
if (MSVC)
    target_compile_options(composition_tools PRIVATE /utf-8 /W3)
endif()
