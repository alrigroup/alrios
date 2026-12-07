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
add_executable(test_issue15_crash_watchdog test_issue15_crash_watchdog.c)
target_include_directories(test_issue15_crash_watchdog PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue15_crash_watchdog PRIVATE
    arsupervisor
    arhal
)
set_target_properties(test_issue15_crash_watchdog PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
)
add_test(NAME test_issue15_crash_watchdog COMMAND test_issue15_crash_watchdog)
