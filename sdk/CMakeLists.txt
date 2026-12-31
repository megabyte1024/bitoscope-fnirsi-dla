# SPDX-License-Identifier: MIT

option(BITOSCOPE_SDK_USB "Build USB part of driver SDK, which needs libusb" ON)

if(NOT TARGET CapnProto::capnp)
  include(FetchContent)
  FetchContent_Declare(capnproto
      GIT_REPOSITORY https://github.com/capnproto/capnproto.git
      GIT_TAG 373e61ec89e2359f1c362e9b2eadc552f4779306
      SOURCE_SUBDIR only-download-do-not-add
  )
  FetchContent_MakeAvailable(capnproto)

  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  set(BUILD_TESTING OFF)
  set(WITH_OPENSSL OFF CACHE STRING "")
  set(WITH_ZLIB OFF CACHE STRING "")
  if(BITOSCOPE_LTO AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
  endif()
  add_subdirectory("${capnproto_SOURCE_DIR}/c++" "${capnproto_BINARY_DIR}" EXCLUDE_FROM_ALL)
  unset(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE)
endif()

if(NOT COMMAND bitoscope_enable_warnings)
  function(bitoscope_enable_warnings target)
    set(allow_padding_from_alignas /wd4324)
    target_compile_options(${target} PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4;${allow_padding_from_alignas}>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra;-Wpedantic>
    )
  endfunction()
endif()

add_subdirectory(proto/capnp)
add_subdirectory(proto/driver_capnp)
add_subdirectory(libs/display_text)
add_subdirectory(libs/plugin_ipc)
add_subdirectory(libs/driver_ipc)
add_subdirectory(libs/device_properties)
add_subdirectory(libs/bulk_ring)
add_subdirectory(libs/plugin_ring)
add_subdirectory(libs/driver_ring)
add_subdirectory(libs/plugin_c_sdk)
add_subdirectory(libs/driver_c_sdk)
if(BITOSCOPE_SDK_USB)
  add_subdirectory(libs/driver_usb_sdk)
endif()
