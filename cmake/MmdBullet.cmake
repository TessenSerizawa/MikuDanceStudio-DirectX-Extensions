# Bullet 2.75 with MMD v9.32 x64's order of arithmetic, built from the unmodified
# sources plus the replacements in recipes/bullet275/mmd-parity (see its README).
set(_upstream "${CMAKE_CURRENT_SOURCE_DIR}/recipes/bullet275/bullet-src/src")
set(_parity "${CMAKE_CURRENT_SOURCE_DIR}/recipes/bullet275/mmd-parity")
set(_merged "${CMAKE_CURRENT_BINARY_DIR}/bullet-mmd/src")

file(GLOB_RECURSE _files RELATIVE "${_upstream}" CONFIGURE_DEPENDS
    "${_upstream}/LinearMath/*.h" "${_upstream}/LinearMath/*.cpp"
    "${_upstream}/BulletCollision/*.h" "${_upstream}/BulletCollision/*.cpp"
    "${_upstream}/BulletDynamics/*.h" "${_upstream}/BulletDynamics/*.cpp")
file(GLOB _top RELATIVE "${_upstream}" "${_upstream}/*.h")
file(GLOB_RECURSE _replaced RELATIVE "${_parity}" CONFIGURE_DEPENDS
    "${_parity}/*.h" "${_parity}/*.cpp")
list(APPEND _files ${_top} ${_replaced})
list(REMOVE_DUPLICATES _files)
set(_sources)
foreach(_file IN LISTS _files)
    if(EXISTS "${_parity}/${_file}")
        configure_file("${_parity}/${_file}" "${_merged}/${_file}" COPYONLY)
    else()
        configure_file("${_upstream}/${_file}" "${_merged}/${_file}" COPYONLY)
    endif()
    if(_file MATCHES "\\.cpp$")
        list(APPEND _sources "${_merged}/${_file}")
    endif()
endforeach()

add_library(mikudancestudio_bullet STATIC ${_sources})
target_include_directories(mikudancestudio_bullet SYSTEM PUBLIC "${_merged}")
if(MSVC)
    # The same settings as recipes/bullet275/CMakeLists.txt; Bullet has inline code.
    target_compile_options(mikudancestudio_bullet PUBLIC /fp:precise /Zc:alignedNew)
    # Undo the application's directory-wide /permissive- for these old sources.
    target_compile_options(mikudancestudio_bullet PRIVATE /permissive /wd4828)
endif()
add_library(BULLET275::BULLET275 ALIAS mikudancestudio_bullet)
