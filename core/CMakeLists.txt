# MyOBS core: switcher and other engine-side logic shared by the program and the automatic tests.
add_library(myobs-core STATIC switcher.cpp switcher.hpp plugins.cpp plugins.hpp audiobus.cpp audiobus.hpp audiofx.cpp audiofx.hpp program.cpp program.hpp stinger.cpp stinger.hpp devices.cpp devices.hpp drift.hpp screenfeeds.cpp screenfeeds.hpp triggers.hpp triggers.cpp recorder.cpp recorder.hpp calls.cpp calls.hpp callformat.cpp callformat.hpp projectdata.cpp projectdata.hpp commands.cpp commands.hpp osc.cpp osc.hpp encoders.cpp encoders.hpp streamer.cpp streamer.hpp ndiout.cpp ndiout.hpp inputrecorder.cpp inputrecorder.hpp multiview.cpp multiview.hpp colorgrade.cpp colorgrade.hpp keyer.cpp keyer.hpp gputime.cpp gputime.hpp layers.cpp layers.hpp blank.cpp blank.hpp titles.cpp titles.hpp titledoc.cpp titledoc.hpp titlestyles.cpp titlerender.cpp titlerender.hpp textraster.cpp textraster.hpp gradient.cpp gradient.hpp colorsource.cpp colorsource.hpp midi.cpp midi.hpp zoomclient.cpp zoomclient.hpp zoombridge.cpp zoombridge.hpp vcam.cpp vcam.hpp vcamdevice.cpp slides.cpp slides.hpp marker.cpp marker.hpp markerfile.cpp markerfile.hpp)
target_include_directories(myobs-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/bridges/zoom/include PRIVATE ${CMAKE_SOURCE_DIR}/plugins/common)
target_link_libraries(myobs-core PUBLIC OBS::libobs myobs-vcam-common PRIVATE FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil FFmpeg::swscale FFmpeg::swresample)
if(WIN32)
  target_link_libraries(myobs-core PUBLIC ole32 ws2_32 iphlpapi advapi32 d2d1 dwrite) # d2d1 / dwrite: title texts (textraster.cpp)
endif()
# MyOBS Encoder: a clip's source swapped for its encoded file (waits while the clip is on air)
target_sources(myobs-core PRIVATE clipswap.cpp clipswap.hpp)
# «AI: человек» key (aimatte.cpp): ONNX Runtime headers (the DirectML package's, ci/build-app.ps1); the runtime
# itself is loaded at run time from bin/64bit/ai, so a build without it still runs (the key says so)
target_sources(myobs-core PRIVATE aimatte.cpp aimatte.hpp aiort.hpp aisegment.cpp aisegment.hpp)
if(MYOBS_ORT_INCLUDE)
  target_include_directories(myobs-core PRIVATE ${MYOBS_ORT_INCLUDE})
endif()
if(MYOBS_AI_FILES)
  install(DIRECTORY ${MYOBS_AI_FILES}/ DESTINATION bin/64bit/ai)
endif()
# «Лицо» (face.hpp, facetrack.hpp): face effects following the faces. The networks - MediaPipe BlazeFace short range
# and Face Mesh (Google, Apache-2.0), converted from the official TFLite files by tools/face/tflite_to_onnx.py - are
# kept in data/face/models (pinned here by SHA256) and go to bin/64bit/ai; the masks (original art,
# tools/face/draw_masks.py) to bin/64bit/face-masks.
target_sources(myobs-core PRIVATE face.cpp face.hpp facetrack.cpp facetrack.hpp)
foreach(pair "face_detection_short_range.onnx=11e178335cfa8c5ca3623774af3003a4ed7f6bd788bfc6d7380444caf890faa3"
             "face_landmark.onnx=4104a2dad5c37dbac6b57f72ad5e806ef39acdbfa4ad78fcf115311230897652")
  string(REPLACE "=" ";" pair "${pair}")
  list(GET pair 0 f)
  list(GET pair 1 want)
  file(SHA256 "${CMAKE_SOURCE_DIR}/data/face/models/${f}" got)
  if(NOT got STREQUAL want)
    message(FATAL_ERROR "data/face/models/${f}: SHA256 ${got}, expected ${want}")
  endif()
  install(FILES "${CMAKE_SOURCE_DIR}/data/face/models/${f}" DESTINATION bin/64bit/ai)
endforeach()
install(FILES "${CMAKE_SOURCE_DIR}/data/face/models/NOTICE.txt" DESTINATION bin/64bit/ai RENAME face-models-NOTICE.txt)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/data/face/masks/ DESTINATION bin/64bit/face-masks)
# «3D студия»: a blank's layers in a 3D set with a flying camera (studio.hpp)
target_sources(myobs-core PRIVATE studio.cpp studio.hpp)
# the photo sets (studio pictures with their desks and screens: data/studio-sets) go to bin/64bit/studio-sets
install(DIRECTORY ${CMAKE_SOURCE_DIR}/data/studio-sets/ DESTINATION bin/64bit/studio-sets PATTERN "README.md" EXCLUDE)
# «Эхоподавление» of a microphone input (aec.hpp): WebRTC AEC3, see aec.cmake
target_sources(myobs-core PRIVATE aec.cpp aec.hpp)
include(${CMAKE_CURRENT_SOURCE_DIR}/aec.cmake)
myobs_use_webrtc_apm(myobs-core ${CMAKE_CURRENT_SOURCE_DIR}/aec.cpp)
