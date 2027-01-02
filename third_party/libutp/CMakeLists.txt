add_library(utp_bundled STATIC
    utp_api.cpp
    utp_callbacks.cpp
    utp_hash.cpp
    utp_internal.cpp
    utp_packedsockaddr.cpp
    utp_utils.cpp
)
target_include_directories(utp_bundled PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(utp_bundled PUBLIC POSIX=1)
set_target_properties(utp_bundled PROPERTIES
    CXX_STANDARD 11
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)
if(NOT MSVC)
    target_compile_options(utp_bundled PRIVATE -fno-exceptions -fno-rtti -Wno-sign-compare)
endif()
if(UNIX AND NOT APPLE AND NOT ANDROID)
    target_link_libraries(utp_bundled PUBLIC rt)
endif()
