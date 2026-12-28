find_package(Qt6 REQUIRED COMPONENTS Quick QuickControls2 Qml Widgets Multimedia Network)

set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(peeria_desktop
    src/main.cpp
    src/app_controller.cpp
    src/ai_service.cpp
    src/ai_service.h
    src/torrent_model.cpp
    src/contact_model.cpp
    src/contact_share_model.cpp
    src/feed_model.cpp
    src/conversation_model.cpp
    src/theme.h
    src/core_thread.cpp
    src/video_poster.cpp
    src/link_preview_service.cpp
    src/video_link_resolver.cpp
    src/media_stream_server.cpp
    src/worker_controller_client.cpp
    src/byo_vm_client.cpp
    src/own_device_sync.cpp
    src/qr_share.cpp
    src/live_encoder.cpp
)

target_compile_definitions(peeria_desktop PRIVATE
    PEERIA_SOURCE_SCRIPTS_DIR="${CMAKE_SOURCE_DIR}/scripts"
    PEERIA_VERSION="${PROJECT_VERSION}"
)

target_include_directories(peeria_desktop PRIVATE
    src
)

target_link_libraries(peeria_desktop
    PRIVATE
        peeria_catalog
        peeria_qrcodegen
        p2pp_core
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Qml
        Qt6::Gui
        Qt6::Widgets
        Qt6::Multimedia
        Qt6::Network
)

file(GLOB_RECURSE PEERIA_QML_FILES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/qml/*.qml"
    "${CMAKE_SOURCE_DIR}/qml/*.svg"
)

qt_add_resources(peeria_desktop "peeria_qml"
    PREFIX "/"
    BASE "${CMAKE_SOURCE_DIR}/qml"
    FILES ${PEERIA_QML_FILES}
)

install(TARGETS peeria_desktop RUNTIME DESTINATION bin)
install(FILES
    ${CMAKE_SOURCE_DIR}/scripts/peeria-byo-vm.py
    ${CMAKE_SOURCE_DIR}/scripts/install-peeria-node.sh
    ${CMAKE_SOURCE_DIR}/scripts/peeria-node-preflight.sh
    ${CMAKE_SOURCE_DIR}/scripts/harden-peeria-vps.sh
    ${CMAKE_SOURCE_DIR}/scripts/peeria_vps_hardening.py
    ${CMAKE_SOURCE_DIR}/scripts/peeria-recovery.py
    ${CMAKE_SOURCE_DIR}/scripts/peeria-device-pair.py
    DESTINATION share/peeria/scripts
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
