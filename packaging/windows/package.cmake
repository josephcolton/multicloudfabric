# SPDX-License-Identifier: GPL-3.0-or-later
# Gathers the files to install, then makes the Windows installer from them.
# Run by the "installer" target, which sets the variables used here.
set(FOLDER ${BUILD}/package/files)
set(LISTS ${BUILD}/package)
file(REMOVE_RECURSE ${FOLDER})

set(PROGRAM)
foreach(name mcfabric mcfabricd mcfabric-cli)
  file(COPY ${BUILD}/${name}.exe DESTINATION ${FOLDER})
  list(APPEND PROGRAM ${FOLDER}/${name}.exe)
endforeach()
execute_process(COMMAND ${STRIP} ${PROGRAM} COMMAND_ERROR_IS_FATAL ANY)
# If all libraries come from one MSYS2, its package manager knows their versions.
file(REAL_PATH ${QT} qt_folder)
file(REAL_PATH ${COMPILER} compiler_folder)
set(PACMAN)
if(NOT SLIRP AND qt_folder STREQUAL compiler_folder)
  file(REAL_PATH ${COMPILER}/../../usr/bin/pacman.exe PACMAN)
  get_filename_component(environment ${compiler_folder} DIRECTORY)
  get_filename_component(environment ${environment} NAME) # such as ucrt64
endif()
if(SLIRP)
  list(APPEND QT ${SLIRP}/bin)
endif()
set(PLATFORMS qwindows)
include(${SOURCE}/source/gui/copy_qt.cmake)

# Every library must be listed, and its license included.
file(STRINGS ${SOURCE}/packaging/windows/libraries.txt table REGEX "^[^#]")
file(GLOB libraries RELATIVE ${FOLDER} ${FOLDER}/*.dll)
set(notice "MCFabric is free software under the GNU GPL, version 3 or later (LICENSE.txt).
Its source code is in source.zip.

It uses the libraries below. They come from MSYS2, which publishes the source
code of each version at https://repo.msys2.org/mingw/sources/. The full licenses
are in the licenses folder.
")
foreach(library ${libraries})
  set(name)
  foreach(line ${table})
    string(REPLACE "|" ";" row "${line}")
    list(GET row 0 pattern)
    if(library MATCHES "^(${pattern})$")
      list(GET row 1 name)
      list(GET row 2 version)
      list(GET row 3 license)
      list(GET row 4 place)
      break()
    endif()
  endforeach()
  if(NOT name)
    message(FATAL_ERROR "Add ${library} to packaging/windows/libraries.txt")
  endif()
  if(PACMAN)
    execute_process(COMMAND ${CMAKE_COMMAND} -E env LC_ALL=C ${PACMAN} -Qo /${environment}/bin/${library}
      OUTPUT_VARIABLE owner COMMAND_ERROR_IS_FATAL ANY)
    if(NOT owner MATCHES " is owned by [^ ]+ ([^ \r\n]+)")
      message(FATAL_ERROR "The version of ${library} was not found: ${owner}")
    endif()
    set(version ${CMAKE_MATCH_1})
  endif()
  string(APPEND notice "\n${library}\n    ${name} ${version}, ${license}\n")
  set(from)
  string(REPLACE "," ";" places "${place}")
  foreach(root ${SLIRP} ${QT_ROOT} ${COMPILER}/..)
    foreach(folder ${places})
      if(NOT from)
        file(GLOB from ${root}/share/${folder})
      endif()
    endforeach()
  endforeach()
  if(NOT from)
    message(FATAL_ERROR "The license of ${library} was not found: share/${place}")
  endif()
  if(IS_DIRECTORY ${from})
    set(from ${from}/)
  endif()
  file(COPY ${from} DESTINATION ${FOLDER}/licenses/${name})
endforeach()
file(WRITE ${FOLDER}/THIRD-PARTY.txt "${notice}")
configure_file(${SOURCE}/LICENSE ${FOLDER}/LICENSE.txt COPYONLY)

# The GPL asks for the source code to be offered with the program.
file(GLOB_RECURSE sources RELATIVE ${SOURCE} ${SOURCE}/packaging/* ${SOURCE}/source/* ${SOURCE}/tests/*
  ${SOURCE}/docs/*.md ${SOURCE}/docs/examples/* ${SOURCE}/docs/images/*)
list(FILTER sources EXCLUDE REGEX "__pycache__")
list(APPEND sources CMakeLists.txt CMakePresets.json LICENSE README.md)
list(JOIN sources "\n" sources)
file(WRITE ${LISTS}/sources.txt "${sources}\n")
execute_process(COMMAND ${CMAKE_COMMAND} -E tar cf ${FOLDER}/source.zip --format=zip
    --files-from=${LISTS}/sources.txt
  WORKING_DIRECTORY ${SOURCE} COMMAND_ERROR_IS_FATAL ANY)

# The uninstaller deletes these files and no others.
file(GLOB_RECURSE paths LIST_DIRECTORIES true RELATIVE ${FOLDER} ${FOLDER}/*)
list(SORT paths ORDER DESCENDING) # what is in a folder comes before the folder
set(commands)
foreach(path ${paths})
  file(TO_NATIVE_PATH ${path} native)
  if(IS_DIRECTORY ${FOLDER}/${path})
    string(APPEND commands "RMDir \"$INSTDIR\\${native}\"\n")
  else()
    string(APPEND commands "Delete \"$INSTDIR\\${native}\"\n")
  endif()
endforeach()
file(WRITE ${LISTS}/uninstall.nsh "${commands}")

foreach(name FOLDER SOURCE LISTS)
  file(TO_NATIVE_PATH ${${name}} native_${name})
endforeach()
set(output ${BUILD}/MCFabric-${VERSION}-setup.exe)
file(TO_NATIVE_PATH ${output} native_output)
execute_process(COMMAND ${MAKENSIS} -V2 -WX -DVERSION=${VERSION} -DSTAGE=${native_FOLDER}
    -DSOURCE=${native_SOURCE} -DLISTS=${native_LISTS} -DOUTPUT=${native_output}
    ${SOURCE}/packaging/windows/installer.nsi
  COMMAND_ERROR_IS_FATAL ANY)
file(SIZE ${output} size)
math(EXPR size "${size} / 1000000")
message("Made ${output} (${size} MB)")
