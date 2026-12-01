add_executable(myobs WIN32 main.cpp gpu.hpp display.hpp inputs.hpp thumbs.hpp demo.hpp props.hpp triggers_ui.hpp screens.hpp overlays_ui.hpp
  appconfig.hpp settings.hpp streams.hpp audiowidgets.hpp mixer.hpp transitions_ui.hpp)
target_link_libraries(myobs PRIVATE myobs-core OBS::libobs Qt6::Widgets Qt6::Network FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil)
install(TARGETS myobs RUNTIME DESTINATION ${MYOBS_BIN_DIR})

# version and commit for the About dialog
set(MYOBS_COMMIT "$ENV{GITHUB_SHA}")
if(NOT MYOBS_COMMIT)
  execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
                  OUTPUT_VARIABLE MYOBS_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
target_compile_definitions(myobs PRIVATE MYOBS_VERSION="${PROJECT_VERSION}" MYOBS_COMMIT="${MYOBS_COMMIT}")
