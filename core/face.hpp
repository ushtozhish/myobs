// MyOBS «Лицо»: face effects of an input, as in video messengers - beauty (skin smoothing, evening, brightening,
// sharper eyes, a slimmer face, bigger eyes) and masks (sunglasses, a carnival half mask, a cat, a crown, a
// moustache, a medical mask), following the faces (facetrack.hpp).
//
// A video filter of our own («myobs_face») on the input source, so the effect is everywhere the input is shown.
// It sits first in the input's chain: the face, then the key (keyer.hpp), then the colour correction.
// The picture is not delayed: the networks run on their own thread on the newest frame, the effect uses the
// newest points (smoothed; a frame or two behind on fast moves).
//
// GPU passes (the input once per engine frame, the result kept and drawn by every view of the frame):
//   Copy  the input into a 16-bit float texture;
//   Warp  the field's offsets (slimmer face, bigger eyes) and the eyes' sharpening (unsharp mask on the eye area);
//   Down  half size, video gamma;  BilH / BilV  an edge-preserving (bilateral) blur, the skin region into alpha;
//   Final skin = region x skin colour likelihood (Rec.709 Cb / Cr): the blur mixed in (smoothing), its chroma
//         (evening: redness, blotches), a lift of the brightness; then the mask pictures drawn over the faces.
#pragma once

#include <obs.h>

#include "facetrack.hpp"

#include <string>
#include <vector>

namespace myobs {

struct FaceFx {
	bool bypass = false;       // off: the input as it is (the settings stay)
	float smooth = 0.5f;       // skin smoothing 0..1
	float even = 0.35f;        // evening of the skin tone 0..1
	float bright = 0.2f;       // brightening of the face 0..1
	float eyeSharp = 0.3f;     // sharper eyes 0..1
	float slim = 0.0f;         // slimmer face 0..1
	float eyes = 0.0f;         // bigger eyes 0..1
	FaceMaskKind mask = FaceMaskKind::None;
	float maskOpacity = 1.0f;  // 0..1
	int maxFaces = 2;          // 1..4
};

FaceFx FaceFxDefaults();
bool SameFaceFx(const FaceFx &a, const FaceFx &b);
obs_data_t *FaceToData(const FaceFx &fx); // new reference
FaceFx FaceFromData(obs_data_t *d);
std::string FaceToJson(const FaceFx &fx);
FaceFx FaceFromJson(const std::string &json);

constexpr const char *kFaceFilterId = "myobs_face";
void RegisterFaceFilter(); // once, after obs_startup (Switcher does it)
void SetInputFace(obs_source_t *input, const FaceFx &fx);
FaceFx InputFace(obs_source_t *input);
bool HasInputFace(obs_source_t *input);
void RemoveInputFace(obs_source_t *input);

// the «Лицо» window's picture (graphics thread, inside a texture render of w x h): the result (the input as
// everywhere), the input before the effect, or both split at `split` (0..1 of the width: before on the left)
enum class FaceView { Result = 0, Before = 1, Split = 2 };
void DrawFaceView(obs_source_t *input, FaceView view, uint32_t w, uint32_t h, float split = 0.5f);

// the tracking state of an input (false: no face effect on it)
bool InputFaceStatus(obs_source_t *input, FaceStatus &out);
// the faces followed now, points in the input's pixels; the input's size
bool InputFaces(obs_source_t *input, std::vector<FaceShape> &faces, uint32_t &w, uint32_t &h);
// tests: faces (points in the input's pixels) instead of the networks' - an empty list ends it
void SetInputTestFaces(obs_source_t *input, const std::vector<FaceShape> &faces);
// tests: wait until the input has a tracking result with at least `faces` faces (ms)
bool WaitInputFaces(obs_source_t *input, int faces, int ms);

} // namespace myobs
