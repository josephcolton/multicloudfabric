cmake_minimum_required(VERSION 3.21)
project(mcfabric VERSION 0.3.0 LANGUAGES C)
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
  source/common/fat.c
  source/common/ip6.c
  source/common/sha256.c
  source/topology/topology.c
  source/network/dhcp.c
  source/network/egress.c
  source/network/firewall.c
  source/network/fabric.c
  source/network/ipv6.c
  source/network/relay.c
  source/network/replay.c
  source/network/routing.c
  source/network/schedule.c
  source/network/shaper.c
  source/network/tcp.c
  source/network/traffic.c
  source/network/transport/frame_stream.c
  source/network/transport/wire.c
  source/platform/net.c
  source/platform/system_common.c
  source/platform/system_${platform}.c
  source/virtualization/cd.c
  source/virtualization/qmp.c
  source/virtualization/usb.c
  source/virtualization/vm.c
  source/core/lab.c
  source/core/move.c
  source/core/measurements.c)
target_include_directories(mcfabric PUBLIC source)
target_compile_options(mcfabric PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
if(WIN32)
  target_compile_definitions(mcfabric PUBLIC _WIN32_WINNT=0x0A00)
  target_link_libraries(mcfabric PUBLIC ws2_32 bcrypt winmm)
  # A packet can pass many routers in nested calls. Linux gives this much by itself.
  target_link_options(mcfabric PUBLIC -Wl,--stack,8388608)
else()
  target_compile_definitions(mcfabric PUBLIC _POSIX_C_SOURCE=200809L)
  target_link_libraries(mcfabric PUBLIC m)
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

option(MCF_GUI "Build the graphical program, which needs Qt 6" ON)
if(MCF_GUI)
  enable_language(CXX)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_AUTOMOC ON)
  find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Concurrent Test)
  add_library(mcfabric-ui STATIC
    source/gui/cd_dialog.cpp
    source/gui/cloud_catalog.cpp
    source/gui/design.cpp
    source/gui/device_dialog.cpp
    source/gui/drawing.cpp
    source/gui/egress_live.cpp
    source/gui/egress_panel.cpp
    source/gui/event_form.cpp
    source/gui/events_panel.cpp
    source/gui/firewall_panel.cpp
    source/gui/folder_box.cpp
    source/gui/graph.cpp
    source/gui/host_panel.cpp
    source/gui/link_dialog.cpp
    source/gui/link_form.cpp
    source/gui/link_graphs.cpp
    source/gui/link_stats.cpp
    source/gui/main_window.cpp
    source/gui/move_dialog.cpp
    source/gui/name_field.cpp
    source/gui/network_editor.cpp
    source/gui/network_map.cpp
    source/gui/network_page.cpp
    source/gui/networks.cpp
    source/gui/new_network_dialog.cpp
    source/gui/new_vm_dialog.cpp
    source/gui/region_table.cpp
    source/gui/replay_panel.cpp
    source/gui/route_form.cpp
    source/gui/settings_dialog.cpp
    source/gui/snapshot_dialog.cpp
    source/gui/stats_page.cpp
    source/gui/traffic_forms.cpp
    source/gui/traffic_panel.cpp
    source/gui/usb_dialog.cpp
    source/gui/vm_chooser.cpp
    source/gui/vms.cpp)
  target_link_libraries(mcfabric-ui PUBLIC mcfabric Qt6::Widgets Qt6::Concurrent)
  set_source_files_properties(docs/examples/summary-20250202-0000.metrics PROPERTIES QT_RESOURCE_ALIAS measured.metrics)
  qt_add_resources(mcfabric-ui clouds PREFIX /clouds BASE docs/examples FILES
    docs/examples/summary-20250202-0000.metrics
    docs/examples/aws.egress docs/examples/azure.egress docs/examples/gcp.egress)
  qt_add_resources(mcfabric-ui icons PREFIX /icons BASE source/gui/icons FILES
    source/gui/icons/cloud.png source/gui/icons/router.png source/gui/icons/switch.png source/gui/icons/host.png
    source/gui/icons/test.png source/gui/icons/link.png
    source/gui/icons/ping.png source/gui/icons/tcp.png source/gui/icons/trace.png source/gui/icons/routes.png
    source/gui/icons/flows.png source/gui/icons/firewall.png source/gui/icons/replay.png
    source/gui/icons/arp.png source/gui/icons/mac.png
    source/gui/icons/start.png source/gui/icons/shutdown.png source/gui/icons/poweroff.png
    source/gui/icons/settings.png source/gui/icons/more.png source/gui/icons/create.png)
  # A newer Qt may deprecate what an older one still needs, so that is only a warning.
  set(gui_warnings -Wall -Wextra -Werror -Wno-error=deprecated-declarations)
  target_compile_options(mcfabric-ui PRIVATE ${gui_warnings})
  target_compile_definitions(mcfabric-ui PRIVATE MCF_VERSION="${PROJECT_VERSION}")
  add_executable(mcfabric-gui WIN32 source/gui/main.cpp)
  set_target_properties(mcfabric-gui PROPERTIES OUTPUT_NAME mcfabric)
  add_executable(test-gui tests/gui/test_gui.cpp)
  target_link_libraries(test-gui PRIVATE Qt6::Test)
  target_compile_definitions(test-gui PRIVATE EXAMPLES="${CMAKE_SOURCE_DIR}/docs/examples")
  add_dependencies(test-gui mcfabric-gui mcfabricd) # both programs copy the same libraries
  # Parts that can run at the same time. The first two need the VM that newVmForm makes.
  add_test(NAME gui_network COMMAND test-gui - newVmForm network)
  add_test(NAME gui_forms COMMAND test-gui - newVmForm newNetworkForm design ipv6 editor library moveFolder usb cd traffic egress rememberPage)
  add_test(NAME gui_live COMMAND test-gui - cloud failures events routes firewall)
  add_test(NAME gui_vlans COMMAND test-gui - disks folders snapshots vlans replay)
  set_tests_properties(gui_network gui_forms gui_live gui_vlans PROPERTIES TIMEOUT 120 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_FORCE_STDERR_LOGGING=1")
  foreach(program mcfabric-gui test-gui)
    target_link_libraries(${program} PRIVATE mcfabric-ui)
    target_compile_options(${program} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${gui_warnings}>")
    if(WIN32)
      if(program STREQUAL "mcfabric-gui")
        configure_file(packaging/windows/mcfabric.rc.in mcfabric.rc @ONLY)
        target_sources(${program} PRIVATE ${CMAKE_BINARY_DIR}/mcfabric.rc)
      else()
        target_sources(${program} PRIVATE source/cli/windows.rc)
      endif()
      add_custom_command(TARGET ${program} POST_BUILD COMMAND ${CMAKE_COMMAND}
        -DPROGRAM=$<TARGET_FILE:${program}> -DFOLDER=${CMAKE_BINARY_DIR}
        -DQT=$<TARGET_FILE_DIR:Qt6::Core> -DCOMPILER=${compiler_folder}
        -DPLUGINS=${QT6_INSTALL_PREFIX}/${QT6_INSTALL_PLUGINS}
        -P ${CMAKE_SOURCE_DIR}/source/gui/copy_qt.cmake VERBATIM)
    endif()
  endforeach()
  find_program(MAKENSIS makensis)
  if(WIN32 AND MAKENSIS)
    add_custom_target(installer COMMAND ${CMAKE_COMMAND}
      -DVERSION=${PROJECT_VERSION} -DSOURCE=${CMAKE_SOURCE_DIR} -DBUILD=${CMAKE_BINARY_DIR}
      -DQT=$<TARGET_FILE_DIR:Qt6::Core> -DQT_ROOT=${QT6_INSTALL_PREFIX}
      -DPLUGINS=${QT6_INSTALL_PREFIX}/${QT6_INSTALL_PLUGINS} -DSLIRP=${MCF_SLIRP_ROOT}
      -DCOMPILER=${compiler_folder} -DSTRIP=${CMAKE_STRIP} -DMAKENSIS=${MAKENSIS}
      -P ${CMAKE_SOURCE_DIR}/packaging/windows/package.cmake VERBATIM)
    add_dependencies(installer mcfabric-gui mcfabricd mcfabric-cli)
  endif()
endif()
add_executable(test-frame-stream tests/unit/test_frame_stream.c)
target_link_libraries(test-frame-stream PRIVATE mcfabric)
add_test(NAME frame_stream COMMAND test-frame-stream)

foreach(name topology fabric ipv6 streams6 traffic egress relay replay schedule firewall vlan)
  add_executable(test-${name} tests/unit/test_${name}.c)
  target_link_libraries(test-${name} PRIVATE mcfabric)
  add_test(NAME ${name} COMMAND test-${name} ${CMAKE_SOURCE_DIR}/docs/examples)
endforeach()

add_executable(test-long-folder tests/unit/test_long_folder.c)
target_link_libraries(test-long-folder PRIVATE mcfabric)
add_dependencies(test-long-folder mcfabricd)
add_test(NAME long_folder COMMAND test-long-folder)
add_executable(test-move tests/unit/test_move.c)
target_link_libraries(test-move PRIVATE mcfabric)
add_dependencies(test-move mcfabricd)
add_test(NAME move COMMAND test-move)
add_executable(test-usb tests/unit/test_usb.c)
target_link_libraries(test-usb PRIVATE mcfabric)
if(WIN32)
  target_sources(test-usb PRIVATE source/cli/windows.rc) # for names with accents
endif()
add_test(NAME usb COMMAND test-usb)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME wire COMMAND Python3::Interpreter
    ${CMAKE_SOURCE_DIR}/tests/unit/test_wire.py $<TARGET_FILE:mcf-wire>)
  set_tests_properties(wire PROPERTIES TIMEOUT 60)
endif()
