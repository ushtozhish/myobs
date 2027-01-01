add_executable(myobs-tests myobs-tests.cpp)
target_link_libraries(myobs-tests PRIVATE myobs-core OBS::libobs FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil FFmpeg::swscale)
target_link_libraries(myobs-tests PRIVATE myobs-encoder-core) # encoder-tests.hpp: the Encoder's files in the «Клип» input, the source swap
target_include_directories(myobs-tests PRIVATE ${CMAKE_SOURCE_DIR}/plugins/common ${CMAKE_SOURCE_DIR}/plugins/myobs-ndi)
install(TARGETS myobs-tests RUNTIME DESTINATION ${MYOBS_BIN_DIR})
# SRT tests: a libsrt listener receives our SRT output (libsrt of the OBS deps)
if(MYOBS_SRT_LIBRARY AND MYOBS_SRT_INCLUDE_DIR)
  target_compile_definitions(myobs-tests PRIVATE MYOBS_TEST_SRT)
  target_include_directories(myobs-tests PRIVATE "${MYOBS_SRT_INCLUDE_DIR}")
  target_link_libraries(myobs-tests PRIVATE "${MYOBS_SRT_LIBRARY}")
endif()

# clock-drift buffer between the engine and audio devices (no engine needed)
add_executable(myobs-drift-test drift-test.cpp)
target_link_libraries(myobs-drift-test PRIVATE myobs-core)
install(TARGETS myobs-drift-test RUNTIME DESTINATION ${MYOBS_BIN_DIR})

# echo cancellation (core/aec.hpp, WebRTC AEC3): a synthetic echo path, no engine needed
add_executable(myobs-aec-test aec/aec-test.cpp)
target_link_libraries(myobs-aec-test PRIVATE myobs-core)
install(TARGETS myobs-aec-test RUNTIME DESTINATION ${MYOBS_BIN_DIR})

# project file, command bus, OSC parser and UDP server (no engine needed)
add_executable(myobs-control-test control-test.cpp)
target_link_libraries(myobs-control-test PRIVATE myobs-core)
install(TARGETS myobs-control-test RUNTIME DESTINATION ${MYOBS_BIN_DIR})

# calls (VDO.Ninja): link, ducking, and end to end through the public signaling server
add_executable(myobs-call-test call-test.cpp ${CMAKE_SOURCE_DIR}/third_party/obs-vdoninja/src/vdoninja-receive-control.cpp)
target_include_directories(myobs-call-test PRIVATE ${CMAKE_SOURCE_DIR}/third_party/obs-vdoninja/src)
target_link_libraries(myobs-call-test PRIVATE myobs-core OBS::libobs)
install(TARGETS myobs-call-test RUNTIME DESTINATION ${MYOBS_BIN_DIR})

# Zoom: the bridge protocol with the mock bridge, the «Zoom» input on the engine, the return feed
add_executable(myobs-zoom-test zoom-test.cpp)
target_compile_definitions(myobs-zoom-test PRIVATE MYOBS_ZOOM_TEST_ENGINE)
target_include_directories(myobs-zoom-test PRIVATE ${CMAKE_SOURCE_DIR}/bridges/zoom/src)
target_link_libraries(myobs-zoom-test PRIVATE myobs-core OBS::libobs)
add_dependencies(myobs-zoom-test myobs-zoom-bridge-mock)
install(TARGETS myobs-zoom-test RUNTIME DESTINATION ${MYOBS_BIN_DIR})

# the virtual camera «MyOBS Camera» on Windows: frames, shared memory, registration, DirectShow and Media
# Foundation applications reading it (no engine needed)
if(WIN32)
  add_executable(myobs-vcam-test vcam-test.cpp)
  target_link_libraries(myobs-vcam-test PRIVATE myobs-vcam-common strmiids ole32 oleaut32 shell32 mf mfplat mfuuid mfreadwrite)
  add_dependencies(myobs-vcam-test myobs-vcam myobs-vcam-setup)
  install(TARGETS myobs-vcam-test RUNTIME DESTINATION ${MYOBS_BIN_DIR})
endif()
