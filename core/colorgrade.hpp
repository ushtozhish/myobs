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
//  7b. ZONES (shadows / mids / highlights by Rec.709 luma, Edius-style edges: shadows up to sEnd, a smooth
//      transition to the mids from mBegin, mids up to mEnd, a smooth transition to the highlights from
//      hBegin - the three ranges always add up to 1, no steps).
//      First the SELECTION (Edius «Limit», Resolve qualifier): pixels picked by hue (vectorscope angle, the
//      range may wrap around), saturation (chroma / 0.5) and luminance, each range begin..end fully, with a
//      smooth slope on both sides, each on / off; the weight is the product. The selected pixels get a hue
//      rotation («turn the cast»), a saturation (0 = the cast removed: grey), a brightness. Then per zone
//      (weights blended): hue rotation, saturation, balance (green <-> magenta, blue <-> yellow: luma-neutral
//      offsets), brightness. After the primaries (the cast is what the light left after the balance) and
//      before curves and the LUT. «Show zones» / «Show the selection» paint them - in the panel only.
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

// One tonal zone (0 shadows, 1 mids, 2 highlights)
struct GradeZone {
	float hue = 0.0f;    // degrees -180..180
	float sat = 1.0f;    // 0..2
	float green = 0.0f;  // balance -1 green .. +1 magenta
	float yellow = 0.0f; // balance -1 blue .. +1 yellow
	float bright = 0.0f; // -1..1
	bool IsIdentity() const { return hue == 0.0f && sat == 1.0f && green == 0.0f && yellow == 0.0f && bright == 0.0f; }
};
// One range of the selection (Edius «Limit»): fully selected begin..end, a smooth slope below and above
struct GradeRange {
	bool on = false;
	float begin = 0.0f, end = 1.0f;
	float slopeLow = 0.0f, slopeHigh = 0.0f;
};
// The selection («Выборка»): by hue, saturation and luminance; what is selected is corrected
struct GradeCast {
	bool on = false;
	// hue: degrees on the vectorscope (x = Cb, y = Cr): green -130, magenta +50, skin ~+123; the range may
	// pass ±180 (begin..end with begin <= end, both in -360..360; the width with the slopes <= 360)
	GradeRange hue{true, -145.0f, -115.0f, 15.0f, 15.0f};
	GradeRange sat{true, 0.0f, 0.18f, 0.0f, 0.26f}; // chroma / 0.5 (1 = a strong colour); the default: greys
	GradeRange lum{false, 0.0f, 1.0f, 0.0f, 0.0f};  // Rec.709 luma, video gamma
	float shift = 0.0f;  // hue rotation of the selected pixels, degrees -180..180 («turn the cast»)
	float sat2 = 0.0f;   // their saturation 0..2: 0 = the cast removed (grey), 1 = as it is
	float bright = 0.0f; // their brightness -1..1
	bool show = false;   // «Show the selection» (the panel's picture only)
	bool Active() const { return on && (shift != 0.0f || sat2 != 1.0f || bright != 0.0f); }
};
// an old «remove a colour cast» (hue, width, strength, protect saturated, zones) as a selection
GradeCast CastFromLegacy(bool on, float hue, float width, float strength, float protect, const bool zone[3], const float zoneEdges[4]);
constexpr float kZoneBalance = 0.3f; // a balance of 1 = this much chroma (video gamma)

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
	std::array<GradeZone, 3> zones;
	// luma (video gamma), Edius-style: shadows up to [0], transition to the mids up to [1], mids up to [2],
	// transition to the highlights up to [3]; 0 <= [0] <= [1] <= [2] <= [3] <= 1
	std::array<float, 4> zoneEdges{0.2f, 0.4f, 0.6f, 0.8f};
	bool showZones = false;                // paint the zones (shadows blue, mids grey, highlights yellow)
	GradeCast cast;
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
	// zones (7b)
	bool zones;        // anything of 7b to do
	bool showZones;
	float zEdges[4];
	float zHue[3];     // radians
	float zSat[3];
	float zBal[3][3];  // RGB offset of each zone's balance
	float zBright[3];
	bool cast;           // the selection corrects something
	bool showSel;        // paint the selection (the panel's picture)
	float qOn[3];        // hue, sat, lum ranges used (1) or not (0)
	float qHue[4];       // radians: begin, end, slope low, slope high
	float qSat[4];       // chroma (not / 0.5): begin, end, slopes
	float qLum[4];
	float qShift, qSat2, qBright;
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
// zone weights (sum 1) of a luma (video gamma)
void ZoneWeights(const GradeParams &p, float luma, float w[3]);
// the luma-neutral RGB offset of a zone balance
void ZoneBalanceRgb(float green, float yellow, float rgb[3]);
// «make neutral» eyedropper: `video` = a colour of the GRADED picture (video gamma 0..1) that should be grey;
// zone `zone`'s balance gets the opposite shift (exact when curves / LUT are at rest; another click refines).
// false when the colour lies outside that zone (weight < 5 %).
bool NeutralizeZone(Grade &g, int zone, const float video[3]);
// the hue (degrees, vectorscope angle) of a colour (video gamma) - the cast eyedropper
float CastHueOf(const float video[3]);
// the saturation of a colour as the selection measures it (chroma / 0.5, video gamma)
float CastSatOf(const float video[3]);
// the selection's weight of a colour (video gamma) 0..1 (1 = fully selected; 0 when the selection is off)
float SelectionWeight(const GradeCast &c, const float video[3]);
// one range's weight of a value (hue: degrees, wraps; others: as stored)
float RangeWeight(const GradeRange &r, float x, bool wraps);
// the selection eyedropper: the hue range centred on the clicked colour (its width and slopes kept), on
void PickSelection(GradeCast &c, const float video[3]);
// a colour of the hue bar at an angle (degrees, vectorscope) - the same colours the bar in the panel shows
void HueBarRgb(float degrees, float rgb[3]);
// built-in zone presets: 0 «green light: remove in greys», 1 «magenta light: remove in greys», 2 «shadows
// cooler», 3 «highlights warmer». Only the zones / cast part of `g` is replaced (the rest kept).
constexpr int kZonePresets = 4;
const char *ZonePresetName(int i); // English (translated by the program, context "Color")
void ApplyZonePreset(int i, Grade &g);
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
// «Show zones» paints the zones only in the «Цвет» panel's own picture, never on air: the panel's grab sets
// this around its render (graphics thread); every other render of the input draws the grade without the zones.
void SetZonesViewRender(bool on);
// the selection eyedropper is armed: the panel's picture shows the colours WITHOUT the selection's correction
// (the cast already removed would give back a grey); on air never affected
void SetSelectionPickView(bool on);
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
