add_executable(myobs WIN32 main.cpp gpu.hpp display.hpp inputs.hpp thumbs.hpp demo.hpp props.hpp triggers_ui.hpp screens.hpp monitors.hpp overlays_ui.hpp
  appconfig.hpp settings.hpp streams.hpp audiowidgets.hpp mixer.hpp transitions_ui.hpp i18n.hpp theme.hpp titles_ui.hpp zoom_ui.hpp bond_ui.hpp)
target_link_libraries(myobs PRIVATE myobs-core OBS::libobs Qt6::Widgets Qt6::Network FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil)
target_include_directories(myobs PRIVATE ${CMAKE_SOURCE_DIR}/plugins/common) # hwadapter.hpp: «Decode video on»
# MyOBS Encoder link (encoder_ui.hpp): the codec of a clip file (probe), requests / results / on-air state files
target_link_libraries(myobs PRIVATE myobs-encoder-core)
# the bonding server on a rented Linux server (bond_ui.hpp): install and control over SSH
target_link_libraries(myobs PRIVATE myobs-bondctl)
# main.cpp includes the whole interface (header-only widgets): too many sections for the default object format
if(MSVC)
  target_compile_options(myobs PRIVATE /bigobj)
endif()
if(WIN32)
  target_link_libraries(myobs PRIVATE winmm dbghelp psapi) # MIDI ports (midi_win.hpp); crash minidumps (crashdump.hpp); metrics.hpp
  target_link_libraries(myobs PRIVATE crypt32) # DPAPI: the Zoom app's secret and sign-in on this computer
endif()
install(TARGETS myobs RUNTIME DESTINATION ${MYOBS_BIN_DIR})

# the program's icon: window and taskbar (Qt resources :/icons/), the exe and .myobs files (myobs.rc:
# icon 0 = the program, icon 1 = a project file). Sources app/icons/*.svg, rendered by render-icons.sh.
qt_add_resources(myobs myobs_icons PREFIX "/icons" BASE icons
                 FILES icons/myobs_16.png icons/myobs_32.png icons/myobs_48.png icons/myobs_256.png)
if(WIN32)
  target_sources(myobs PRIVATE myobs.rc)
endif()

# version and commit for the About dialog
set(MYOBS_COMMIT "$ENV{GITHUB_SHA}")
if(NOT MYOBS_COMMIT)
  execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
                  OUTPUT_VARIABLE MYOBS_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
target_compile_definitions(myobs PRIVATE MYOBS_VERSION="${PROJECT_VERSION}" MYOBS_COMMIT="${MYOBS_COMMIT}")

# Interface languages: the texts are English in the code (TR(...) = QCoreApplication::translate); Russian
# and Kazakh come from the Qt Linguist files translations/myobs_*.ts, compiled to .qm and built into the
# program (resources :/i18n/). Update the .ts after changing texts: target update_translations (with Qt
# Linguist tools), or lupdate with the same options by hand.
set(MYOBS_TS_FILES ${CMAKE_CURRENT_SOURCE_DIR}/translations/myobs_ru.ts ${CMAKE_CURRENT_SOURCE_DIR}/translations/myobs_kk.ts)
file(GLOB MYOBS_TR_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/*.hpp ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp
     ${CMAKE_SOURCE_DIR}/core/*.hpp ${CMAKE_SOURCE_DIR}/core/*.cpp ${CMAKE_SOURCE_DIR}/plugins/*/*.cpp ${CMAKE_SOURCE_DIR}/plugins/*/*.hpp)
find_package(Qt6 QUIET COMPONENTS LinguistTools)
if(TARGET Qt6::lrelease)
  qt_add_translations(myobs TS_FILES ${MYOBS_TS_FILES} SOURCES ${MYOBS_TR_SOURCES} RESOURCE_PREFIX "/i18n"
                      LUPDATE_OPTIONS -tr-function-alias translate+=TR -locations none -no-obsolete)
else()
  # the engine's Qt build has no Linguist tools: lrelease of the same Qt version (ci/build-app.ps1)
  find_program(MYOBS_LRELEASE NAMES lrelease lrelease-qt6 HINTS ENV MYOBS_LRELEASE_DIR REQUIRED)
  set(MYOBS_QM_FILES)
  foreach(ts ${MYOBS_TS_FILES})
    get_filename_component(name ${ts} NAME_WE)
    set(qm ${CMAKE_CURRENT_BINARY_DIR}/i18n/${name}.qm)
    add_custom_command(OUTPUT ${qm} COMMAND ${MYOBS_LRELEASE} -silent ${ts} -qm ${qm} DEPENDS ${ts} VERBATIM)
    list(APPEND MYOBS_QM_FILES ${qm})
  endforeach()
  qt_add_resources(myobs myobs_translations PREFIX "/i18n" BASE ${CMAKE_CURRENT_BINARY_DIR}/i18n FILES ${MYOBS_QM_FILES})
endif()
