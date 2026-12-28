# MyOBS core: switcher and other engine-side logic shared by the program and the automatic tests.
add_library(myobs-core STATIC switcher.cpp switcher.hpp plugins.cpp plugins.hpp audiobus.cpp audiobus.hpp audiofx.cpp audiofx.hpp program.cpp program.hpp stinger.cpp stinger.hpp devices.cpp devices.hpp drift.hpp screenfeeds.cpp screenfeeds.hpp triggers.hpp triggers.cpp recorder.cpp recorder.hpp calls.cpp calls.hpp callformat.cpp callformat.hpp projectdata.cpp projectdata.hpp commands.cpp commands.hpp osc.cpp osc.hpp encoders.cpp encoders.hpp streamer.cpp streamer.hpp ndiout.cpp ndiout.hpp inputrecorder.cpp inputrecorder.hpp multiview.cpp multiview.hpp colorgrade.cpp colorgrade.hpp keyer.cpp keyer.hpp layers.cpp layers.hpp blank.cpp blank.hpp titles.cpp titles.hpp titledoc.cpp titledoc.hpp titlestyles.cpp titlerender.cpp titlerender.hpp textraster.cpp textraster.hpp gradient.cpp gradient.hpp colorsource.cpp colorsource.hpp midi.cpp midi.hpp zoomclient.cpp zoomclient.hpp zoombridge.cpp zoombridge.hpp vcam.cpp vcam.hpp vcamdevice.cpp slides.cpp slides.hpp marker.cpp marker.hpp markerfile.cpp markerfile.hpp)
target_include_directories(myobs-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/bridges/zoom/include PRIVATE ${CMAKE_SOURCE_DIR}/plugins/common)
target_link_libraries(myobs-core PUBLIC OBS::libobs myobs-vcam-common PRIVATE FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil FFmpeg::swscale FFmpeg::swresample)
if(WIN32)
  target_link_libraries(myobs-core PUBLIC ole32 ws2_32 iphlpapi advapi32 d2d1 dwrite) # d2d1 / dwrite: title texts (textraster.cpp)
endif()
# MyOBS Encoder: a clip's source swapped for its encoded file (waits while the clip is on air)
target_sources(myobs-core PRIVATE clipswap.cpp clipswap.hpp)
