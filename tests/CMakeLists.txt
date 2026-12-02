add_executable(myobs-tests myobs-tests.cpp)
target_link_libraries(myobs-tests PRIVATE myobs-core OBS::libobs FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil FFmpeg::swscale)
install(TARGETS myobs-tests RUNTIME DESTINATION ${MYOBS_BIN_DIR})

# clock-drift buffer between the engine and audio devices (no engine needed)
add_executable(myobs-drift-test drift-test.cpp)
target_link_libraries(myobs-drift-test PRIVATE myobs-core)
install(TARGETS myobs-drift-test RUNTIME DESTINATION ${MYOBS_BIN_DIR})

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
