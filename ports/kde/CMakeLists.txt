cmake_minimum_required(VERSION 3.20)
project(ultrabolic-kwin VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
# Qt's versionless macros need this before any Qt config is loaded.
set(QT_DEFAULT_MAJOR_VERSION 6)

find_package(ECM REQUIRED NO_MODULE)
set(CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Quick DBus)
find_package(KF6 REQUIRED COMPONENTS Config CoreAddons)
find_package(KWin REQUIRED)
find_package(KDecoration3 REQUIRED)
find_package(tomlplusplus REQUIRED)

include(KDEInstallDirs6)

# Keep the test harness path stable; KDECMakeSettings used to do this.
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

add_library(ultrabolic MODULE
    src/config.cpp
    src/effect.cpp
    src/field.cpp
    src/main.cpp
    src/overlay.cpp
)
target_include_directories(ultrabolic PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../common"
)
target_link_libraries(ultrabolic PRIVATE
    KWin::kwin
    KDecoration3::KDecoration
    Qt6::Core
    Qt6::Gui
    Qt6::DBus
    tomlplusplus::tomlplusplus
)

set_target_properties(ultrabolic PROPERTIES PREFIX "")

install(TARGETS ultrabolic LIBRARY DESTINATION ${KDE_INSTALL_PLUGINDIR}/kwin/effects/plugins)

include(CTest)
if(BUILD_TESTING)
    add_executable(ultrabolic-field-test
        tests/test_field.cpp
        src/config.cpp
        src/field.cpp
    )
    target_include_directories(ultrabolic-field-test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../common"
    )
    target_link_libraries(ultrabolic-field-test PRIVATE
        Qt6::Core
        Qt6::Gui
        tomlplusplus::tomlplusplus
    )
    add_test(NAME field-math COMMAND ultrabolic-field-test)

    add_executable(ultrabolic-band-test
        tests/test_band.cpp
    )
    target_include_directories(ultrabolic-band-test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../common"
    )
    add_test(NAME highlight-band COMMAND ultrabolic-band-test)
endif()
