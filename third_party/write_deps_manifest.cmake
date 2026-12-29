# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.30...4.4)

set(_submodules ${BITOSCOPE_DEPS_BUILT_SUBMODULES})

find_program(_git git)
set(_text "# Written by third_party/CMakeLists.txt when the deps build was installed. Do not edit.\n")
string(APPEND _text "# Read by the project build (cmake/BitoscopeDeps.cmake).\n")
string(APPEND _text "set(BITOSCOPE_DEPS_SUBMODULES \"${_submodules}\")\n")
foreach(_sub IN LISTS _submodules)
  set(_unknown "")
  set(_commit "${_unknown}")
  set(_sub_dir "")
  foreach(_root IN LISTS BITOSCOPE_DEPS_SOURCE_DIRS)
    if(NOT _sub_dir AND EXISTS "${_root}/${_sub}")
      set(_sub_dir "${_root}/${_sub}")
    endif()
  endforeach()
  if(_git AND _sub_dir)
    execute_process(
      COMMAND "${_git}" -C "${_sub_dir}" rev-parse HEAD
      OUTPUT_VARIABLE _commit
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
      RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0)
      set(_commit "${_unknown}")
    endif()
  endif()
  string(APPEND _text "set(BITOSCOPE_DEPS_COMMIT_${_sub} \"${_commit}\")\n")
endforeach()

message(STATUS "Writing: ${BITOSCOPE_DEPS_MANIFEST}")
file(WRITE "${BITOSCOPE_DEPS_MANIFEST}" "${_text}")
