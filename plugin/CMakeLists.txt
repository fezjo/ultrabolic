cmake_minimum_required(VERSION 3.19)
project(ultrabolic LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# hyprpm exports HYPRLAND_HEADERS pointing at the Hyprland source it cloned for
# this exact version. Building by hand falls back to the packaged headers.
if(DEFINED ENV{HYPRLAND_HEADERS})
    set(HYPRLAND_SRC "$ENV{HYPRLAND_HEADERS}")
    set(HYPRLAND_PROTOS "$ENV{HYPRLAND_HEADERS}/../protocols")
else()
    set(HYPRLAND_SRC "/usr/include/hyprland/src")
    set(HYPRLAND_PROTOS "/usr/include/hyprland/protocols")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET hyprlang hyprutils pixman-1 libdrm wayland-server)

add_library(ultrabolic SHARED src/main.cpp)

target_include_directories(ultrabolic PRIVATE
    ${HYPRLAND_SRC}
    ${HYPRLAND_SRC}/..
    ${HYPRLAND_PROTOS}
)

target_link_libraries(ultrabolic PRIVATE PkgConfig::DEPS)

set_target_properties(ultrabolic PROPERTIES
    PREFIX ""
    OUTPUT_NAME "ultrabolic"
)

add_compile_options(-fPIC -Wall -Wextra -Wno-unused-parameter)
