set(P2PP_CORE_SOURCES
    src/daemon.c
    src/log.c
    src/net_addr.c
    src/peer_priority.c
    src/utp.cpp
    src/event_loop.c
    src/bencode.c
    src/merkle.c
    src/bep44.c
    src/bep46.c
    src/bootstrap.c
    src/tor_bootstrap.c
    src/anti_censor.c
    src/dht_fork/dht.c
    src/dht_fork/bep44.c
    src/bt_wire.c
    src/bt_metadata.c
    src/bt_pieces.c
    src/bt_create.c
    src/bt_tracker.c
    src/peer.c
    src/mse.c
    src/pex.c
    src/peer_manager.c
    src/rate_limit.c
    src/store.c
    src/auth.c
    src/identity.c
    src/trust.c
    src/revocation.c
    src/local_disc.c
    src/sha1_compat.c
)

if(ANDROID)
    list(APPEND P2PP_CORE_SOURCES src/upnp_stub.c)
else()
    list(APPEND P2PP_CORE_SOURCES src/upnp.c)
endif()

add_library(p2pp_core STATIC ${P2PP_CORE_SOURCES})

target_include_directories(p2pp_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include/p2pp>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(ANDROID)
    target_compile_definitions(p2pp_core PRIVATE P2PP_NO_OPENSSL=1)
else()
    if(P2PP_USE_SYSTEM_MINIUPNPC)
        find_path(MINIUPNPC_INCLUDE_DIR NAMES miniupnpc/miniupnpc.h REQUIRED)
        find_library(MINIUPNPC_LIBRARY NAMES miniupnpc REQUIRED)
        target_include_directories(p2pp_core PRIVATE ${MINIUPNPC_INCLUDE_DIR})
        target_link_libraries(p2pp_core PRIVATE ${MINIUPNPC_LIBRARY})
    else()
        add_library(miniupnpc_bundled STATIC
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/addr_is_reserved.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/connecthostport.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/igd_desc_parse.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/minisoap.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/minissdpc.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/miniupnpc.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/miniwget.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/minixml.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/portlistingparse.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/receivedata.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/upnpcommands.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/upnpdev.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/upnperrors.c
            ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/src/upnpreplyparse.c
        )
        target_include_directories(miniupnpc_bundled
            PUBLIC ${CMAKE_SOURCE_DIR}/third_party/miniupnpc/include)
        target_compile_definitions(p2pp_core PRIVATE P2PP_BUNDLED_MINIUPNPC=1)
        target_link_libraries(p2pp_core PRIVATE miniupnpc_bundled)
    endif()
    target_link_libraries(p2pp_core PRIVATE OpenSSL::Crypto)
endif()

target_link_libraries(p2pp_core
    PUBLIC
        sqlite3_lib
        sodium
    PRIVATE
        ${CMAKE_DL_LIBS}
        m
        utp_bundled
)

if(UNIX AND NOT APPLE AND NOT ANDROID)
    target_link_libraries(p2pp_core PRIVATE pthread rt)
endif()

if(APPLE)
    target_link_libraries(p2pp_core PRIVATE pthread)
endif()

target_compile_definitions(p2pp_core PUBLIC P2PP_STATIC)

if(NOT P2PP_NO_INSTALL_CORE)
    install(TARGETS p2pp_core ARCHIVE DESTINATION lib)
    install(DIRECTORY include/p2pp DESTINATION include)
endif()
