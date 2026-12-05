# SPDX-License-Identifier: MIT

find_package(Threads REQUIRED)

add_library(fnirsi_protocol STATIC fnirsi_protocol.cpp)
target_include_directories(fnirsi_protocol PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fnirsi_protocol PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_protocol)

add_library(fnirsi_halt_crossing STATIC halt_crossing.cpp)
target_include_directories(fnirsi_halt_crossing PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_halt_crossing PRIVATE fnirsi_number_text)
target_compile_features(fnirsi_halt_crossing PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_halt_crossing)

add_library(fnirsi_number_text STATIC number_text.cpp)
target_include_directories(fnirsi_number_text PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fnirsi_number_text PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_number_text)

add_library(fnirsi_firmware_file STATIC firmware_file.cpp firmware_parts.cpp sha256.cpp)
target_include_directories(fnirsi_firmware_file PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_firmware_file PRIVATE fnirsi_number_text)
target_compile_features(fnirsi_firmware_file PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_firmware_file)

add_library(fnirsi_firmware_flasher STATIC firmware_flasher.cpp own_boot_update.cpp)
target_include_directories(fnirsi_firmware_flasher PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_firmware_flasher PUBLIC fnirsi_protocol PRIVATE fnirsi_number_text fnirsi_firmware_file)
target_compile_features(fnirsi_firmware_flasher PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_firmware_flasher)

add_library(fnirsi_update_usb STATIC usb_update_transport.cpp)
target_include_directories(fnirsi_update_usb PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_update_usb PUBLIC bitoscope_driver_usb_sdk PRIVATE fnirsi_protocol)
target_compile_features(fnirsi_update_usb PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_update_usb)

add_library(fnirsi_usb_list STATIC dla_usb_list.cpp)
target_include_directories(fnirsi_usb_list PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_usb_list PUBLIC bitoscope_driver_usb_sdk_internal PRIVATE fnirsi_protocol)
target_compile_features(fnirsi_usb_list PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_usb_list)

add_library(fnirsi_usb_fingerprint STATIC usb_fingerprint.cpp)
target_include_directories(fnirsi_usb_fingerprint PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_usb_fingerprint PRIVATE fnirsi_protocol)
target_compile_features(fnirsi_usb_fingerprint PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_usb_fingerprint)

add_library(fnirsi_transfer_fill_time STATIC transfer_fill_time.cpp)
target_include_directories(fnirsi_transfer_fill_time PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fnirsi_transfer_fill_time PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_transfer_fill_time)

add_library(fnirsi_channel_padding STATIC channel_padding.cpp)
target_include_directories(fnirsi_channel_padding PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fnirsi_channel_padding PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_channel_padding)

add_library(fnirsi_data_rate_limit STATIC data_rate_limit.cpp)
target_include_directories(fnirsi_data_rate_limit PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_data_rate_limit PRIVATE fnirsi_protocol fnirsi_channel_padding)
target_compile_features(fnirsi_data_rate_limit PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_data_rate_limit)

add_library(fnirsi_chip_temperature STATIC chip_temperature.cpp)
target_include_directories(fnirsi_chip_temperature PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fnirsi_chip_temperature PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_chip_temperature)

add_library(fnirsi_overflow_advice STATIC overflow_advice.cpp)
target_include_directories(fnirsi_overflow_advice PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_overflow_advice PRIVATE fnirsi_data_rate_limit fnirsi_number_text)
target_compile_features(fnirsi_overflow_advice PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_overflow_advice)

add_library(fnirsi_connect_sequence STATIC connect_sequence.cpp)
target_include_directories(fnirsi_connect_sequence PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_connect_sequence PUBLIC fnirsi_protocol)
target_compile_features(fnirsi_connect_sequence PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_connect_sequence)

add_library(fnirsi_wch STATIC
    wch/wch_route.cpp
    wch/manufacturer_app.cpp
    wch/routed_device_system.cpp
    wch/wch_request.cpp
    wch/wch_device_system.cpp
    wch/wch_stream_transport.cpp
    wch/wch_windows.cpp
    wch/windows_usb_drivers.cpp
    wch/windows_usb_tree.cpp
)
target_include_directories(fnirsi_wch PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_wch PUBLIC bitoscope_driver_usb_sdk_internal fnirsi_usb_fingerprint)
if(WIN32)
  target_link_libraries(fnirsi_wch PRIVATE cfgmgr32)
endif()
target_compile_features(fnirsi_wch PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_wch)

add_library(fnirsi_usb STATIC fnirsi_device.cpp)
target_include_directories(fnirsi_usb PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_usb PUBLIC fnirsi_protocol fnirsi_connect_sequence bitoscope_driver_usb_sdk fnirsi_usb_fingerprint PRIVATE fnirsi_wch fnirsi_halt_crossing)
target_compile_features(fnirsi_usb PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_usb)

