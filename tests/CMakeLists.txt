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

add_executable(test_sharing test_sharing.c)
target_link_libraries(test_sharing PRIVATE p2pp_core pthread)

add_executable(test_msg test_msg.c)
target_link_libraries(test_msg PRIVATE p2pp_core pthread)

add_executable(test_mse_initiator test_mse_initiator.c)
target_link_libraries(test_mse_initiator PRIVATE p2pp_core pthread)
