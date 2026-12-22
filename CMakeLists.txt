cmake_minimum_required(VERSION 3.25)
project(mcfabric VERSION 0.0.1 LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(mcfabric STATIC
  source/network/transport/frame_stream.c
  source/network/transport/wire.c
  source/platform/net.c)
target_include_directories(mcfabric PUBLIC source)
target_compile_options(mcfabric PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
if(WIN32)
  target_compile_definitions(mcfabric PUBLIC _WIN32_WINNT=0x0A00)
  target_link_libraries(mcfabric PUBLIC ws2_32)
else()
  target_compile_definitions(mcfabric PUBLIC _POSIX_C_SOURCE=200809L)
endif()

add_executable(mcf-wire source/tools/mcf_wire.c)
target_link_libraries(mcf-wire PRIVATE mcfabric)
target_compile_options(mcf-wire PRIVATE -Wall -Wextra -Wpedantic -Werror)

enable_testing()
add_executable(test-frame-stream tests/unit/test_frame_stream.c)
target_link_libraries(test-frame-stream PRIVATE mcfabric)
add_test(NAME frame_stream COMMAND test-frame-stream)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME wire COMMAND Python3::Interpreter
    ${CMAKE_SOURCE_DIR}/tests/unit/test_wire.py $<TARGET_FILE:mcf-wire>)
  set_tests_properties(wire PROPERTIES TIMEOUT 60)
endif()
