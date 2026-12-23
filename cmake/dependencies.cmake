include(FetchContent)

# SQLite: bundled amalgamation
add_library(sqlite3_lib STATIC
    ${CMAKE_SOURCE_DIR}/third_party/sqlite3/sqlite3.c
)
target_include_directories(sqlite3_lib
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/third_party/sqlite3>
        $<INSTALL_INTERFACE:include>
)
target_compile_definitions(sqlite3_lib PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_ENABLE_FTS5
    SQLITE_ENABLE_JSON1
    SQLITE_DQS=0
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_OMIT_DEPRECATED
    SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(sqlite3_lib PRIVATE Threads::Threads)
    if(NOT APPLE AND NOT ANDROID)
        target_link_libraries(sqlite3_lib PRIVATE dl)
    endif()
endif()

# miniupnpc: use the bundled 2.2.8 sources by default so Linux packages and
# portable tarballs never depend on a distro-specific SONAME (Ubuntu 24.04
# ships libminiupnpc.so.17, Ubuntu 26.04 ships .so.21). Flatpak/distro builds
# can opt into their system miniupnpc instead.
option(P2PP_USE_SYSTEM_MINIUPNPC "Link against system libminiupnpc instead of bundled sources" OFF)

# libsodium: prefer a system package when requested (distro/Flatpak builds),
# otherwise fetch the pinned CMake wrapper.
option(P2PP_USE_SYSTEM_SODIUM "Link against system libsodium instead of FetchContent" OFF)
if(P2PP_USE_SYSTEM_SODIUM)
    find_path(SODIUM_INCLUDE_DIR NAMES sodium.h REQUIRED)
    find_library(SODIUM_LIBRARY NAMES sodium REQUIRED)
    add_library(sodium UNKNOWN IMPORTED)
    set_target_properties(sodium PROPERTIES
        IMPORTED_LOCATION "${SODIUM_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${SODIUM_INCLUDE_DIR}"
    )
else()
    FetchContent_Declare(Sodium
        GIT_REPOSITORY https://github.com/robinlinden/libsodium-cmake.git
        GIT_TAG        cfebfd3da486d5a86c644c8b47067e5411c7599c
    )
    set(SODIUM_DISABLE_TESTS ON CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(Sodium)
endif()

# OpenSSL (SHA-1/BIGNUM for BitTorrent protocol compatibility on desktop).
# Android uses the self-contained SHA-1/MSE stubs in core/ instead.
if(ANDROID)
    add_library(peeria_openssl_compat INTERFACE)
    add_library(OpenSSL::Crypto ALIAS peeria_openssl_compat)
else()
    find_package(OpenSSL REQUIRED)
endif()
