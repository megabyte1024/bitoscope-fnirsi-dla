# SPDX-License-Identifier: MIT

add_library(bitoscope_bulk_ring STATIC
    bulk_ring.cpp
    bulk_ring.h
    ring_objects.h
)
if(WIN32)
  target_sources(bitoscope_bulk_ring PRIVATE ring_objects_win32.cpp)
else()
  target_sources(bitoscope_bulk_ring PRIVATE ring_objects_posix.cpp)
endif()

target_include_directories(bitoscope_bulk_ring PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(bitoscope_bulk_ring PRIVATE bitoscope_display_text)
target_compile_features(bitoscope_bulk_ring PUBLIC cxx_std_23)
bitoscope_enable_warnings(bitoscope_bulk_ring)

if(UNIX AND NOT APPLE)
  target_link_libraries(bitoscope_bulk_ring PRIVATE rt)
endif()
