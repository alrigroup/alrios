if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(test_issue9_isolation test_issue9_isolation.c)
    target_include_directories(test_issue9_isolation PRIVATE
        "${CMAKE_SOURCE_DIR}/include"
    )
    target_link_libraries(test_issue9_isolation PRIVATE
        arsandbox_linux
        arhal
        arhal_isolation
        arsandbox_mounts
    )
    add_test(NAME test_issue9_isolation COMMAND test_issue9_isolation)
endif()
