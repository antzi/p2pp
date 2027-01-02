find_program(PEERIA_TEST_PYTHON3_ANY python3)
if(PEERIA_TEST_PYTHON3_ANY)
    add_test(NAME test_phase6_ux_packaging
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_phase6_ux_packaging.py)
    set_tests_properties(test_phase6_ux_packaging PROPERTIES TIMEOUT 30)
    add_test(NAME test_qr_features
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_qr_features.py)
    set_tests_properties(test_qr_features PROPERTIES TIMEOUT 30)
    add_test(NAME test_peer_relations
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_peer_relations.py)
    set_tests_properties(test_peer_relations PROPERTIES TIMEOUT 30)
    add_test(NAME test_search_channels
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_search_channels.py)
    set_tests_properties(test_search_channels PROPERTIES TIMEOUT 30)
    add_test(NAME test_peer_policies_api
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_peer_policies_api.py)
    set_tests_properties(test_peer_policies_api PROPERTIES TIMEOUT 30)
    add_test(NAME test_moderation_api
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_moderation_api.py)
    set_tests_properties(test_moderation_api PROPERTIES TIMEOUT 30)
    add_test(NAME test_vps_hardening
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_vps_hardening.py)
    set_tests_properties(test_vps_hardening PROPERTIES TIMEOUT 30)
    add_test(NAME test_install_preflight
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_install_preflight.py)
    set_tests_properties(test_install_preflight PROPERTIES TIMEOUT 60)
    add_test(NAME test_byo_vm_helper
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_byo_vm_helper.py)
    set_tests_properties(test_byo_vm_helper PROPERTIES TIMEOUT 180)
    add_test(NAME test_website
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_website.py)
    set_tests_properties(test_website PROPERTIES TIMEOUT 30)
    add_test(NAME test_release_announcer
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_release_announcer.py)
    set_tests_properties(test_release_announcer PROPERTIES TIMEOUT 60)
    add_test(NAME test_release_artifacts
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_release_artifacts.py)
    set_tests_properties(test_release_artifacts PROPERTIES TIMEOUT 60)
    add_test(NAME test_bep_interop
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_bep_interop.py)
    set_tests_properties(test_bep_interop PROPERTIES TIMEOUT 30)
    add_test(NAME test_fdroid
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_fdroid.py)
    set_tests_properties(test_fdroid PROPERTIES TIMEOUT 60)
    add_test(NAME test_legal_disclaimer
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_legal_disclaimer.py)
    set_tests_properties(test_legal_disclaimer PROPERTIES TIMEOUT 60)
    add_test(NAME test_feed_compact_gallery
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_feed_compact_gallery.py)
    set_tests_properties(test_feed_compact_gallery PROPERTIES TIMEOUT 60)
    add_test(NAME test_lang_pref_server
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_lang_pref_server.py)
    set_tests_properties(test_lang_pref_server PROPERTIES TIMEOUT 60)
    add_test(NAME test_ai_disclosure
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_ai_disclosure.py)
    set_tests_properties(test_ai_disclosure PROPERTIES TIMEOUT 60)
    add_test(NAME test_ci_hardening
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_ci_hardening.py)
    set_tests_properties(test_ci_hardening PROPERTIES TIMEOUT 30)
    add_test(NAME test_ai_desktop
        COMMAND ${PEERIA_TEST_PYTHON3_ANY} ${CMAKE_CURRENT_SOURCE_DIR}/test_ai_desktop.py)
    set_tests_properties(test_ai_desktop PROPERTIES TIMEOUT 30)
endif()

add_executable(test_link_preview test_link_preview.cpp)
target_link_libraries(test_link_preview PRIVATE peeria_catalog)
add_test(NAME test_link_preview COMMAND test_link_preview)

add_executable(test_ai_assist test_ai_assist.cpp)
target_link_libraries(test_ai_assist PRIVATE peeria_catalog)
add_test(NAME test_ai_assist COMMAND test_ai_assist)

add_executable(test_locale_json test_locale_json.cpp)
target_link_libraries(test_locale_json PRIVATE peeria_catalog)
add_test(NAME test_locale_json COMMAND test_locale_json)

