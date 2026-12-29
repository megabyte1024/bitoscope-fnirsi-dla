# SPDX-License-Identifier: MIT

add_library(bitoscope_display_text STATIC
    display_text.cpp
    display_text.h
    numbers_as_text.cpp
    numbers_as_text.h
    path_text.cpp
    path_text.h
)

target_include_directories(bitoscope_display_text PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(bitoscope_display_text PUBLIC cxx_std_23)
target_compile_options(bitoscope_display_text PUBLIC $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
bitoscope_enable_warnings(bitoscope_display_text)
