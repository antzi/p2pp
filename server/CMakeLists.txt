set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Embed the single-page Web UI and the vendored QR generator into the binary.
set(PEERIA_WEB_UI_FILE "${CMAKE_CURRENT_SOURCE_DIR}/web/index.html")
set(PEERIA_QR_JS_FILE "${CMAKE_SOURCE_DIR}/third_party/qrcodejs/qrcode.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${PEERIA_WEB_UI_FILE}" "${PEERIA_QR_JS_FILE}")
file(READ "${PEERIA_WEB_UI_FILE}" PEERIA_WEB_UI_HTML)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/web_ui_embedded.h"
    "static const char kWebUiHtml[] = R\"PEERIA_HTML(${PEERIA_WEB_UI_HTML})PEERIA_HTML\";\n")
file(READ "${PEERIA_QR_JS_FILE}" PEERIA_QR_JS_SOURCE)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/qr_codegen_embedded.h"
    "static const char kQrCodegenJs[] = R\"PEERIA_QRJS(${PEERIA_QR_JS_SOURCE})PEERIA_QRJS\";\n")

add_executable(p2ppd
    src/main.cpp
    src/config.cpp
    src/media.cpp
    src/mailbox.cpp
    src/devices.cpp
    src/recovery.cpp
    src/node_file_at_rest.cpp
    src/seed_at_rest.cpp
    src/sync.cpp
    src/catalog.cpp
    src/contact_share.cpp
    src/retention.cpp
    src/content.cpp
    src/public_export.cpp
    src/workers.cpp
    src/worker_controller.cpp
    src/endorsements.cpp
    src/peer_policy.cpp
    src/moderation.cpp
    src/post_overlay.cpp
    src/channel_manifest.cpp
    src/channel_relay.cpp
    src/node.cpp
    src/companion.cpp
    src/http_server.cpp
    src/api.cpp
    src/link_preview.cpp
    src/live.cpp
    src/ai.cpp
)

target_include_directories(p2ppd PRIVATE
    src
    "${CMAKE_CURRENT_BINARY_DIR}"
)

target_compile_definitions(p2ppd PRIVATE
    PEERIA_VERSION="${PROJECT_VERSION}"
)

find_package(CURL REQUIRED)
target_link_libraries(p2ppd
    PRIVATE
        peeria_catalog
        p2pp_core
        CURL::libcurl
        pthread
)

install(TARGETS p2ppd RUNTIME DESTINATION bin)
