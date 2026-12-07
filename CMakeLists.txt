cmake_minimum_required(VERSION 3.10)
project(ALRIOS VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /WX)
    add_compile_definitions(WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE _WINSOCK_DEPRECATED_NO_WARNINGS strcasecmp=_stricmp strncasecmp=_strnicmp strtok_r=strtok_s getcwd=_getcwd chdir=_chdir)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -Werror -Wstrict-prototypes)
    add_compile_definitions(_POSIX_C_SOURCE=200809L _GNU_SOURCE)
    if(WIN32)
        add_compile_definitions(WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE _WINSOCK_DEPRECATED_NO_WARNINGS strcasecmp=_stricmp strncasecmp=_strnicmp strtok_r=strtok_s getcwd=_getcwd chdir=_chdir)
    endif()
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/arcore")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/arcore")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/arcore")

find_package(OpenSSL REQUIRED)
if(WIN32)
    # OpenSSL on Windows depends on ws2_32 and crypt32
    if(TARGET OpenSSL::Crypto)
        target_link_libraries(OpenSSL::Crypto INTERFACE ws2_32 crypt32)
    endif()
endif()
find_package(Threads REQUIRED)

include(cmake/CryptoProviders.cmake)

add_subdirectory(src)

enable_testing()
add_subdirectory(tests)
