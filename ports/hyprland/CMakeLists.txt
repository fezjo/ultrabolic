cmake_minimum_required(VERSION 3.19)
project(ultrabolic LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET hyprlang hyprutils pixman-1 libdrm wayland-server cairo tomlplusplus)

# hyprland.pc points at the headers matching the running compositor. Fall back
# to a source tree when the package is unavailable.
pkg_check_modules(HYPRLAND IMPORTED_TARGET hyprland)
if(NOT HYPRLAND_FOUND)
    if(DEFINED ENV{HYPRLAND_HEADERS})
        set(HYPRLAND_SRC "$ENV{HYPRLAND_HEADERS}")
    else()
        set(HYPRLAND_SRC "/usr/include")
    endif()
endif()

add_compile_options(-Wall -Wextra -Wno-unused-parameter)

add_library(ultrabolic SHARED
    src/main.cpp
    src/config.cpp
    src/drag.cpp
    src/field.cpp
    src/fileconfig.cpp
    src/input.cpp
    src/layout.cpp
    src/overlay.cpp
    src/profile.cpp
    src/render.cpp
    src/widgets.cpp
)

if(NOT HYPRLAND_FOUND)
    target_include_directories(ultrabolic PRIVATE
        ${HYPRLAND_SRC}
    )
    if(DEFINED ENV{HYPRLAND_HEADERS})
        target_include_directories(ultrabolic PRIVATE ${HYPRLAND_SRC}/..)
    endif()
endif()

target_link_libraries(ultrabolic PRIVATE PkgConfig::DEPS)
if(HYPRLAND_FOUND)
    target_link_libraries(ultrabolic PRIVATE PkgConfig::HYPRLAND)
endif()

set_target_properties(ultrabolic PROPERTIES
    PREFIX ""
    OUTPUT_NAME "ultrabolic"
)

include(CTest)
if(BUILD_TESTING)
    add_executable(ultrabolic-math-tests tests/test_math.cpp)
    target_include_directories(ultrabolic-math-tests PRIVATE src)
    add_test(NAME ultrabolic-math COMMAND ultrabolic-math-tests)
endif()
