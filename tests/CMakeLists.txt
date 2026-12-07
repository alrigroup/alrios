add_executable(test_issue10_arapp_standard test_issue10_arapp_standard.c)
target_include_directories(test_issue10_arapp_standard PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue10_arapp_standard PRIVATE armanifest OpenSSL::Crypto)
add_test(NAME issue10_arapp_standard COMMAND test_issue10_arapp_standard)
