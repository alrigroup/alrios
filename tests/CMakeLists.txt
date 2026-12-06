add_executable(test_issue6_entrypoint_sha256 test_issue6_entrypoint_sha256.c)
target_include_directories(test_issue6_entrypoint_sha256 PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/archive"
)
target_link_libraries(test_issue6_entrypoint_sha256 PRIVATE
    arsupervisor
    ararchive
    arpackage
    OpenSSL::Crypto
)
add_test(NAME issue6_entrypoint_sha256 COMMAND test_issue6_entrypoint_sha256)
