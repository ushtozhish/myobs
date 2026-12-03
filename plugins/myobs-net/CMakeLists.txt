# «+ SRT» / «+ URL» input. FFmpeg from the OBS prebuilt deps; libsrt (the same deps, srt.dll next to the
# program) for the own SRT receiver with statistics - without it FFmpeg's SRT protocol is used.
add_library(myobs-net MODULE myobs-net.cpp)
target_link_libraries(myobs-net PRIVATE OBS::libobs FFmpeg::avcodec FFmpeg::avformat FFmpeg::avutil FFmpeg::swscale)
if(MYOBS_SRT_LIBRARY AND MYOBS_SRT_INCLUDE_DIR)
  target_compile_definitions(myobs-net PRIVATE MYOBS_NET_HAVE_SRT)
  target_include_directories(myobs-net PRIVATE "${MYOBS_SRT_INCLUDE_DIR}")
  target_link_libraries(myobs-net PRIVATE "${MYOBS_SRT_LIBRARY}")
  if(WIN32)
    target_link_libraries(myobs-net PRIVATE ws2_32)
  endif()
endif()
set_target_properties(myobs-net PROPERTIES PREFIX "")
install(TARGETS myobs-net LIBRARY DESTINATION ${MYOBS_PLUGIN_DIR} RUNTIME DESTINATION ${MYOBS_PLUGIN_DIR})
