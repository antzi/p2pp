cmake_minimum_required(VERSION 3.20)
project(p2pp VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/dependencies.cmake)

option(P2PP_NO_DESKTOP "Build only the core daemon library (no Qt6 GUI)" OFF)

add_subdirectory(core)

if(NOT ANDROID AND NOT CMAKE_CROSSCOMPILING)
    enable_testing()
    add_subdirectory(tests)

    if(NOT P2PP_NO_DESKTOP)
        find_package(Qt6 COMPONENTS Widgets)
        if(Qt6_FOUND)
            add_subdirectory(desktop)
        else()
            message(FATAL_ERROR
                "Qt6 Widgets not found - the p2pp desktop application cannot be built.\n"
                "Install the Qt6 development packages, e.g. on Debian/Ubuntu:\n"
                "    sudo apt install qt6-base-dev\n"
                "or build without the GUI with -DP2PP_NO_DESKTOP=ON.")
        endif()

        install(FILES desktop/p2pp.desktop DESTINATION share/applications)
        install(FILES desktop/p2pp.svg DESTINATION share/icons/hicolor/scalable/apps)
    endif()
endif()
