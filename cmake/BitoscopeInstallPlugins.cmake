# SPDX-License-Identifier: MIT

function(bitoscope_install_plugins output_dir destination)
  if(ARGN)
    install(TARGETS ${ARGN} RUNTIME DESTINATION ${destination})
    if(WIN32)
      install(DIRECTORY "${output_dir}/" DESTINATION ${destination} FILES_MATCHING PATTERN "*.dll")
    endif()
  endif()
endfunction()
