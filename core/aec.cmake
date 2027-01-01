# Echo cancellation (core/aec.cpp): WebRTC AEC3 from the freedesktop webrtc-audio-processing library (v2.x).
# ci/build-webrtc-apm.ps1 builds it and writes a small CMake file (include dirs, defines, static libraries);
# pass it as MYOBS_WEBRTC_APM_CMAKE. Without it aec.cpp still compiles and the program says the echo
# cancellation is unavailable.
set(MYOBS_WEBRTC_APM_CMAKE "" CACHE FILEPATH "myobs-apm.cmake written by ci/build-webrtc-apm.ps1 (echo cancellation)")
function(myobs_use_webrtc_apm target source)
  if(MYOBS_WEBRTC_APM_CMAKE AND EXISTS "${MYOBS_WEBRTC_APM_CMAKE}")
    include("${MYOBS_WEBRTC_APM_CMAKE}")
    set_source_files_properties(${source} TARGET_DIRECTORY ${target} PROPERTIES
      INCLUDE_DIRECTORIES "${MYOBS_APM_INCLUDES}"
      COMPILE_DEFINITIONS "MYOBS_HAVE_WEBRTC_APM;MYOBS_APM_VERSION=\"${MYOBS_APM_VERSION}\";${MYOBS_APM_DEFINES}")
    target_link_libraries(${target} PUBLIC ${MYOBS_APM_LIBS})
    message(STATUS "Echo cancellation: webrtc-audio-processing ${MYOBS_APM_VERSION}")
  else()
    message(STATUS "Echo cancellation: no webrtc-audio-processing (MYOBS_WEBRTC_APM_CMAKE) - built without it")
  endif()
endfunction()