find_package(Qt6 QUIET COMPONENTS Core Network Quick QuickControls2 Qml Test)
if(TARGET Qt6::Core AND TARGET Qt6::Network)
    add_executable(test_ai_desktop_service
        test_ai_desktop_service.cpp
        ${CMAKE_SOURCE_DIR}/desktop-qml/src/ai_service.cpp
        ${CMAKE_SOURCE_DIR}/desktop-qml/src/ai_service.h)
    target_include_directories(test_ai_desktop_service PRIVATE
        ${CMAKE_SOURCE_DIR}/desktop-qml/src)
    target_link_libraries(test_ai_desktop_service PRIVATE
        peeria_catalog Qt6::Core Qt6::Network)
    set_target_properties(test_ai_desktop_service PROPERTIES AUTOMOC ON)
    add_test(NAME test_ai_desktop_service COMMAND test_ai_desktop_service)
    set_tests_properties(test_ai_desktop_service PROPERTIES TIMEOUT 60)
endif()
if(TARGET Qt6::Core AND TARGET Qt6::Gui AND TARGET Qt6::Qml AND
   TARGET Qt6::Quick AND TARGET Qt6::QuickControls2 AND TARGET Qt6::Test)
    add_executable(test_ai_desktop_ui
        test_ai_desktop_ui.cpp
        ${CMAKE_SOURCE_DIR}/desktop-qml/src/theme.h
        ${CMAKE_SOURCE_DIR}/desktop-qml/src/contact_model.cpp
        ${CMAKE_SOURCE_DIR}/desktop-qml/src/conversation_model.cpp)
    target_include_directories(test_ai_desktop_ui PRIVATE
        ${CMAKE_SOURCE_DIR}/desktop-qml/src)
    target_compile_definitions(test_ai_desktop_ui PRIVATE
        PEERIA_TEST_HARNESS_QML="${CMAKE_CURRENT_SOURCE_DIR}/ai_desktop_ui_harness.qml")
    target_link_libraries(test_ai_desktop_ui PRIVATE
        Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Test)
    set_target_properties(test_ai_desktop_ui PROPERTIES AUTOMOC ON)
    add_test(NAME test_ai_desktop_ui COMMAND test_ai_desktop_ui)
    set_tests_properties(test_ai_desktop_ui PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software"
        TIMEOUT 60)
endif()

add_executable(test_qr_payload test_qr_payload.cpp)
target_link_libraries(test_qr_payload PRIVATE peeria_catalog)
add_test(NAME test_qr_payload COMMAND test_qr_payload)

add_executable(test_post_share test_post_share.cpp)
target_link_libraries(test_post_share PRIVATE peeria_catalog)
add_test(NAME test_post_share COMMAND test_post_share)

add_executable(test_live_events test_live_events.cpp)
target_link_libraries(test_live_events PRIVATE peeria_catalog)
add_test(NAME test_live_events COMMAND test_live_events)

add_executable(test_live_network test_live_network.cpp)
target_link_libraries(test_live_network PRIVATE peeria_catalog sodium)
add_test(NAME test_live_network COMMAND test_live_network)

add_executable(test_availability test_availability.c)
target_link_libraries(test_availability PRIVATE p2pp_core)
add_test(NAME test_availability COMMAND test_availability)

add_executable(test_bencode test_bencode.c)
target_link_libraries(test_bencode PRIVATE p2pp_core)
add_test(NAME test_bencode COMMAND test_bencode)

add_executable(test_phase2 test_phase2.c)
target_link_libraries(test_phase2 PRIVATE p2pp_core)
add_test(NAME test_phase2 COMMAND test_phase2)

add_executable(test_phase3 test_phase3.c)
target_link_libraries(test_phase3 PRIVATE p2pp_core)
add_test(NAME test_phase3 COMMAND test_phase3)

add_executable(test_phase4 test_phase4.c)
target_link_libraries(test_phase4 PRIVATE p2pp_core)
add_test(NAME test_phase4 COMMAND test_phase4)

add_executable(test_bep46 test_bep46.c)
target_include_directories(test_bep46 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/src)
target_link_libraries(test_bep46 PRIVATE p2pp_core)
add_test(NAME test_bep46 COMMAND test_bep46)

add_executable(test_bep44_codes test_bep44_codes.c)
target_include_directories(test_bep44_codes PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/src)
target_link_libraries(test_bep44_codes PRIVATE p2pp_core)
add_test(NAME test_bep44_codes COMMAND test_bep44_codes)

add_executable(test_bep43 test_bep43.c)
target_include_directories(test_bep43 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/src)
target_link_libraries(test_bep43 PRIVATE p2pp_core)
add_test(NAME test_bep43 COMMAND test_bep43)

add_executable(test_bep_ipv6 test_bep_ipv6.c)
target_include_directories(test_bep_ipv6 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/src)
target_link_libraries(test_bep_ipv6 PRIVATE p2pp_core)
add_test(NAME test_bep_ipv6 COMMAND test_bep_ipv6)

