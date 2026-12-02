# MyOBS Zoom Bridge (MIT, see LICENSE): the helper program between MyOBS and a Zoom meeting.
#
#   myobs-zoom-bridge-mock.exe  - always: a synthetic meeting (tests, demo screenshots, trying MyOBS
#                                 without Zoom); no Zoom files needed.
#   myobs-zoom-bridge.exe       - only with the Zoom Meeting SDK for Windows: -DMYOBS_ZOOM_SDK_DIR=<the
#                                 unpacked SDK, the folder with x64/ or with h/ lib/ bin/>. Installed with
#                                 the SDK's DLLs into <bin>/zoom/. The SDK is never part of the repository.
cmake_minimum_required(VERSION 3.28)
if(NOT PROJECT_NAME)
  project(myobs-zoom-bridge LANGUAGES CXX)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT MYOBS_BIN_DIR)
  set(MYOBS_BIN_DIR bin)
endif()

set(MYOBS_ZOOM_BRIDGE_SOURCES src/bridge_main.cpp src/mock_backend.cpp src/backend.h src/jwt.h include/myobs_zoom_ipc.h)

add_executable(myobs-zoom-bridge-mock ${MYOBS_ZOOM_BRIDGE_SOURCES})
target_include_directories(myobs-zoom-bridge-mock PRIVATE include)
if(WIN32)
  target_link_libraries(myobs-zoom-bridge-mock PRIVATE winmm advapi32)
endif()
if(MSVC)
  target_compile_options(myobs-zoom-bridge-mock PRIVATE /utf-8 /W3)
endif()
install(TARGETS myobs-zoom-bridge-mock RUNTIME DESTINATION ${MYOBS_BIN_DIR})

set(MYOBS_ZOOM_SDK_DIR "" CACHE PATH "Zoom Meeting SDK for Windows (unpacked); empty: only the mock bridge")
if(NOT MYOBS_ZOOM_SDK_DIR)
  message(STATUS "MYOBS_ZOOM_SDK_DIR not set - the real Zoom bridge is not built (the mock bridge is)")
  return()
endif()
find_path(MYOBS_ZOOM_SDK_INCLUDE zoom_sdk.h PATHS "${MYOBS_ZOOM_SDK_DIR}/x64/h" "${MYOBS_ZOOM_SDK_DIR}/h" NO_DEFAULT_PATH)
find_library(MYOBS_ZOOM_SDK_LIB NAMES sdk PATHS "${MYOBS_ZOOM_SDK_DIR}/x64/lib" "${MYOBS_ZOOM_SDK_DIR}/lib" NO_DEFAULT_PATH)
find_path(MYOBS_ZOOM_SDK_BIN sdk.dll PATHS "${MYOBS_ZOOM_SDK_DIR}/x64/bin" "${MYOBS_ZOOM_SDK_DIR}/bin" NO_DEFAULT_PATH)
if(NOT MYOBS_ZOOM_SDK_INCLUDE OR NOT MYOBS_ZOOM_SDK_LIB OR NOT MYOBS_ZOOM_SDK_BIN)
  message(WARNING "Zoom Meeting SDK not found in ${MYOBS_ZOOM_SDK_DIR} (needs x64/h/zoom_sdk.h, x64/lib/sdk.lib, x64/bin/sdk.dll) - the real Zoom bridge is not built")
  return()
endif()
add_executable(myobs-zoom-bridge ${MYOBS_ZOOM_BRIDGE_SOURCES} src/sdk_backend.cpp)
target_compile_definitions(myobs-zoom-bridge PRIVATE MYOBS_ZOOM_WITH_SDK UNICODE _UNICODE)
target_include_directories(myobs-zoom-bridge PRIVATE include "${MYOBS_ZOOM_SDK_INCLUDE}")
target_link_libraries(myobs-zoom-bridge PRIVATE "${MYOBS_ZOOM_SDK_LIB}" winmm advapi32)
if(MSVC)
  target_compile_options(myobs-zoom-bridge PRIVATE /utf-8 /W3)
endif()
# the bridge with the SDK's DLLs in a folder of their own (they must sit next to the program)
install(TARGETS myobs-zoom-bridge RUNTIME DESTINATION ${MYOBS_BIN_DIR}/zoom)
install(DIRECTORY "${MYOBS_ZOOM_SDK_BIN}/" DESTINATION ${MYOBS_BIN_DIR}/zoom)
message(STATUS "Zoom bridge: built with the Meeting SDK from ${MYOBS_ZOOM_SDK_DIR}")
