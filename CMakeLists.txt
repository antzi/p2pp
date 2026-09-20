cmake_minimum_required(VERSION 3.20)
project(p2pp VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/dependencies.cmake)

add_subdirectory(core)

if(NOT ANDROID AND NOT CMAKE_CROSSCOMPILING)
    enable_testing()
    add_subdirectory(tests)

    find_package(Qt6 COMPONENTS Widgets QUIET)
    if(Qt6_FOUND)
        add_subdirectory(desktop)
    endif()

    install(FILES desktop/p2pp.desktop DESTINATION share/applications)
    install(FILES desktop/p2pp.svg DESTINATION share/icons/hicolor/scalable/apps)
endif()