add_executable(test_bep40 test_bep40.c)
target_link_libraries(test_bep40 PRIVATE p2pp_core)
add_test(NAME test_bep40 COMMAND test_bep40)

add_executable(test_actions test_actions.c)
target_link_libraries(test_actions PRIVATE p2pp_core pthread)
add_test(NAME test_actions COMMAND test_actions)

add_executable(test_device_identity test_device_identity.c)
target_link_libraries(test_device_identity PRIVATE p2pp_core sodium)
add_test(NAME test_device_identity COMMAND test_device_identity)

add_executable(test_endorsement test_endorsement.c)
target_link_libraries(test_endorsement PRIVATE p2pp_core sodium)
add_test(NAME test_endorsement COMMAND test_endorsement)

add_executable(test_merkle test_merkle.c)
target_link_libraries(test_merkle PRIVATE p2pp_core)
add_test(NAME test_merkle COMMAND test_merkle)

add_executable(test_catalog test_catalog.cpp)
target_link_libraries(test_catalog PRIVATE peeria_catalog sodium)
add_test(NAME test_catalog COMMAND test_catalog)

add_executable(test_hashtags_search test_hashtags_search.cpp)
target_link_libraries(test_hashtags_search PRIVATE peeria_catalog sodium)
add_test(NAME test_hashtags_search COMMAND test_hashtags_search)

add_executable(test_peer_policies test_peer_policies.cpp)
target_link_libraries(test_peer_policies PRIVATE peeria_catalog sodium)
add_test(NAME test_peer_policies COMMAND test_peer_policies)

add_executable(test_directional_feed test_directional_feed.cpp)
target_link_libraries(test_directional_feed PRIVATE peeria_catalog sodium)
add_test(NAME test_directional_feed COMMAND test_directional_feed)

add_executable(test_moderation test_moderation.cpp)
target_link_libraries(test_moderation PRIVATE peeria_catalog sodium)
add_test(NAME test_moderation COMMAND test_moderation)

add_executable(test_post_overlay test_post_overlay.cpp)
target_link_libraries(test_post_overlay PRIVATE peeria_catalog sodium)
add_test(NAME test_post_overlay COMMAND test_post_overlay)

add_executable(test_comment_attachments test_comment_attachments.cpp)
target_link_libraries(test_comment_attachments PRIVATE peeria_catalog sodium)
add_test(NAME test_comment_attachments COMMAND test_comment_attachments)

add_executable(test_media_sanitize test_media_sanitize.cpp)
target_link_libraries(test_media_sanitize PRIVATE peeria_catalog sodium)
add_test(NAME test_media_sanitize COMMAND test_media_sanitize)

add_executable(test_seed_at_rest test_seed_at_rest.cpp
    ${CMAKE_SOURCE_DIR}/server/src/seed_at_rest.cpp)
target_include_directories(test_seed_at_rest PRIVATE
    ${CMAKE_SOURCE_DIR}/server/src)
target_link_libraries(test_seed_at_rest PRIVATE sodium)
add_test(NAME test_seed_at_rest COMMAND test_seed_at_rest)

add_executable(test_node_file_at_rest test_node_file_at_rest.cpp
    ${CMAKE_SOURCE_DIR}/server/src/node_file_at_rest.cpp)
target_include_directories(test_node_file_at_rest PRIVATE
    ${CMAKE_SOURCE_DIR}/server/src)
target_link_libraries(test_node_file_at_rest PRIVATE sodium)
add_test(NAME test_node_file_at_rest COMMAND test_node_file_at_rest)

add_executable(test_channel_manifest test_channel_manifest.cpp)
target_link_libraries(test_channel_manifest PRIVATE peeria_catalog sodium)
add_test(NAME test_channel_manifest COMMAND test_channel_manifest)

add_executable(test_channel_block test_channel_block.cpp)
target_link_libraries(test_channel_block PRIVATE peeria_catalog sodium)
add_test(NAME test_channel_block COMMAND test_channel_block)

add_executable(test_channel_push test_channel_push.cpp)
target_link_libraries(test_channel_push PRIVATE peeria_catalog sodium)
add_test(NAME test_channel_push COMMAND test_channel_push)

add_executable(test_catalog_sync test_catalog_sync.cpp)
target_link_libraries(test_catalog_sync PRIVATE peeria_catalog sodium)
add_test(NAME test_catalog_sync COMMAND test_catalog_sync)

