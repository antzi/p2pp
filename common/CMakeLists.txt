set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(peeria_catalog STATIC
    json.cpp
    catalog_protocol.cpp
    collection.cpp
    collection_content.cpp
    collection_torrent.cpp
    media_sanitize.cpp
    feed.cpp
    hashtags.cpp
    post_activity.cpp
    moderation.cpp
    post_update.cpp
    channel_manifest.cpp
    channel_block.cpp
    peer_policy.cpp
    retention.cpp
    placement.cpp
    worker_directory.cpp
    catalog_store.cpp
    collection_cleanup.cpp
    catalog_sync.cpp
    catalog_client.cpp
    content_sync.cpp
    link_preview.cpp
    qr_payload.cpp
    post_share.cpp
    live_events.cpp
    ai_assist.cpp
)

target_include_directories(peeria_catalog
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(peeria_catalog
    PUBLIC
        p2pp_core
        sodium
        sqlite3_lib
        OpenSSL::Crypto
)
