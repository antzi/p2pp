set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# When signing credentials are supplied through scripts/build-android.sh (which
# maps PEERIA_ANDROID_KEYSTORE_* to Qt's QT_ANDROID_KEYSTORE_* environment),
# ask androiddeployqt to sign release APK/AAB packages.
if(DEFINED ENV{PEERIA_ANDROID_KEYSTORE_PATH} AND
   NOT "$ENV{PEERIA_ANDROID_KEYSTORE_PATH}" STREQUAL "")
    set(QT_ANDROID_SIGN_APK ON)
    set(QT_ANDROID_SIGN_AAB ON)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Quick QuickControls2 Qml Multimedia Network)

qt_add_executable(peeria_android
    ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/theme.h
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/app_controller.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/ai_service.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/ai_service.h
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/torrent_model.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/contact_model.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/contact_share_model.cpp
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
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/qr_share.cpp
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/live_encoder.cpp
)

target_compile_definitions(peeria_android PRIVATE
    PEERIA_VERSION="${PROJECT_VERSION}"
    PEERIA_MOBILE=1
)

if(PEERIA_FDROID)
    target_compile_definitions(peeria_android PRIVATE PEERIA_FDROID=1)
endif()

target_include_directories(peeria_android PRIVATE
    ${CMAKE_SOURCE_DIR}/desktop-qml/src
    ${CMAKE_SOURCE_DIR}/desktop-qml/src/../src
)

target_link_libraries(peeria_android PRIVATE
    peeria_catalog
    peeria_qrcodegen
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

set(PEERIA_ANDROID_VERSION_CODE "1" CACHE STRING
    "Android versionCode (increment for every Play Store upload)")
set_target_properties(peeria_android PROPERTIES
    QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/package"
    QT_ANDROID_MIN_SDK_VERSION 28
    QT_ANDROID_TARGET_SDK_VERSION 36
    QT_ANDROID_VERSION_CODE "${PEERIA_ANDROID_VERSION_CODE}"
    QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}"
)

# Google Play requires 16 KB page-size-compatible 64-bit native libraries
# (Android 15+ devices and Play uploads); keep ELF LOAD segments 16 KB-aligned.
# Qt 6.10 supports Android 9+ (API 28); Android 15+ remains fully supported.
target_link_options(peeria_android PRIVATE
    "-Wl,-z,max-page-size=16384"
    "-Wl,-z,common-page-size=16384"
)

# Bundle Android OpenSSL so QtNetwork's OpenSSL TLS backend can load
# libssl_3.so/libcrypto_3.so from the APK (built by
# scripts/build-android-openssl.sh).
set(PEERIA_ANDROID_OPENSSL_DIR
    "${CMAKE_SOURCE_DIR}/android/prebuilt/openssl/${ANDROID_ABI}"
    CACHE PATH "Directory with Android libssl_3.so/libcrypto_3.so")
set(PEERIA_ANDROID_SSL_LIB "${PEERIA_ANDROID_OPENSSL_DIR}/libssl_3.so")
set(PEERIA_ANDROID_CRYPTO_LIB "${PEERIA_ANDROID_OPENSSL_DIR}/libcrypto_3.so")
if(EXISTS "${PEERIA_ANDROID_SSL_LIB}" AND EXISTS "${PEERIA_ANDROID_CRYPTO_LIB}")
    set_target_properties(peeria_android PROPERTIES
        QT_ANDROID_EXTRA_LIBS "${PEERIA_ANDROID_SSL_LIB};${PEERIA_ANDROID_CRYPTO_LIB}"
    )
    message(STATUS "Bundling Android OpenSSL TLS libraries from ${PEERIA_ANDROID_OPENSSL_DIR}")
else()
    message(WARNING
        "Android OpenSSL TLS libraries not found in ${PEERIA_ANDROID_OPENSSL_DIR}. "
        "Run scripts/build-android-openssl.sh --abi ${ANDROID_ABI} to enable HTTPS/TLS.")
endif()