add_library(fnirsi_dla_facets STATIC dla_analyzer.cpp dla_signal_generator.cpp dla_driver.cpp dla_firmware_update.cpp)
target_link_libraries(fnirsi_dla_facets PUBLIC fnirsi_packed_stream)
target_include_directories(fnirsi_dla_facets PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(fnirsi_dla_facets
    PUBLIC bitoscope_driver_usb_sdk fnirsi_protocol fnirsi_transfer_fill_time fnirsi_firmware_file fnirsi_firmware_flasher
           bitoscope_driver_ipc
    PRIVATE fnirsi_channel_padding fnirsi_data_rate_limit fnirsi_overflow_advice fnirsi_chip_temperature Threads::Threads)
target_compile_features(fnirsi_dla_facets PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_dla_facets)

add_library(fnirsi_dla_usb STATIC dla_usb.cpp)
target_link_libraries(fnirsi_dla_usb PUBLIC fnirsi_dla_facets PRIVATE fnirsi_usb fnirsi_update_usb fnirsi_usb_list fnirsi_wch)
target_compile_features(fnirsi_dla_usb PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_dla_usb)

add_executable(fnirsi_dla main.cpp)
target_link_libraries(fnirsi_dla PRIVATE fnirsi_dla_usb fnirsi_wch)
bitoscope_driver_executable(fnirsi_dla)
target_compile_features(fnirsi_dla PRIVATE cxx_std_23)
bitoscope_enable_warnings(fnirsi_dla)

add_library(fnirsi_pwm_check STATIC tools/pwm_check.cpp tools/pwm_synth.cpp tools/soak_plan.cpp tools/run_segments.cpp)
target_include_directories(fnirsi_pwm_check PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tools)
target_link_libraries(fnirsi_pwm_check PUBLIC bitoscope_bulk_ring PRIVATE fnirsi_protocol bitoscope_display_text Threads::Threads)
target_compile_features(fnirsi_pwm_check PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_pwm_check)

add_library(fnirsi_dla_tool_session STATIC tools/dla_session.cpp tools/ring_reader.cpp)
target_include_directories(fnirsi_dla_tool_session PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tools)
target_link_libraries(fnirsi_dla_tool_session PUBLIC
    bitoscope_cli_drivers
    bitoscope_bulk_ring
    fnirsi_pwm_check
)
target_compile_features(fnirsi_dla_tool_session PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_dla_tool_session)

add_executable(fnirsi_dla_loopback_check tools/loopback_check.cpp)
target_link_libraries(fnirsi_dla_loopback_check PRIVATE
    fnirsi_dla_tool_session
    fnirsi_protocol
)
add_dependencies(fnirsi_dla_loopback_check fnirsi_dla)
target_compile_definitions(fnirsi_dla_loopback_check PRIVATE
    BITOSCOPE_DEFAULT_DRIVER_DIR="$<TARGET_FILE_DIR:fnirsi_dla>"
)
target_compile_features(fnirsi_dla_loopback_check PRIVATE cxx_std_23)
bitoscope_enable_warnings(fnirsi_dla_loopback_check)

add_executable(fnirsi_dla_max_throughput_soak_test tools/max_throughput_soak_test.cpp)
target_link_libraries(fnirsi_dla_max_throughput_soak_test PRIVATE
    fnirsi_dla_tool_session
    fnirsi_protocol
    fnirsi_pwm_check
    bitoscope_display_text
    bitoscope_console_code_page
)
add_dependencies(fnirsi_dla_max_throughput_soak_test fnirsi_dla)
target_compile_definitions(fnirsi_dla_max_throughput_soak_test PRIVATE
    BITOSCOPE_DEFAULT_DRIVER_DIR="$<TARGET_FILE_DIR:fnirsi_dla>"
)
target_compile_features(fnirsi_dla_max_throughput_soak_test PRIVATE cxx_std_23)
bitoscope_enable_warnings(fnirsi_dla_max_throughput_soak_test)

add_library(fnirsi_packed_stream STATIC packed_stream.cpp)
target_include_directories(fnirsi_packed_stream PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fnirsi_packed_stream PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_packed_stream)

add_library(fnirsi_raw_lanes STATIC tools/raw_lanes.cpp)
target_include_directories(fnirsi_raw_lanes PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tools)
target_compile_features(fnirsi_raw_lanes PUBLIC cxx_std_23)
bitoscope_enable_warnings(fnirsi_raw_lanes)

add_executable(fnirsi_dla_raw_probe tools/raw_probe.cpp)
target_link_libraries(fnirsi_dla_raw_probe PRIVATE fnirsi_usb fnirsi_raw_lanes fnirsi_pwm_check
                                                     fnirsi_protocol bitoscope_console_code_page bitoscope_driver_usb)
target_compile_features(fnirsi_dla_raw_probe PRIVATE cxx_std_23)
bitoscope_enable_warnings(fnirsi_dla_raw_probe)

add_executable(fnirsi_dla_update_check tools/update_check.cpp)
target_link_libraries(fnirsi_dla_update_check PRIVATE fnirsi_usb fnirsi_update_usb fnirsi_usb_list fnirsi_protocol fnirsi_wch
                                                       bitoscope_driver_usb)
target_compile_features(fnirsi_dla_update_check PRIVATE cxx_std_23)
bitoscope_enable_warnings(fnirsi_dla_update_check)

add_executable(fnirsi_dla_pwm_check_throughput tools/pwm_check_throughput.cpp)
target_link_libraries(fnirsi_dla_pwm_check_throughput PRIVATE fnirsi_pwm_check)
target_compile_features(fnirsi_dla_pwm_check_throughput PRIVATE cxx_std_23)
bitoscope_enable_warnings(fnirsi_dla_pwm_check_throughput)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(fnirsi_dla_usb_held_check tools/usb_held_check.cpp)
  target_link_libraries(fnirsi_dla_usb_held_check PRIVATE fnirsi_protocol bitoscope_libusb)
  target_compile_features(fnirsi_dla_usb_held_check PRIVATE cxx_std_23)
  bitoscope_enable_warnings(fnirsi_dla_usb_held_check)
endif()
