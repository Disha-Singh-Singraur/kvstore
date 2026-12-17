cmake_minimum_required(VERSION 3.16)
project(kvstore VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(KVSTORE_BUILD_TESTS "Build unit tests with Google Test" ON)

add_library(kvstore_lib STATIC
    src/config.cpp
    src/logger.cpp
    src/crc32.cpp
    src/lru.cpp
    src/wal.cpp
    src/store.cpp
    src/protocol.cpp
    src/server.cpp
)

target_include_directories(kvstore_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(kvstore_lib PRIVATE
    -Wall
    -Wextra
    -Werror
)

if(WIN32)
    target_link_libraries(kvstore_lib PUBLIC ws2_32)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(kvstore_lib PUBLIC Threads::Threads)
endif()

add_executable(kvstore src/main.cpp)
target_link_libraries(kvstore PRIVATE kvstore_lib)
target_compile_options(kvstore PRIVATE -Wall -Wextra -Werror)

if(KVSTORE_BUILD_TESTS)
    enable_testing()
    find_package(GTest QUIET)
    if(NOT GTest_FOUND)
        include(FetchContent)
        FetchContent_Declare(
            googletest
            URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip
        )
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
    endif()

    add_executable(kvstore_tests
        tests/unit/test_lru.cpp
        tests/unit/test_wal.cpp
        tests/unit/test_store.cpp
        tests/unit/test_protocol.cpp
    )
    target_link_libraries(kvstore_tests PRIVATE kvstore_lib GTest::gtest_main)
    target_compile_options(kvstore_tests PRIVATE -Wall -Wextra -Werror)
    include(GoogleTest)
    gtest_discover_tests(kvstore_tests)
endif()
