cmake_minimum_required(VERSION 3.20)
project(p2pp VERSION 0.19.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/dependencies.cmake)

option(P2PP_NO_DESKTOP "Build only the core daemon library (no Qt6 GUI)" OFF)
option(P2PP_QML_UI "Build the Peeria Qt Quick/QML desktop application" ON)
option(P2PP_SERVER "Build the Peeria Node headless server (p2ppd)" ON)
option(PEERIA_FDROID "Build the F-Droid variant (opt-in link previews, no automatic update check)" OFF)

add_subdirectory(third_party/libutp)
add_subdirectory(core)
add_subdirectory(common)
add_subdirectory(third_party/qrcodegen)

if(ANDROID)
    if(NOT P2PP_NO_DESKTOP AND P2PP_QML_UI)
        find_package(Qt6 QUIET COMPONENTS Core Gui Quick QuickControls2 Qml Multimedia Network)
        if(TARGET Qt6::Quick AND TARGET Qt6::QuickControls2 AND
           TARGET Qt6::Qml AND TARGET Qt6::Multimedia AND TARGET Qt6::Network)
            add_subdirectory(android)
        else()
            message(WARNING "Qt6 Quick/QuickControls2 not found - Android app is skipped.")
        endif()
    endif()
else()
if(P2PP_SERVER AND NOT ANDROID AND NOT WIN32)
    add_subdirectory(server)
endif()

if(NOT ANDROID AND NOT CMAKE_CROSSCOMPILING)
    enable_testing()
    add_subdirectory(tests)

    if(NOT P2PP_NO_DESKTOP AND P2PP_QML_UI)
        find_package(Qt6 QUIET COMPONENTS Quick QuickControls2 Qml Widgets Multimedia Network)
        if(TARGET Qt6::Quick AND TARGET Qt6::QuickControls2 AND
           TARGET Qt6::Qml AND TARGET Qt6::Widgets AND TARGET Qt6::Multimedia AND
           TARGET Qt6::Network)
            add_subdirectory(desktop-qml)
            if(TARGET peeria_desktop AND TARGET p2ppd AND PEERIA_TEST_PYTHON3_ANY)
                add_test(NAME test_desktop_sync
                    COMMAND ${PEERIA_TEST_PYTHON3_ANY}
                            ${CMAKE_SOURCE_DIR}/tests/test_desktop_sync.py
                            $<TARGET_FILE:p2ppd> $<TARGET_FILE:peeria_desktop>)
                set_tests_properties(test_desktop_sync PROPERTIES TIMEOUT 150)
                add_test(NAME test_version_check
                    COMMAND ${PEERIA_TEST_PYTHON3_ANY}
                            ${CMAKE_SOURCE_DIR}/tests/test_version_check.py
                            $<TARGET_FILE:p2ppd> $<TARGET_FILE:peeria_desktop>)
                set_tests_properties(test_version_check PROPERTIES TIMEOUT 120)
            endif()
        else()
            message(WARNING
                "Qt6 Quick/QuickControls2 not found - the Peeria QML desktop app is skipped.\n"
                "On Debian/Ubuntu install: sudo apt install qt6-base-dev qt6-declarative-dev qt6-multimedia-dev "
                "qml6-module-qtquick-controls qml6-module-qtquick-dialogs "
                "qml6-module-qtquick-layouts qml6-module-qtquick-window "
                "qml6-module-qtquick-templates qml6-module-qtmultimedia "
                "gstreamer1.0-plugins-base gstreamer1.0-plugins-good libqt6svg6")
        endif()
        if(TARGET peeria_desktop)
            install(FILES desktop-qml/peeria.desktop DESTINATION share/applications)
            install(FILES desktop-qml/peeria.svg DESTINATION share/icons/hicolor/scalable/apps)
            if(EXISTS "${CMAKE_SOURCE_DIR}/packaging/flatpak/org.peeria.Peeria.metainfo.xml")
                install(FILES packaging/flatpak/org.peeria.Peeria.metainfo.xml DESTINATION share/metainfo)
            endif()
        endif()
    endif()
endif()
endif()
