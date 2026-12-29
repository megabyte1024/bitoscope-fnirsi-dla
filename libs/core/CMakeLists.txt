# SPDX-License-Identifier: MIT

add_library(bitoscope_wait_guard STATIC
    wait_guard.cpp
)

target_include_directories(bitoscope_wait_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_features(bitoscope_wait_guard PUBLIC cxx_std_23)
bitoscope_enable_warnings(bitoscope_wait_guard)

add_library(bitoscope_plugin_host STATIC
    connection_link.cpp
    device_watcher.cpp
    pipe_driver_host.cpp
    plugin_connection.cpp
    plugin_link.cpp
    plugin_process.cpp
)

target_include_directories(bitoscope_plugin_host PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

find_package(Threads REQUIRED)
target_link_libraries(bitoscope_plugin_host
    PUBLIC bitoscope_plugin_ipc bitoscope_cpu_placement bitoscope_wait_guard
    PRIVATE Threads::Threads bitoscope_display_text bitoscope_driver_ipc
)

target_compile_features(bitoscope_plugin_host PUBLIC cxx_std_23)
bitoscope_enable_warnings(bitoscope_plugin_host)

add_library(bitoscope_pipe_clients STATIC
    la_pipe_client.cpp
    siggen_pipe_client.cpp
    firmware_update_pipe_client.cpp
)

target_include_directories(bitoscope_pipe_clients PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(bitoscope_pipe_clients PUBLIC bitoscope_driver_ipc PRIVATE bitoscope_display_text)

target_compile_features(bitoscope_pipe_clients PUBLIC cxx_std_23)
bitoscope_enable_warnings(bitoscope_pipe_clients)
