find_package(Qt6 REQUIRED COMPONENTS Widgets)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(p2pp_desktop
    src/main.cpp
    src/mainwindow.cpp
    src/core_thread.cpp
    src/share_dialog.cpp
    src/settings_dialog.cpp
    src/torrents_tab.cpp
    src/message_panel.cpp
    src/profile_tab.cpp
    src/contacts_tab.cpp
)

target_include_directories(p2pp_desktop PRIVATE src)

target_link_libraries(p2pp_desktop
    PRIVATE
        peeria_catalog
        p2pp_core
        Qt6::Widgets
)

install(TARGETS p2pp_desktop RUNTIME DESTINATION bin)
