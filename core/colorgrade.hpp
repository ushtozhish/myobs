// MyOBS colour correction of an input (colorist-grade, live on air): the «Цвет» panel.
//
// A video filter of our own («myobs_color_grade») on the input source itself, so the grade is in
// everything that shows the input: Program, Preview, tiles, multiview, layers, recordings. The same filter
// on a layer's own source grades only that layer in that input, after the input's grade (layers.hpp).
// GPU shader, float maths, the input rendered into a 16-bit float texture first (no 8-bit step in
// between: no banding added by the grade). CPU reference (ApplyGrade) = the same maths, for tests.
//
// Order of operations (one pass, per pixel; colour un-premultiplied first, alpha kept):
//   1. white balance and exposure - in LINEAR light (sRGB / Rec.709 primaries):
//        rgb *= wb * 2^exposure; wb = gains from temperature (R up / B down) and tint (G down),
//        normalised so the Rec.709 luma of the gains is 1 (the balance does not change brightness).
//   2. to VIDEO GAMMA: the sRGB transfer function (exact inverse of the decode the engine did), i.e.
//      the code values of the video as it came in - the space a colorist grades a Rec.709 timeline
//      in. Extended: negative values mirrored, values over 1 continue the curve.
//   3. offset: v += offset (per channel + master)
//   4. lift / gain (Resolve-like): v = gain * (v + lift * (1 - v)) - lift moves black, white stays;
//      gain scales, black stays.
//   5. gamma: v = v^(2^-gamma) for v > 0 (+gamma brightens the mids; black and white stay).
//   6. contrast around pivot: v = (v - pivot) * contrast + pivot.
//   7. hue rotation (degrees, around the grey axis), then saturation around Rec.709 luma.
//   8. curves (optional, 1D): master then per channel, baked into one 1024-entry table per channel.
//   9. LUT (.cube, 1D or 3D; manual trilinear in float, not the texture unit's 8-bit weights),
//      input = video gamma values mapped from DOMAIN_MIN..MAX; mixed with the input by intensity.
//  10. back to linear (sRGB decode), premultiplied again.
// Wheels: the puck (x, y) is a chroma direction like the vectorscope (x = Cb, y = Cr), turned into
// R G B with the Rec.709 YCbCr matrix (Y = 0): moving the puck toward a colour target adds that colour.
#pragma once

