# MCP プラグイン。本体とは別にビルドする。
#   cmake -S . -B build -A x64
#   cmake --build build --config Release
cmake_minimum_required(VERSION 3.20)
project(mds_mcp CXX)

add_library(mds_mcp SHARED source/main.cpp)
target_include_directories(mds_mcp PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include/mikudancestudio/plugin)
target_compile_definitions(mds_mcp PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_compile_features(mds_mcp PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(mds_mcp PRIVATE /utf-8 /permissive- /W3)
    set_property(TARGET mds_mcp PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
target_link_libraries(mds_mcp PRIVATE ole32 windowscodecs advapi32 user32 gdi32)

# できた DLL と server.py を、そのまま plugins に置ける形にまとめる。
set(MDS_PLUGINS_DIR "" CACHE PATH "本体の plugins フォルダー（指定するとビルド後にコピーする）")
set(package "${CMAKE_CURRENT_BINARY_DIR}/mds_mcp")
add_custom_command(TARGET mds_mcp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${package}"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:mds_mcp>" "${CMAKE_CURRENT_SOURCE_DIR}/server.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/register.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/README.md" "${package}"
    VERBATIM)
if(MDS_PLUGINS_DIR)
    add_custom_command(TARGET mds_mcp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${package}" "${MDS_PLUGINS_DIR}/mds_mcp" VERBATIM)
endif()
