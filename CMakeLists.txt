cmake_minimum_required(VERSION 3.20)
project(p2pp VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/dependencies.cmake)

option(P2PP_NO_DESKTOP "Build only the core daemon library (no Qt6 GUI)" OFF)
option(P2PP_QML_UI "Build the Peeria Qt Quick/QML desktop application" ON)
option(P2PP_SERVER "Build the Peeria Node headless server (p2ppd)" ON)

add_subdirectory(core)
add_subdirectory(common)

if(P2PP_SERVER AND NOT ANDROID AND NOT WIN32)
    add_subdirectory(server)
endif()

if(NOT ANDROID AND NOT CMAKE_CROSSCOMPILING)
    enable_testing()
    add_subdirectory(tests)

    if(NOT P2PP_NO_DESKTOP)
        find_package(Qt6 QUIET COMPONENTS Widgets)
        if(TARGET Qt6::Widgets)
            add_subdirectory(desktop)
        else()
            message(WARNING
                "Qt6 Widgets not found - the legacy p2pp Widgets desktop app is skipped. "
                "Install qt6-base-dev or build without the GUI with -DP2PP_NO_DESKTOP=ON.")
        endif()

        if(P2PP_QML_UI)
            find_package(Qt6 QUIET COMPONENTS Quick QuickControls2 Qml)
            if(TARGET Qt6::Quick AND TARGET Qt6::QuickControls2 AND TARGET Qt6::Qml)
                add_subdirectory(desktop-qml)
            else()
                message(WARNING
                    "Qt6 Quick/QuickControls2 not found - the Peeria QML desktop app is skipped.\n"
                    "On Debian/Ubuntu install: sudo apt install qt6-declarative-dev "
                    "qml6-module-qtquick-controls qml6-module-qtquick-dialogs "
                    "qml6-module-qtquick-layouts qml6-module-qtquick-window "
                    "qml6-module-qtquick-templates libqt6svg6")
            endif()
        endif()

        install(FILES desktop/p2pp.desktop DESTINATION share/applications)
        install(FILES desktop/p2pp.svg DESTINATION share/icons/hicolor/scalable/apps)
        if(TARGET peeria_desktop)
            install(FILES desktop-qml/peeria.desktop DESTINATION share/applications)
            install(FILES desktop-qml/peeria.svg DESTINATION share/icons/hicolor/scalable/apps)
        endif()
    endif()
endif()
