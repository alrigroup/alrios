add_executable(test_issue12_vault_injection test_issue12_vault_injection.c)
target_include_directories(test_issue12_vault_injection PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue12_vault_injection PRIVATE arsupervisor arsdk_app arvault_store)
add_test(NAME issue12_vault_injection COMMAND test_issue12_vault_injection)
