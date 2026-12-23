set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(peeria_qrcodegen STATIC
    qrcodegen.cpp
)

target_include_directories(peeria_qrcodegen
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)
