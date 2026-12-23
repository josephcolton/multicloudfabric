# Windows looks for libraries next to the program, so this copies them there.
if(NOT PLATFORMS)
  set(PLATFORMS qwindows qoffscreen) # tests use qoffscreen
endif()
set(modules ${FOLDER}/styles/qmodernwindowsstyle.dll)
foreach(name ${PLATFORMS})
  file(COPY ${PLUGINS}/platforms/${name}.dll DESTINATION ${FOLDER}/platforms)
  list(APPEND modules ${FOLDER}/platforms/${name}.dll)
endforeach()
file(COPY ${PLUGINS}/styles/qmodernwindowsstyle.dll DESTINATION ${FOLDER}/styles)
file(GET_RUNTIME_DEPENDENCIES
  EXECUTABLES ${PROGRAM}
  MODULES ${modules}
  DIRECTORIES ${QT} ${COMPILER}
  RESOLVED_DEPENDENCIES_VAR found
  UNRESOLVED_DEPENDENCIES_VAR missing
  CONFLICTING_DEPENDENCIES_PREFIX twice
  PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
  POST_EXCLUDE_REGEXES "[/\\\\][Ww][Ii][Nn][Dd][Oo][Ww][Ss][/\\\\]")
if(missing)
  message(FATAL_ERROR "These libraries were not found: ${missing}")
endif()
foreach(name ${twice_FILENAMES}) # prefer the compiler's own
  find_file(copy_of_${name} ${name} PATHS ${COMPILER} ${QT} NO_DEFAULT_PATH REQUIRED)
  list(APPEND found ${copy_of_${name}})
endforeach()
foreach(library ${found})
  get_filename_component(from ${library} DIRECTORY)
  if(NOT from STREQUAL FOLDER)
    file(COPY ${library} DESTINATION ${FOLDER})
  endif()
endforeach()
