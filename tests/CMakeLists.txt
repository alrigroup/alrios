add_executable(test_issue14_egress_firewall test_issue14_egress_firewall.c)
target_include_directories(test_issue14_egress_firewall PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/src/libraries/manifest"
)
target_link_libraries(test_issue14_egress_firewall PRIVATE arsandbox_linux armanifest)
add_test(NAME issue14_egress_firewall COMMAND test_issue14_egress_firewall)
