set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Quick QuickControls2 Qml Multimedia Network)

qt_add_executable(peeria_android
    ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/theme.h
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/app_controller.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/torrent_model.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/contact_model.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/feed_model.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/conversation_model.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/core_thread.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/video_poster.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/link_preview_service.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/video_link_resolver.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/media_stream_server.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/worker_controller_client.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/byo_vm_client.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/own_device_sync.cpp
)

target_compile_definitions(peeria_android PRIVATE
    PEERIA_VERSION="${PROJECT_VERSION}"
    PEERIA_MOBILE=1
)

target_include_directories(peeria_android PRIVATE
    ${CMAKE_SOURCE_DIR}/desktop-qml/src
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/../src
)

target_link_libraries(peeria_android PRIVATE
    peeria_catalog
    p2pp_core
    Qt6::Core
    Qt6::Gui
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Qml
    Qt6::Multimedia
    Qt6::Network
)

file(GLOB_RECURSE PEERIA_QML_FILES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/qml/*.qml"
    "${CMAKE_SOURCE_DIR}/qml/*.svg"
)

qt_add_resources(peeria_android "peeria_qml"
    PREFIX "/"
    BASE "${CMAKE_SOURCE_DIR}/qml"
    FILES ${PEERIA_QML_FILES}
)

set_target_properties(peeria_android PROPERTIES
    QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/package"
    QT_ANDROID_MIN_SDK_VERSION 24
    QT_ANDROID_TARGET_SDK_VERSION 34
    QT_ANDROID_VERSION_CODE 1
    QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}"
)
