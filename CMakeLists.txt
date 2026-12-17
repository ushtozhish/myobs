cmake_minimum_required(VERSION 3.28)

project(myobs VERSION 0.16.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

if(MSVC)
  add_compile_options(/utf-8 /W3 /MP)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# Engine: libobs (OBS core) installed by ci/build-engine.ps1; FFmpeg and Qt from the OBS prebuilt deps.
find_package(libobs REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
find_package(FFmpeg REQUIRED COMPONENTS avcodec avformat avutil swscale swresample avfilter)

# libsrt of the OBS prebuilt deps (SRT input with statistics, SRT tests); optional
find_path(MYOBS_SRT_INCLUDE_DIR srt/srt.h)
find_library(MYOBS_SRT_LIBRARY NAMES srt srt_static libsrt)
message(STATUS "libsrt: ${MYOBS_SRT_LIBRARY} (${MYOBS_SRT_INCLUDE_DIR})")

# Same folder layout as OBS, so libobs finds its data and plugins next to the program.
set(MYOBS_BIN_DIR bin/64bit)
set(MYOBS_PLUGIN_DIR obs-plugins/64bit)

# the virtual camera «MyOBS Camera» (its frame code is used by the core)
add_subdirectory(plugins/myobs-vcam)
add_subdirectory(core)
# bonding server control over SSH (libssh from ci/build-app.ps1: MYOBS_LIBSSH_DIR); the «Бондинг» tab
add_subdirectory(bondctl)
# Zoom: the bridge program (MIT, bridges/zoom/LICENSE); the Zoom SDK only with MYOBS_ZOOM_SDK_DIR
add_subdirectory(bridges/zoom)
add_subdirectory(plugins/myobs-clip)
add_subdirectory(plugins/myobs-ndi)
add_subdirectory(plugins/myobs-net)
# Input «PDF» (PDFium): built when ci/build-app.ps1 has prepared PDFium (MYOBS_PDFIUM_DIR)
if(MYOBS_PDFIUM_DIR)
  add_subdirectory(plugins/myobs-pdf)
else()
  message(WARNING "MYOBS_PDFIUM_DIR not set - the PDF input is not built")
endif()

# Calls (VDO.Ninja, GPL-3.0): built when the patched libdatachannel and Mbed TLS are prepared.
if(MYOBS_LIBDATACHANNEL_DIR AND MYOBS_MBEDTLS_DIR)
  add_subdirectory(third_party/obs-vdoninja)
else()
  message(WARNING "MYOBS_LIBDATACHANNEL_DIR / MYOBS_MBEDTLS_DIR not set - calls (obs-vdoninja) are not built")
endif()
# MyOBS Encoder (a program of its own: clips to the working codec; the app and the tests use its engine part)
add_subdirectory(encoder)
add_subdirectory(app)
add_subdirectory(tests)
