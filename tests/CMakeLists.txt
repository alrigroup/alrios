add_executable(test_issue17_pqc test_issue17_pqc.c)
target_include_directories(test_issue17_pqc PRIVATE "${CMAKE_SOURCE_DIR}/include")
target_link_libraries(test_issue17_pqc PRIVATE arpolicy arcrypto OpenSSL::Crypto)
add_test(NAME issue17_pqc COMMAND test_issue17_pqc)
