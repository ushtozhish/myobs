# MyOBS Encoder: a program of its own that prepares clips for the show (the working codec).
# Engine part (no Qt, no libobs): FFmpeg of the OBS dependencies (libavformat / libavcodec / libavfilter /
# libswresample / libswscale) - the same libraries the «Клип» input decodes with, no ffmpeg.exe needed.
add_library(myobs-encoder-core STATIC
  core/media.cpp core/media.hpp core/transcode.cpp core/transcode.hpp core/queue.cpp core/queue.hpp
  core/frames.cpp core/frames.hpp core/synth.cpp core/synth.hpp)
target_include_directories(myobs-encoder-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core ${CMAKE_CURRENT_SOURCE_DIR}/link)
target_link_libraries(myobs-encoder-core PUBLIC FFmpeg::avformat FFmpeg::avcodec FFmpeg::avfilter FFmpeg::avutil FFmpeg::swscale
                      FFmpeg::swresample)

# the window (Qt Widgets, the MyOBS dark theme app/theme.hpp)
add_executable(myobs-encoder WIN32 app/main.cpp app/window.hpp app/player.hpp app/texts.hpp link/encoder_link.hpp)
target_include_directories(myobs-encoder PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/app ${CMAKE_SOURCE_DIR}/app)
target_link_libraries(myobs-encoder PRIVATE myobs-encoder-core Qt6::Widgets Qt6::Network)
qt_add_resources(myobs-encoder myobs_encoder_icons PREFIX "/icons" BASE icons
                 FILES icons/encoder_16.png icons/encoder_32.png icons/encoder_48.png icons/encoder_256.png)
if(WIN32)
  target_sources(myobs-encoder PRIVATE app/encoder.rc)
endif()
install(TARGETS myobs-encoder RUNTIME DESTINATION ${MYOBS_BIN_DIR})

# automatic tests of the engine part (CI: x264, no graphics card)
add_executable(myobs-encoder-test tests/encoder-test.cpp)
target_link_libraries(myobs-encoder-test PRIVATE myobs-encoder-core)
install(TARGETS myobs-encoder-test RUNTIME DESTINATION ${MYOBS_BIN_DIR})
