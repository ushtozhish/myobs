// MyOBS AI parts (aimatte.cpp «AI: человек», aisegment.cpp «Метки ИИ», ...): the ONNX Runtime they share.
// Internal: include in .cpp files only. ONNX Runtime (the DirectML build) is loaded at run time from AiDir()
// (bin/64bit/ai); a build without its headers has MYOBS_HAVE_ORT 0 and the AI parts say so.
#pragma once

#include <memory>
#include <string>

#if defined(_WIN32) && __has_include(<onnxruntime_cxx_api.h>)
#define MYOBS_HAVE_ORT 1
#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>
#else
#define MYOBS_HAVE_ORT 0
#endif

#if MYOBS_HAVE_ORT
namespace myobs::aiort {

// the runtime, loaded once (any thread); false and why when it cannot be
bool Load(std::string *why);
// a model of AiDir() (file name) in a session: on the video card through DirectML first (unless MYOBS_AI_CPU
// is set or allowGpu is false), then on the processor; nullptr and why when neither opens
std::unique_ptr<Ort::Session> Open(const std::string &file, bool allowGpu, bool &gpu, std::string &why);

} // namespace myobs::aiort
#endif
