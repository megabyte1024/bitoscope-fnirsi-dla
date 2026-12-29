# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.30...4.4)

project(bitoscope_fnirsi_dla VERSION 0.6.0 LANGUAGES CXX)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/private/CMakeLists.txt")
  set(BITOSCOPE_PRIVATE_TREE ON)
  enable_testing()
else()
  set(BITOSCOPE_PRIVATE_TREE OFF)
endif()

include(cmake/BitoscopeDeps.cmake)

include(cmake/BitoscopeOwnTargetWarnings.cmake)

include(cmake/BitoscopeUtf8CodePage.cmake)

include(cmake/BitoscopeInstallPlugins.cmake)

include(cmake/BitoscopeBuildJobs.cmake)

include(cmake/BitoscopeOptimization.cmake)

find_package(Threads REQUIRED)

function(bitoscope_enable_warnings target)
  set(allow_padding_from_alignas /wd4324)
  target_compile_options(${target} PRIVATE
      $<$<CXX_COMPILER_ID:MSVC>:/W4;${allow_padding_from_alignas}>
      $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra;-Wpedantic>
  )
endfunction()

get_property(BITOSCOPE_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(BITOSCOPE_MULTI_CONFIG)
  set(BITOSCOPE_DRIVER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
else()
  set(BITOSCOPE_DRIVER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin")
endif()

function(bitoscope_driver_executable target)
  set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${BITOSCOPE_DRIVER_OUTPUT_DIR}")
endfunction()

cmake_language(DEFER CALL bitoscope_enable_warnings_on_own_targets "${CMAKE_SOURCE_DIR}")
cmake_language(DEFER CALL bitoscope_optimize_own_targets "${CMAKE_SOURCE_DIR}")
cmake_language(DEFER CALL bitoscope_use_utf8_in_own_programs "${CMAKE_SOURCE_DIR}")

add_subdirectory(proto/capnp)
add_subdirectory(proto/driver_capnp)
add_subdirectory(libs/display_text)
add_subdirectory(libs/console_code_page)
add_subdirectory(libs/plugin_ipc)
add_subdirectory(libs/driver_ipc)
add_subdirectory(libs/device_properties)
add_subdirectory(libs/bulk_ring)
add_subdirectory(libs/plugin_ring)
add_subdirectory(libs/driver_ring)
add_subdirectory(libs/plugin_c_sdk)
add_subdirectory(libs/driver_c_sdk)
add_subdirectory(libs/driver_usb_sdk)
add_subdirectory(libs/cpu_placement)
add_subdirectory(libs/core)
add_subdirectory(cli)
add_subdirectory(drivers/fnirsi_dla)

bitoscope_install_plugins("${BITOSCOPE_DRIVER_OUTPUT_DIR}" drivers fnirsi_dla)

if(BITOSCOPE_PRIVATE_TREE)
  add_subdirectory(private)
endif()