#include <obs.h>
#include <graphics/graphics.h>

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace myobs {

struct GradeWheel {
	float x = 0.0f, y = 0.0f; // puck, |(x, y)| <= 1
	float master = 0.0f;      // lift / gamma / offset: 0 = none; gain: 1 = none
};

struct CurvePoint {
	float x, y; // 0..1
};

struct Grade {
	GradeWheel lift, gamma, gain{0.0f, 0.0f, 1.0f}, offset;
	float contrast = 1.0f;    // 0..3
	float pivot = 0.435f;     // video gamma
	float saturation = 1.0f;  // 0..4
	float hue = 0.0f;         // degrees -180..180
	float temperature = 0.0f; // -100..100 (+ warmer)
	float tint = 0.0f;        // -100..100 (+ magenta)
	float exposure = 0.0f;    // stops -5..5
	// curves: 0 master, 1 R, 2 G, 3 B; points sorted by x; empty or {0,0}-{1,1} = identity
	std::array<std::vector<CurvePoint>, 4> curves;
	std::string lutPath; // .cube file ("" = none)
	float lutAmount = 1.0f;
	bool bypass = false; // before / after: the input as it is

	bool IsIdentity() const; // nothing to do (bypass or every control at rest, no LUT)
};

// A .cube LUT (Adobe / Resolve format): 1D or 3D, values in data (R G B per entry; 3D with R fastest).
// Read: TITLE, LUT_1D_SIZE / LUT_3D_SIZE, DOMAIN_MIN / MAX, LUT_1D / 3D_INPUT_RANGE, comments (also after
// the values), LF / CRLF / CR line ends, a UTF-8 BOM; other keywords are skipped. A Resolve «shaper»
// file (a 1D table followed by a 3D one) is baked into one 3D table (33..65) over the shaper's range;
// a 1D table longer than kGpuLut1d is resampled to it (what the GPU table holds). Values must be
// finite numbers; the error says which line is wrong.
constexpr int kMaxLut3d = 129, kMaxLut1d = 65536, kGpuLut1d = 4096;
constexpr size_t kMaxLutFileBytes = 256u * 1024u * 1024u;
struct CubeLut {
	bool is3d = false;
	int size = 0;
	float domainMin[3] = {0, 0, 0}, domainMax[3] = {1, 1, 1};
	std::vector<float> data;
	std::string title;
	bool Valid() const { return size >= 2 && data.size() == (size_t)(is3d ? size * size * size : size) * 3; }
};
bool ParseCube(const std::string &text, CubeLut &lut, std::string *error = nullptr);
bool LoadCube(const std::string &path, CubeLut &lut, std::string *error = nullptr);

// What the shader gets (derived from a Grade): the CPU reference runs on the same numbers.
struct GradeParams {
	float wb[3];       // linear gains incl. exposure
	float offset[3];
	float lift[3];
	float gain[3];
	float gammaExp[3]; // exponents
	float contrast, pivot, sat;
	float hue[9];      // row-major rotation around grey
	float lutAmount;
	int lutKind;       // 0 none, 1 = 1D, 2 = 3D
	bool curves;
};
GradeParams MakeParams(const Grade &g, const CubeLut *lut);
// 1024 entries x RGB (master folded in); empty when the curves are identity
constexpr int kCurveSize = 1024;
std::vector<float> BakeCurves(const Grade &g);
float CurveValue(const std::vector<CurvePoint> &pts, float x); // monotone cubic through the points

// CPU reference of the shader: rgb in LINEAR light (un-premultiplied), result linear.
void ApplyGrade(const GradeParams &p, const CubeLut *lut, const std::vector<float> &curveTable, float rgb[3]);
// the LUT lookup alone (video gamma in / out), trilinear (3D) or linear (1D)
void LutLookup(const CubeLut &lut, const float in[3], float out[3]);
float SrgbEncode(float v);
float SrgbDecode(float v);
// the wheel's R G B (chroma only, Y = 0) for a puck position
void WheelRgb(float x, float y, float rgb[3]);

// Grade <-> obs_data (the filter's settings, the project file); obs_data: new reference
obs_data_t *GradeToData(const Grade &g);
Grade GradeFromData(obs_data_t *d);
std::string GradeToJson(const Grade &g);
Grade GradeFromJson(const std::string &json);

// The filter on an input source (any thread). Set creates the filter when needed; the picture takes a
// change on the next engine frame (libobs applies settings of video sources in their tick).
constexpr const char *kGradeFilterId = "myobs_color_grade";
void RegisterGradeFilter(); // once, after obs_startup (Switcher does it)
void SetInputGrade(obs_source_t *input, const Grade &g);
Grade InputGrade(obs_source_t *input);
bool HasInputGrade(obs_source_t *input);
void SetInputGradeBypass(obs_source_t *input, bool bypass);
// The same grade on any other source that can carry filters - a layer of an input (Switcher::SetLayerGrade
// puts it on the layer's own source «myobs_layer», so only that use of the input is graded, after the
// input's own grade). GradeActive: the holder's grade changes the picture (not identity, not bypassed).
bool GradeActive(obs_source_t *holder);
// Graphics thread: draws `tex` (w x h; 8-bit sRGB or 16-bit float linear, premultiplied) through the grade
// of `holder` at the current matrix into the current target (16-bit float wanted). false = nothing drawn
// (no grade / identity): the caller draws the texture itself. Used by MERGE, which draws inputs apart.
bool DrawGraded(obs_source_t *holder, gs_texture_t *tex, uint32_t w, uint32_t h);
// LUT files are read on a worker thread (never the window or the graphics thread); until the new file
// is read the previous LUT stays on the picture. The file of the grade could not be used: its error
// ("" = fine / none / still reading; core/messages.hpp templates, translated by the program).
std::string InputGradeLutError(obs_source_t *input);
enum class LutState { None, Loading, Ready, Error };
LutState InputGradeLutState(obs_source_t *input);

} // namespace myobs
