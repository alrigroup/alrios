add_executable(test_issue16_compat test_issue16_compat.c)
target_include_directories(test_issue16_compat PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue16_compat PRIVATE arpolicy armanifest)
add_test(NAME issue16_compat COMMAND test_issue16_compat)
