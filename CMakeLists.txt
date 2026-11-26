cmake_minimum_required(VERSION 3.15)
project(ProductionEngine VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- Compiler options -------------------------------------------------------
if(MSVC)
    # /utf-8 is mandatory: source files contain UTF-8 comments and MSVC would
    # otherwise interpret them with the system code page (936) and mis-parse.
    add_compile_options(/W4 /utf-8)
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /O2")
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O2")
endif()

# --- Dependencies -----------------------------------------------------------
find_package(Threads REQUIRED)

# Python is optional. When development files are present the engine can run
# .py business scripts; without them the engine still builds and reports a
# clear error when a script is invoked.
find_package(Python3 COMPONENTS Interpreter Development)

include_directories(
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)

# --- Sources ----------------------------------------------------------------
set(SOURCES
    src/main.cpp

    src/core/server.cpp
    src/core/connection.cpp
    src/core/connection_pool.cpp
    src/core/http_parser.cpp
    src/core/types.cpp
    src/core/json.cpp
    src/core/config.cpp

    src/concurrency/thread_pool.cpp

    src/script_engine/script_manager.cpp

    src/governance/service_registry.cpp
    src/governance/health_checker.cpp
    src/governance/circuit_breaker.cpp

    src/security/authenticator.cpp
    src/security/input_validator.cpp
    src/security/rate_limiter.cpp
    src/security/sha256.cpp

    src/observability/logger.cpp
    src/observability/metrics.cpp
)

add_executable(engine ${SOURCES})

target_link_libraries(engine Threads::Threads)

if(Python3_FOUND)
    target_link_libraries(engine ${Python3_LIBRARIES})
    target_include_directories(engine PRIVATE ${Python3_INCLUDE_DIRS})
    target_compile_definitions(engine PRIVATE HAVE_PYTHON)
    message(STATUS "Python ${Python3_VERSION} found - script support enabled")
else()
    message(STATUS "Python not found - script support disabled")
endif()

if(WIN32)
    target_link_libraries(engine ws2_32)
endif()

# --- Self-test executable ---------------------------------------------------
enable_testing()

set(TEST_SOURCES
    tests/selftest.cpp



    src/core/types.cpp
    src/core/json.cpp
    src/core/http_parser.cpp
    src/core/connection.cpp
    src/core/connection_pool.cpp
    src/core/config.cpp
    src/core/server.cpp

    src/concurrency/thread_pool.cpp

    src/script_engine/script_manager.cpp

    src/governance/circuit_breaker.cpp
    src/governance/health_checker.cpp
    src/governance/service_registry.cpp

    src/security/sha256.cpp
    src/security/rate_limiter.cpp
    src/security/input_validator.cpp
    src/security/authenticator.cpp

    src/observability/logger.cpp
    src/observability/metrics.cpp
)

add_executable(engine_tests ${TEST_SOURCES})
target_link_libraries(engine_tests Threads::Threads)
target_include_directories(engine_tests PRIVATE ${CMAKE_SOURCE_DIR}/include)

if(Python3_FOUND)
    target_link_libraries(engine_tests ${Python3_LIBRARIES})
    target_include_directories(engine_tests PRIVATE ${Python3_INCLUDE_DIRS})
    target_compile_definitions(engine_tests PRIVATE HAVE_PYTHON)
endif()

if(WIN32)
    target_link_libraries(engine_tests ws2_32)
endif()

# --- Performance Benchmark -------------------------------------------------------
add_executable(engine_perf tests/perf_test.cpp)
target_link_libraries(engine_perf Threads::Threads)
target_include_directories(engine_perf PRIVATE ${CMAKE_SOURCE_DIR}/include)
if(WIN32)
    target_link_libraries(engine_perf ws2_32)
endif()

# --- Google Benchmark -----------------------------------------------------------
# ...

# We use a simple manual check for the benchmark library. 
# In a real CI environment, this would be a find_package call.
option(ENABLE_BENCHMARK "Build benchmarks" OFF)
if(ENABLE_BENCHMARK)
    add_executable(engine_benchmark tests/benchmark_server.cpp)
    target_link_libraries(engine_benchmark 
        benchmark::benchmark 
        Threads::Threads 
        $<$<PLATFORM_ID:Windows>:ws2_32>
    )
    message(STATUS "Benchmark target engine_benchmark enabled")
endif()

add_test(NAME unit COMMAND engine_tests)


# --- Installation -----------------------------------------------------------
install(TARGETS engine DESTINATION bin)
install(DIRECTORY config/ DESTINATION etc/engine)
install(DIRECTORY scripts/ DESTINATION share/engine/scripts)