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

# libsodium via FetchContent
FetchContent_Declare(Sodium
    GIT_REPOSITORY https://github.com/robinlinden/libsodium-cmake.git
    GIT_TAG        cfebfd3da486d5a86c644c8b47067e5411c7599c
)
set(SODIUM_DISABLE_TESTS ON CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(Sodium)

# OpenSSL (SHA-1 for BitTorrent protocol compatibility)
find_package(OpenSSL REQUIRED)
