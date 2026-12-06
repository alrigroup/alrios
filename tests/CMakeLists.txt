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
