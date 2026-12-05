# «MyOBS Camera» - the virtual camera (Windows): the camera module (DirectShow filter + Media Foundation source,
# myobs-vcam64.dll / myobs-vcam32.dll), its setup tool, and the frame code MyOBS and the tests share.
# Also builds by itself (32-bit module, ci/build-app.ps1): cmake -S plugins/myobs-vcam -A Win32.
cmake_minimum_required(VERSION 3.28)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(myobs-vcam LANGUAGES C CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  if(MSVC)
    add_compile_options(/utf-8 /W3 /MP)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  endif()
  set(MYOBS_VCAM_STANDALONE ON)
endif()

# frames, placeholder and shared memory: plain C++ (+ Win32 / GDI+ on Windows)
add_library(myobs-vcam-common STATIC common/vcam-frames.cpp common/vcam-frames.hpp common/vcam-shm.cpp common/vcam-shm.hpp
                                     common/vcam-placeholder.cpp common/vcam-protocol.h)
target_include_directories(myobs-vcam-common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/common)
set_target_properties(myobs-vcam-common PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(WIN32)
  target_link_libraries(myobs-vcam-common PUBLIC gdiplus advapi32)
endif()

if(NOT WIN32)
  return()
endif()

set(DSC ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/libdshowcapture-output)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(VCAM_DLL myobs-vcam64)
else()
  set(VCAM_DLL myobs-vcam32)
endif()
add_library(myobs-vcam MODULE module.cpp dshow-filter.cpp dshow-filter.hpp mf-source.cpp myobs-vcam.def
            common/vcam-frames.cpp common/vcam-shm.cpp common/vcam-placeholder.cpp
            ${DSC}/source/output-filter.cpp ${DSC}/source/dshow-formats.cpp ${DSC}/source/dshow-media-type.cpp
            ${DSC}/source/log.cpp ${DSC}/source/dshow-base-min.cpp)
set_target_properties(myobs-vcam PROPERTIES OUTPUT_NAME ${VCAM_DLL} PREFIX "")
target_include_directories(myobs-vcam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/common ${DSC})
# Media Foundation is loaded only when the Frame Server asks for it: the DirectShow filter also loads in
# Windows «N» editions (no Media Foundation) and Windows 10.
# the C++ runtime inside the module: it loads into any application (32-bit ones too) without the VC++ runtime
set_target_properties(myobs-vcam PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(myobs-vcam PRIVATE gdiplus advapi32 strmiids winmm ole32 oleaut32 mfplat delayimp)
target_link_options(myobs-vcam PRIVATE /DELAYLOAD:mfplat.dll)

if(MYOBS_VCAM_STANDALONE)
  install(TARGETS myobs-vcam LIBRARY DESTINATION bin/32bit RUNTIME DESTINATION bin/32bit)
  return()
endif()

install(TARGETS myobs-vcam LIBRARY DESTINATION ${MYOBS_BIN_DIR} RUNTIME DESTINATION ${MYOBS_BIN_DIR})

add_executable(myobs-vcam-setup setup-tool.cpp)
target_link_libraries(myobs-vcam-setup PRIVATE strmiids ole32 oleaut32 mf mfplat mfuuid)
install(TARGETS myobs-vcam-setup RUNTIME DESTINATION ${MYOBS_BIN_DIR})
