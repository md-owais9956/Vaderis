cmake_minimum_required(VERSION 3.16)

project(Vaderis
    VERSION 1.0.0
    DESCRIPTION "Educational Redis-inspired in-memory key-value database"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(VADERIS_BUILD_TESTS "Build unit tests and register integration tests" ON)
option(VADERIS_BUILD_BENCHMARKS "Build the benchmark client" ON)
option(VADERIS_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(VADERIS_STATIC_RUNTIME "Statically link the C++ runtime (MinGW/GCC)" OFF)

find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# Shared compiler settings
# ---------------------------------------------------------------------------
add_library(vaderis_options INTERFACE)
target_compile_definitions(vaderis_options INTERFACE
    VADERIS_VERSION="${PROJECT_VERSION}")

if(MSVC)
    target_compile_options(vaderis_options INTERFACE /W4 /permissive- /utf-8 /EHsc)
    if(VADERIS_WARNINGS_AS_ERRORS)
        target_compile_options(vaderis_options INTERFACE /WX)
    endif()
else()
    target_compile_options(vaderis_options INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast)
    if(VADERIS_WARNINGS_AS_ERRORS)
        target_compile_options(vaderis_options INTERFACE -Werror)
    endif()
endif()

if(WIN32)
    target_compile_definitions(vaderis_options INTERFACE WIN32_LEAN_AND_MEAN NOMINMAX)
    if(MSVC)
        # fopen/strerror/getenv are used deliberately and portably.
        target_compile_definitions(vaderis_options INTERFACE _CRT_SECURE_NO_WARNINGS)
    endif()
endif()

if(VADERIS_STATIC_RUNTIME AND NOT MSVC)
    target_link_options(vaderis_options INTERFACE -static-libstdc++ -static-libgcc)
endif()

# ---------------------------------------------------------------------------
# Core library: everything except the entry points
# ---------------------------------------------------------------------------
add_library(vaderis_core STATIC
    src/core/config.cpp
    src/core/logger.cpp
    src/core/shutdown_signal.cpp
    src/network/socket.cpp
    src/network/tcp_server.cpp
    src/protocol/resp_parser.cpp
    src/protocol/resp_writer.cpp
    src/protocol/resp_reply.cpp
    src/database/keyspace.cpp
    src/database/database.cpp
    src/database/expiration_sweeper.cpp
    src/database/glob.cpp
    src/commands/command_table.cpp
    src/commands/dispatcher.cpp
    src/commands/command_utils.cpp
    src/commands/key_commands.cpp
    src/commands/string_commands.cpp
    src/commands/list_commands.cpp
    src/commands/set_commands.cpp
    src/commands/hash_commands.cpp
    src/commands/server_commands.cpp
    src/persistence/crc32.cpp
    src/persistence/snapshot.cpp
    src/persistence/file_io.cpp
    src/persistence/snapshot_manager.cpp
    src/server/resp_connection.cpp
    src/server/application.cpp
)
target_include_directories(vaderis_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(vaderis_core
    PUBLIC Threads::Threads vaderis_options)
if(WIN32)
    target_link_libraries(vaderis_core PUBLIC ws2_32)
endif()

add_executable(vaderis-server src/main.cpp)
target_link_libraries(vaderis-server PRIVATE vaderis_core)

add_executable(vaderis-cli src/tools/vaderis_cli.cpp)
target_link_libraries(vaderis-cli PRIVATE vaderis_core)

if(VADERIS_BUILD_BENCHMARKS)
    add_executable(vaderis-benchmark benchmarks/vaderis_benchmark.cpp)
    target_link_libraries(vaderis-benchmark PRIVATE vaderis_core)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(VADERIS_BUILD_TESTS)
    enable_testing()

    add_executable(vaderis-unit-tests
        tests/unit/test_main.cpp
        tests/unit/test_resp.cpp
        tests/unit/test_glob.cpp
        tests/unit/test_keyspace.cpp
        tests/unit/test_commands.cpp
        tests/unit/test_snapshot.cpp
        tests/unit/test_config.cpp
    )
    target_include_directories(vaderis-unit-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
    target_link_libraries(vaderis-unit-tests PRIVATE vaderis_core)
    add_test(NAME unit COMMAND vaderis-unit-tests)
    set_tests_properties(unit PROPERTIES LABELS unit)

    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME integration
            COMMAND ${Python3_EXECUTABLE} -m unittest discover
                    -s ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration -t ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration -v)
        set_tests_properties(integration PROPERTIES
            LABELS integration
            TIMEOUT 600
            ENVIRONMENT "VADERIS_SERVER_BIN=$<TARGET_FILE:vaderis-server>;VADERIS_CLI_BIN=$<TARGET_FILE:vaderis-cli>")
    else()
        message(STATUS "Python 3 not found: integration tests are not registered with CTest")
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS vaderis-server vaderis-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
