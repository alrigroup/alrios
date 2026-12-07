add_executable(test_issue8_aot_ipc test_issue8_aot_ipc.c)
target_include_directories(test_issue8_aot_ipc PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue8_aot_ipc PRIVATE armanifest arkernel)
add_test(NAME issue8_aot_ipc COMMAND test_issue8_aot_ipc)