add_executable(test_contact_share test_contact_share.cpp)
target_link_libraries(test_contact_share PRIVATE peeria_catalog sodium)
add_test(NAME test_contact_share COMMAND test_contact_share)

add_executable(test_content_sync test_content_sync.cpp)
target_link_libraries(test_content_sync PRIVATE peeria_catalog sodium)
add_test(NAME test_content_sync COMMAND test_content_sync)

add_executable(test_collection_torrent test_collection_torrent.cpp)
target_link_libraries(test_collection_torrent PRIVATE peeria_catalog p2pp_core sodium OpenSSL::Crypto)
add_test(NAME test_collection_torrent COMMAND test_collection_torrent)

add_executable(test_catalog_client test_catalog_client.cpp)
target_link_libraries(test_catalog_client PRIVATE peeria_catalog sodium)
add_test(NAME test_catalog_client COMMAND test_catalog_client)

add_executable(test_retention_policy test_retention_policy.cpp)
target_link_libraries(test_retention_policy PRIVATE peeria_catalog sodium)
add_test(NAME test_retention_policy COMMAND test_retention_policy)

# Deterministic parser/activity/media fuzz harness (run by
# scripts/validate-redesign.sh and scripts/run-sanitizer-tests.sh).
add_executable(test_catalog_fuzz test_catalog_fuzz.cpp)
target_link_libraries(test_catalog_fuzz PRIVATE peeria_catalog sodium)

add_executable(test_sharing test_sharing.c)
target_link_libraries(test_sharing PRIVATE p2pp_core pthread)

add_executable(test_msg test_msg.c)
target_link_libraries(test_msg PRIVATE p2pp_core pthread)

add_executable(test_mse_initiator test_mse_initiator.c)
target_link_libraries(test_mse_initiator PRIVATE p2pp_core pthread)

