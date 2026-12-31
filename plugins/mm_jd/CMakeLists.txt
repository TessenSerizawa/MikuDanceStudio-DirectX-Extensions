# ダークモード化プラグイン (mm_jd) の MikuDanceStudio DirectX Extensions 版。
# 本体とは別にビルドする。
#   cmake -S . -B build -A x64
#   cmake --build build --config Release
cmake_minimum_required(VERSION 3.20)
project(mm_jd CXX RC)

if(NOT MSVC)
    message(FATAL_ERROR "Visual Studio (MSVC) でビルドしてください。")
endif()

set(DETOURS third_party/detours)
add_library(detours STATIC ${DETOURS}/detours.cpp ${DETOURS}/modules.cpp ${DETOURS}/disasm.cpp
    ${DETOURS}/image.cpp ${DETOURS}/creatwth.cpp)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_sources(detours PRIVATE ${DETOURS}/disolx64.cpp)
else()
    target_sources(detours PRIVATE ${DETOURS}/disolx86.cpp)
endif()
target_compile_definitions(detours PRIVATE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)

# API を差し替える側のコードなので、プログラム全体の最適化は使わない。
add_library(mm_jd SHARED source/main.cpp source/mm_jd.rc)
target_include_directories(mm_jd PRIVATE . source third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include/mikudancestudio/plugin)
target_compile_definitions(mm_jd PRIVATE UNICODE _UNICODE _WINDOWS _USRDLL _WIN32_WINNT=0x0A00)
target_compile_features(mm_jd PRIVATE cxx_std_20)
target_compile_options(mm_jd PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8 /permissive- /bigobj /W3>)
target_link_libraries(mm_jd PRIVATE detours)

# できた DLL と assets を、そのまま plugins に置ける形にまとめる。
set(MDS_PLUGINS_DIR "" CACHE PATH "本体の plugins フォルダー（指定するとビルド後にコピーする）")
set(package "${CMAKE_CURRENT_BINARY_DIR}/mm_jd")
add_custom_command(TARGET mm_jd POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${package}"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:mm_jd>" "${package}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets" "${package}/assets"
    COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
        "${CMAKE_CURRENT_SOURCE_DIR}/CREDITS.md" "${CMAKE_CURRENT_SOURCE_DIR}/README.md" "${package}"
    VERBATIM)
if(MDS_PLUGINS_DIR)
    add_custom_command(TARGET mm_jd POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${package}" "${MDS_PLUGINS_DIR}/mm_jd" VERBATIM)
endif()
