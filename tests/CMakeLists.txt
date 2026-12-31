# Tests are written with assert(); keep assertions active even in Release
# builds (CMAKE_C_FLAGS_RELEASE defines NDEBUG). Otherwise -Werror turns the
# now-unused test variables into build failures and the checks never run.
add_compile_options(-UNDEBUG)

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
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND ALRIOS_IS_SANITIZER_BUILD)
    set(TEST_ISSUE15_CRASHER_BIN "${CMAKE_BINARY_DIR}/tests/test_issue15_crasher")
    add_custom_command(
        OUTPUT "${TEST_ISSUE15_CRASHER_BIN}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/tests"
        COMMAND ${CMAKE_C_COMPILER} -O2 -std=c11 -Wall -Wextra -Werror
            "${CMAKE_CURRENT_SOURCE_DIR}/test_issue15_crasher.c"
            -o "${TEST_ISSUE15_CRASHER_BIN}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/test_issue15_crasher.c"
        COMMENT "Building unsanitized minimal crasher ELF for Landlock/seccomp test"
    )
    add_custom_target(test_issue15_crasher ALL DEPENDS "${TEST_ISSUE15_CRASHER_BIN}")
else()
    add_executable(test_issue15_crasher test_issue15_crasher.c)
    set_target_properties(test_issue15_crasher PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
    )
    set(TEST_ISSUE15_CRASHER_BIN "$<TARGET_FILE:test_issue15_crasher>")
endif()
add_executable(test_issue15_crash_watchdog test_issue15_crash_watchdog.c)
add_dependencies(test_issue15_crash_watchdog test_issue15_crasher)
target_compile_definitions(test_issue15_crash_watchdog PRIVATE
    TEST_ISSUE15_CRASHER_PATH="${TEST_ISSUE15_CRASHER_BIN}"
)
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
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(test_issue9_isolation test_issue9_isolation.c)
    target_include_directories(test_issue9_isolation PRIVATE
        "${CMAKE_SOURCE_DIR}/include"
    )
    target_link_libraries(test_issue9_isolation PRIVATE
        arsandbox_linux
        arhal
        arsandbox_mounts
    )
    add_test(NAME test_issue9_isolation COMMAND test_issue9_isolation)
endif()
add_executable(test_issue11_app_data test_issue11_app_data.c)
target_include_directories(test_issue11_app_data PRIVATE "${CMAKE_SOURCE_DIR}/include")
target_link_libraries(test_issue11_app_data PRIVATE arsdk_app)
add_test(NAME issue11_app_data COMMAND test_issue11_app_data)
add_executable(test_issue12_vault_injection test_issue12_vault_injection.c)
target_include_directories(test_issue12_vault_injection PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue12_vault_injection PRIVATE arsupervisor arsdk_app arvault_store)
add_test(NAME issue12_vault_injection COMMAND test_issue12_vault_injection)
add_executable(test_issue14_egress_firewall test_issue14_egress_firewall.c)
target_include_directories(test_issue14_egress_firewall PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue14_egress_firewall PRIVATE arsandbox_linux armanifest)
add_test(NAME issue14_egress_firewall COMMAND test_issue14_egress_firewall)
add_executable(test_issue10_arapp_standard test_issue10_arapp_standard.c)
target_include_directories(test_issue10_arapp_standard PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue10_arapp_standard PRIVATE armanifest OpenSSL::Crypto)
add_test(NAME issue10_arapp_standard COMMAND test_issue10_arapp_standard)
add_executable(test_issue7_arapp_v2_memfd test_issue7_arapp_v2_memfd.c)
target_include_directories(test_issue7_arapp_v2_memfd PRIVATE "${CMAKE_SOURCE_DIR}/include")
target_link_libraries(test_issue7_arapp_v2_memfd PRIVATE armemloader arpackage OpenSSL::Crypto)
add_test(NAME issue7_arapp_v2_memfd COMMAND test_issue7_arapp_v2_memfd)
add_executable(test_issue8_aot_ipc test_issue8_aot_ipc.c)
target_include_directories(test_issue8_aot_ipc PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue8_aot_ipc PRIVATE armanifest arkernel)
add_test(NAME issue8_aot_ipc COMMAND test_issue8_aot_ipc)
add_executable(test_issue13_trace_id test_issue13_trace_id.c)
target_include_directories(test_issue13_trace_id PRIVATE "${CMAKE_SOURCE_DIR}/include")
target_link_libraries(test_issue13_trace_id PRIVATE arlog)
add_test(NAME issue13_trace_id COMMAND test_issue13_trace_id)
add_executable(test_issue16_compat test_issue16_compat.c)
target_include_directories(test_issue16_compat PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue16_compat PRIVATE arpolicy armanifest)
add_test(NAME issue16_compat COMMAND test_issue16_compat)
add_executable(test_node_runtime test_node_runtime.c)
target_include_directories(test_node_runtime PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/archive"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_node_runtime PRIVATE arsupervisor arhal ararchive OpenSSL::Crypto)
add_test(NAME node_runtime_spawn COMMAND test_node_runtime)
add_executable(test_runtime_resolve test_runtime_resolve.c)
target_include_directories(test_runtime_resolve PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/platform/core"
)
target_link_libraries(test_runtime_resolve PRIVATE arsupervisor arhal)
add_test(NAME runtime_resolve COMMAND test_runtime_resolve)
add_executable(test_issue17_pqc test_issue17_pqc.c)
target_include_directories(test_issue17_pqc PRIVATE "${CMAKE_SOURCE_DIR}/include")
target_link_libraries(test_issue17_pqc PRIVATE arpolicy arcrypto OpenSSL::Crypto)
add_test(NAME issue17_pqc COMMAND test_issue17_pqc)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(test_sdd_hal_io test_sdd_hal_io.c)
    target_include_directories(test_sdd_hal_io PRIVATE "${CMAKE_SOURCE_DIR}/include")
    target_link_libraries(test_sdd_hal_io PRIVATE arhal OpenSSL::SSL OpenSSL::Crypto pthread)
    add_test(NAME sdd_hal_io COMMAND test_sdd_hal_io)

    add_executable(test_vault_node_hotreload_rust_sec test_vault_node_hotreload_rust_sec.c)
    target_include_directories(test_vault_node_hotreload_rust_sec PRIVATE
        "${CMAKE_SOURCE_DIR}/include"
        "${CMAKE_SOURCE_DIR}/src/libraries/archive"
        "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
    )
    target_link_libraries(test_vault_node_hotreload_rust_sec PRIVATE
        arsupervisor arhal ararchive arvault_store OpenSSL::Crypto
    )
    add_test(NAME vault_node_hotreload_rust_sec COMMAND test_vault_node_hotreload_rust_sec)
endif()
