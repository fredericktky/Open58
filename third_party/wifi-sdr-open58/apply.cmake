# wifi-sdr with Open58's changes: packed 40 MS/s for the RTL8812BU (RxSettings::packed). receiver.cpp, receiver.h and
# iqdsp.h here are wifi-sdr's own with that added. The submodule is left as it is: its src is copied into the build
# directory, these go over the copy, and wsdrcore is built from there. Include after add_subdirectory(... wifi-sdr).
set(_ws_src ${CMAKE_CURRENT_LIST_DIR}/../wifi-sdr/src)
get_filename_component(_ws_src ${_ws_src} ABSOLUTE)
set(_ws_out ${CMAKE_BINARY_DIR}/wifi-sdr-open58)
# SHA-256 of the originals these were made from (with \n line ends): another wifi-sdr needs the changes made again
set(_ws_from
  receiver.cpp d3ccd0ff265b933722fd750b570928ed2f2f9e9709e56497ef385e80ce3981f3
  receiver.h c868940d82aa1198401d69159594cae6c6090d6c6c87563eb351b7f83926d2ad
  iqdsp.h 2f1f72efdd45486d58ddfa6ba79fa2aae0ec4a2d4e9e4d53822dbdb45b461aa4)
file(COPY ${_ws_src}/ DESTINATION ${_ws_out})
while(_ws_from)
  list(POP_FRONT _ws_from _f _sha)
  file(READ ${_ws_src}/${_f} _text)
  string(REPLACE "\r\n" "\n" _text "${_text}")
  string(SHA256 _now "${_text}")
  if(NOT _now STREQUAL _sha)
    message(FATAL_ERROR "third_party/wifi-sdr-open58/${_f} was made from another version of wifi-sdr's src/${_f}")
  endif()
  configure_file(${CMAKE_CURRENT_LIST_DIR}/${_f} ${_ws_out}/${_f} COPYONLY)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_ws_src}/${_f})
endwhile()
get_target_property(_ws_files wsdrcore SOURCES)
list(TRANSFORM _ws_files REPLACE "^(.*/)?src/([^/]+)$" "${_ws_out}/\\2")
set_target_properties(wsdrcore PROPERTIES SOURCES "${_ws_files}")
foreach(_p INCLUDE_DIRECTORIES INTERFACE_INCLUDE_DIRECTORIES)
  get_target_property(_ws_inc wsdrcore ${_p})
  list(TRANSFORM _ws_inc REPLACE "^.*/third_party/wifi-sdr/src$" "${_ws_out}")
  set_target_properties(wsdrcore PROPERTIES ${_p} "${_ws_inc}")
endforeach()
