cmake_minimum_required(VERSION 3.16)
project(scrabble_bot LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(QUACKLE_ROOT "/home/ubuntu/repos/quackle" CACHE PATH "Quackle source tree with its Release build in build/")

set(QUACKLE_LIBRARY "${QUACKLE_ROOT}/build/libquackle/libquackle.a")
if(NOT EXISTS "${QUACKLE_LIBRARY}")
    message(FATAL_ERROR "Build Quackle's libquackle target first: ${QUACKLE_LIBRARY} not found")
endif()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
add_executable(scrabble-bench src/bench.cpp src/bot.cpp "${QUACKLE_ROOT}/test/trademarkedboards.cpp")
target_include_directories(scrabble-bench SYSTEM PRIVATE "${QUACKLE_ROOT}" "${QUACKLE_ROOT}/test")
target_compile_definitions(scrabble-bench PRIVATE QUACKLE_ROOT="${QUACKLE_ROOT}")
target_compile_options(scrabble-bench PRIVATE -O3 -march=native)
target_link_libraries(scrabble-bench PRIVATE "${QUACKLE_LIBRARY}" Threads::Threads)

include(CTest)
if(BUILD_TESTING)
    add_test(NAME paired_benchmark COMMAND "${CMAKE_COMMAND}"
        "-DBENCH=$<TARGET_FILE:scrabble-bench>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/bench.cmake")
endif()