if(TARGET p2ppd)
    find_program(PEERIA_TEST_BASH bash)
    find_program(PEERIA_TEST_CURL curl)
    find_program(PEERIA_TEST_PYTHON3 python3)
    if(PEERIA_TEST_BASH AND PEERIA_TEST_CURL AND PEERIA_TEST_PYTHON3)
        add_test(NAME test_node_api
            COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_node_api_test.sh
                    $<TARGET_FILE:p2ppd>)
        set_tests_properties(test_node_api PROPERTIES TIMEOUT 90)
        if(PEERIA_TEST_PYTHON3)
            add_test(NAME test_link_preview_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_link_preview_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_link_preview_api PROPERTIES TIMEOUT 90)
            add_test(NAME test_security_hardening
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_security_hardening.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_security_hardening PROPERTIES TIMEOUT 120)
            add_test(NAME test_live_events_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_live_events_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_live_events_api PROPERTIES TIMEOUT 90)
            add_test(NAME test_ai_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_ai_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_ai_api PROPERTIES TIMEOUT 120)
            add_test(NAME test_worker_controller_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_worker_controller_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_worker_controller_api PROPERTIES TIMEOUT 240)
            add_test(NAME test_byo_worker_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_byo_worker_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_byo_worker_api PROPERTIES TIMEOUT 120)
            add_test(NAME test_recovery_workflow
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_recovery_workflow.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_recovery_workflow PROPERTIES TIMEOUT 180)
            add_test(NAME test_onboarding_pairing
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_onboarding_pairing.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_onboarding_pairing PROPERTIES TIMEOUT 120)
            add_test(NAME test_qr_pairing_contacts
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_qr_pairing_contacts.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_qr_pairing_contacts PROPERTIES TIMEOUT 120)
            add_test(NAME test_search_channels_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_search_channels.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_search_channels_api PROPERTIES TIMEOUT 120)
            add_test(NAME test_peer_policies_api_p2ppd
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_peer_policies_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_peer_policies_api_p2ppd PROPERTIES TIMEOUT 180)
            add_test(NAME test_moderation_api_p2ppd
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_moderation_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_moderation_api_p2ppd PROPERTIES TIMEOUT 120)
            add_test(NAME test_identity_migration
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_identity_migration.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_identity_migration PROPERTIES TIMEOUT 180)
            add_test(NAME test_comments_workflow
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_comments_workflow.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_comments_workflow PROPERTIES TIMEOUT 120)
            add_test(NAME test_seed_at_rest_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_seed_at_rest_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_seed_at_rest_api PROPERTIES TIMEOUT 180)
            add_test(NAME test_node_file_at_rest_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_node_file_at_rest_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_node_file_at_rest_api PROPERTIES TIMEOUT 180)
            add_test(NAME test_post_activity_swarm
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_post_activity_swarm.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_post_activity_swarm PROPERTIES TIMEOUT 180)
            add_test(NAME test_share_reference
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_share_reference.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_share_reference PROPERTIES TIMEOUT 180)
            add_test(NAME test_contact_sharing
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_contact_sharing.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_contact_sharing PROPERTIES TIMEOUT 180)
            add_test(NAME test_feed_visibility
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_feed_visibility.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_feed_visibility PROPERTIES TIMEOUT 180)
            add_test(NAME test_retention_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_retention_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_retention_api PROPERTIES TIMEOUT 120)
            add_test(NAME test_public_export_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_public_export_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_public_export_api PROPERTIES TIMEOUT 120)
            add_test(NAME test_public_fallback_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_public_fallback_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_public_fallback_api PROPERTIES TIMEOUT 120)
            add_test(NAME test_bep_hardening_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_bep_hardening_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_bep_hardening_api PROPERTIES TIMEOUT 120)
            add_test(NAME test_bep_connectivity_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_bep_connectivity_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_bep_connectivity_api PROPERTIES TIMEOUT 120)
            add_test(NAME test_utp_api
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_utp_api.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_utp_api PROPERTIES TIMEOUT 180)
            add_test(NAME test_retention_sync
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_retention_sync.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_retention_sync PROPERTIES TIMEOUT 180)
            add_test(NAME test_retention_placement
                COMMAND ${PEERIA_TEST_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/test_retention_placement.py
                        $<TARGET_FILE:p2ppd>)
            set_tests_properties(test_retention_placement PROPERTIES TIMEOUT 180)
        endif()
    endif()
    if(PEERIA_TEST_BASH AND PEERIA_TEST_PYTHON3)
        add_test(NAME test_multi_peer
            COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                    $<TARGET_FILE:p2ppd>)
        set_tests_properties(test_multi_peer PROPERTIES TIMEOUT 240)
        add_test(NAME test_multi_device_identity
            COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                    $<TARGET_FILE:p2ppd> --scenario device)
        set_tests_properties(test_multi_device_identity PROPERTIES TIMEOUT 180)
        add_test(NAME test_multi_device_sync
            COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                    $<TARGET_FILE:p2ppd> --scenario sync)
        set_tests_properties(test_multi_device_sync PROPERTIES TIMEOUT 180)
        add_test(NAME test_multi_peer_endorsements
            COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                    $<TARGET_FILE:p2ppd> --scenario endorse)
        set_tests_properties(test_multi_peer_endorsements PROPERTIES TIMEOUT 180)
        add_test(NAME test_catalog_sync_network
            COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                    $<TARGET_FILE:p2ppd> --scenario catalog_sync)
        set_tests_properties(test_catalog_sync_network PROPERTIES TIMEOUT 180)
        add_test(NAME test_worker_pool
            COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                    $<TARGET_FILE:p2ppd> --scenario worker_pool)
        set_tests_properties(test_worker_pool PROPERTIES TIMEOUT 180)
        add_test(NAME test_catalog_pex
            COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                    $<TARGET_FILE:p2ppd> --scenario catalog_pex)
        set_tests_properties(test_catalog_pex PROPERTIES TIMEOUT 180)
        find_program(PEERIA_TEST_SSHD sshd PATHS /usr/sbin /usr/local/sbin /sbin)
        find_program(PEERIA_TEST_SSH ssh PATHS /usr/bin /usr/local/bin /bin)
        if(PEERIA_TEST_SSHD AND PEERIA_TEST_SSH)
            add_test(NAME test_companion_ssh
                COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                        $<TARGET_FILE:p2ppd> --scenario companion
                        --sshd-bin ${PEERIA_TEST_SSHD})
            set_tests_properties(test_companion_ssh PROPERTIES TIMEOUT 180)
            add_test(NAME test_parent_mirror
                COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                        $<TARGET_FILE:p2ppd> --scenario mirror
                        --sshd-bin ${PEERIA_TEST_SSHD})
            set_tests_properties(test_parent_mirror PROPERTIES TIMEOUT 180)
            add_test(NAME test_companion_mailbox
                COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                        $<TARGET_FILE:p2ppd> --scenario mailbox
                        --sshd-bin ${PEERIA_TEST_SSHD})
            set_tests_properties(test_companion_mailbox PROPERTIES TIMEOUT 180)
            add_test(NAME test_companion_hardening
                COMMAND ${PEERIA_TEST_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/run_multi_peer_test.sh
                        $<TARGET_FILE:p2ppd> --scenario hardening
                        --sshd-bin ${PEERIA_TEST_SSHD})
            set_tests_properties(test_companion_hardening PROPERTIES TIMEOUT 180)
        endif()
    endif()
endif()

if(P2PP_QML_UI AND NOT P2PP_NO_DESKTOP)
    find_package(Qt6 QUIET COMPONENTS Core Gui Multimedia)
    if(TARGET Qt6::Core)
        add_executable(test_peeria_models
            test_peeria_models.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/torrent_model.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/contact_model.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/contact_share_model.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/feed_model.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/conversation_model.cpp
        )
        set_target_properties(test_peeria_models PROPERTIES
            AUTOMOC ON
            CXX_STANDARD 17
            CXX_STANDARD_REQUIRED ON
        )
        target_include_directories(test_peeria_models PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src
        )
        target_link_libraries(test_peeria_models PRIVATE Qt6::Core p2pp_core)
        add_test(NAME test_peeria_models COMMAND test_peeria_models)

        add_executable(test_own_device_sync
            test_own_device_sync.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/own_device_sync.cpp
        )
        set_target_properties(test_own_device_sync PROPERTIES
            CXX_STANDARD 17
            CXX_STANDARD_REQUIRED ON
        )
        target_include_directories(test_own_device_sync PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src
        )
        target_link_libraries(test_own_device_sync PRIVATE
            Qt6::Core p2pp_core sodium
        )
        add_test(NAME test_own_device_sync COMMAND test_own_device_sync)
        set_tests_properties(test_own_device_sync PROPERTIES TIMEOUT 60)

        add_executable(test_core_thread_catalog
            test_core_thread_catalog.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/core_thread.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/media_stream_server.cpp
        )
        set_target_properties(test_core_thread_catalog PROPERTIES
            AUTOMOC ON
            CXX_STANDARD 17
            CXX_STANDARD_REQUIRED ON
        )
        target_include_directories(test_core_thread_catalog PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src
            ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src
        )
        target_link_libraries(test_core_thread_catalog PRIVATE
            Qt6::Core peeria_catalog p2pp_core pthread)
        add_test(NAME test_core_thread_catalog COMMAND test_core_thread_catalog)
        set_tests_properties(test_core_thread_catalog PROPERTIES TIMEOUT 60)

        if(TARGET Qt6::Network)
            add_executable(test_link_preview_services
                test_link_preview_services.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/link_preview_service.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/video_link_resolver.cpp
            )
            set_target_properties(test_link_preview_services PROPERTIES
                AUTOMOC ON
                CXX_STANDARD 17
                CXX_STANDARD_REQUIRED ON
            )
            target_include_directories(test_link_preview_services PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src
            )
            target_link_libraries(test_link_preview_services PRIVATE
                Qt6::Core Qt6::Network peeria_catalog)
            add_test(NAME test_link_preview_services COMMAND test_link_preview_services)
            set_tests_properties(test_link_preview_services PROPERTIES TIMEOUT 60)
        endif()

        if(TARGET Qt6::Gui AND TARGET Qt6::Multimedia)
            add_executable(test_video_poster
                test_video_poster.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/video_poster.cpp
            )
            set_target_properties(test_video_poster PROPERTIES
                AUTOMOC ON
                CXX_STANDARD 17
                CXX_STANDARD_REQUIRED ON
            )
            target_include_directories(test_video_poster PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src
            )
            target_link_libraries(test_video_poster PRIVATE
                Qt6::Core Qt6::Gui Qt6::Multimedia)
            add_test(NAME test_video_poster COMMAND test_video_poster)
            set_tests_properties(test_video_poster PROPERTIES
                TIMEOUT 60
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

            add_executable(test_live_encoder
                test_live_encoder.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src/live_encoder.cpp
            )
            set_target_properties(test_live_encoder PROPERTIES
                AUTOMOC ON
                CXX_STANDARD 17
                CXX_STANDARD_REQUIRED ON
            )
            target_include_directories(test_live_encoder PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/../desktop-qml/src
            )
            target_link_libraries(test_live_encoder PRIVATE
                Qt6::Core Qt6::Multimedia peeria_catalog)
            add_test(NAME test_live_encoder COMMAND test_live_encoder)
            set_tests_properties(test_live_encoder PROPERTIES
                TIMEOUT 60
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        endif()
    endif()
endif()
