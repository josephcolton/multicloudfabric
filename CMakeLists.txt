cmake_minimum_required(VERSION 3.25)
project(mcfabric VERSION 0.0.1 LANGUAGES C)
if(WIN32)
  enable_language(RC)
  set(platform windows)
else()
  set(platform posix)
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(mcfabric STATIC
  source/common/sha256.c
  source/topology/topology.c
  source/network/dhcp.c
  source/network/fabric.c
  source/network/shaper.c
  source/network/transport/frame_stream.c
  source/network/transport/wire.c
  source/platform/net.c
  source/platform/system_common.c
  source/platform/system_${platform}.c
  source/virtualization/qmp.c
  source/virtualization/vm.c
  source/core/lab.c)
target_include_directories(mcfabric PUBLIC source)
target_compile_options(mcfabric PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
if(WIN32)
  target_compile_definitions(mcfabric PUBLIC _WIN32_WINNT=0x0A00)
  target_link_libraries(mcfabric PUBLIC ws2_32 bcrypt winmm)
else()
  target_compile_definitions(mcfabric PUBLIC _POSIX_C_SOURCE=200809L)
endif()

add_executable(mcf-wire source/tools/mcf_wire.c)
target_link_libraries(mcf-wire PRIVATE mcfabric)
target_compile_options(mcf-wire PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(mcfabric-cli source/cli/main.c)
if(WIN32)
  target_sources(mcfabric-cli PRIVATE source/cli/windows.rc)
endif()
target_link_libraries(mcfabric-cli PRIVATE mcfabric)
target_compile_options(mcfabric-cli PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Wpedantic -Werror>)

# libslirp gives networks internet access.
set(MCF_SLIRP_ROOT "" CACHE PATH "Folder holding libslirp's include, lib and bin folders")
find_path(SLIRP_INCLUDE slirp/libslirp.h HINTS ${MCF_SLIRP_ROOT}/include REQUIRED)
find_library(SLIRP_LIBRARY NAMES slirp HINTS ${MCF_SLIRP_ROOT}/lib REQUIRED)
add_executable(mcfabricd source/daemon/main.c source/network/nat.c)
target_include_directories(mcfabricd SYSTEM PRIVATE ${SLIRP_INCLUDE})
target_link_libraries(mcfabricd PRIVATE mcfabric ${SLIRP_LIBRARY})
target_compile_options(mcfabricd PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Werror)
if(WIN32)
  target_sources(mcfabricd PRIVATE source/cli/windows.rc)
  # Windows looks for libraries next to the program.
  get_filename_component(compiler_folder ${CMAKE_C_COMPILER} DIRECTORY)
  foreach(name libslirp-0 libglib-2.0-0 libpcre2-8-0 libintl-8 libiconv-2)
    find_file(DLL_${name} ${name}.dll HINTS ${MCF_SLIRP_ROOT}/bin ${compiler_folder}
              NO_DEFAULT_PATH REQUIRED)
    configure_file(${DLL_${name}} ${CMAKE_BINARY_DIR}/${name}.dll COPYONLY)
  endforeach()
endif()

enable_testing()
add_executable(test-frame-stream tests/unit/test_frame_stream.c)
target_link_libraries(test-frame-stream PRIVATE mcfabric)
add_test(NAME frame_stream COMMAND test-frame-stream)

foreach(name topology fabric)
  add_executable(test-${name} tests/unit/test_${name}.c)
  target_link_libraries(test-${name} PRIVATE mcfabric)
  add_test(NAME ${name} COMMAND test-${name} ${CMAKE_SOURCE_DIR}/docs/examples)
endforeach()

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME wire COMMAND Python3::Interpreter
    ${CMAKE_SOURCE_DIR}/tests/unit/test_wire.py $<TARGET_FILE:mcf-wire>)
  set_tests_properties(wire PROPERTIES TIMEOUT 60)
endif()
