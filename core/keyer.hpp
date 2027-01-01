// MyOBS keyer of an input (Chroma Key / Luma Key with garbage and holdout masks): the «Кей» window.
//
// A video filter of our own («myobs_key») on the input source, so the key is in everything that shows the
// input: Program, Preview, tiles, multiview, layers (an input keyed and used as a layer of another input
// lets that input show through), overlays, MERGE, recordings, NDI with alpha. It sits UNDER the colour
// correction («myobs_color_grade»): first the key, then the colour. GPU, 16-bit float textures between
// the passes. CPU reference (KeyMatte, KeyPixel, RasterKeyMasks) = the same maths, for the tests.
//
// Why this algorithm (chroma): a screen-relative colour difference in Rec.709 Y'CbCr (video gamma, the
// space the camera's signal and its 4:2:2 / 4:2:0 chroma live in), as Keylight / IBK do, generalised to
// any screen colour:
//   c = (Cb, Cr) of the pixel, u = direction of the screen colour's chroma, |S| = its length;
//   along = c·u (how much of the pixel's colour points to the screen), perp = |c − along·u| (colour
//   that points elsewhere: skin, yellow, cyan);
//   k = gain · (along − balance · perp) / |S|           1 = the screen itself, 0 = no screen in it.
// Unlike a distance threshold (OBS: CbCr distance with similarity / smoothness) k is proportional to the
// amount of screen in the pixel: a hair / motion-blur pixel that is half screen gives k ≈ 0.5, so the
// matte is truly partial instead of a hard band; dark pixels (c ≈ 0) stay opaque; colours next to the
// screen's hue (yellow, cyan for green) are protected by the perp term (balance). Then
//   alpha = 1 − clamp((k − lo) / (hi − lo)),  hi = 1 − range, lo = hi − softness,
//   clip black / white (levels on the matte, Keylight), shrink / grow (min / max), edge blur (Gaussian),
//   garbage masks cut (alpha ·= 1 − g), holdout masks protect (alpha = max(alpha, h)).
// Colour of what stays: screen subtraction (Keylight): the pixel P = α·F + (1 − α)·S, so α·F = P − (1 − α)·S
// gives the foreground's own colour in semi-transparent zones (no green fringe); then spill suppression in the
// same chroma plane: s = spill · max(0, along − balance/2 · perp) of the screen's chroma is removed and replaced
// by the chosen tone (grey tone = neutral, luminance kept: Y' never changes). Half the balance: a green cast on
// skin (chroma mostly away from the screen) is still taken out, yellow keeps its colour.
// Luma: Y' (Rec.709, video gamma) with threshold and softness; invert keeps the dark part instead.
#pragma once

#include <obs.h>

#include <cstdint>
#include <string>
#include <vector>

namespace myobs {

/* a point of a mask outline: frame coordinates 0..1 (x right, y down); handles are offsets from the point */
struct KeyPoint {
	float x = 0.0f, y = 0.0f;
	float inX = 0.0f, inY = 0.0f;   // handle toward the previous point
	float outX = 0.0f, outY = 0.0f; // handle toward the next point
	bool curve = false;             // Bezier (handles used) or a straight corner
};

enum class MaskKind { Garbage = 0, Holdout = 1 };

struct KeyMask {
	std::string name;
	MaskKind kind = MaskKind::Garbage; // garbage: cut out; holdout: protect from the key
	bool enabled = true;
	bool invert = false;   // the outside instead of the inside
	bool subtract = false; // combined with the masks of its kind before it: add (union) or subtract
	float feather = 0.0f;  // width of the soft edge, pixels of a 1080-line frame (scaled with the picture)
	std::vector<KeyPoint> points; // a closed outline; fewer than 3 points = not applied
};

// «Метки ИИ»: an object picked by clicks on the picture (Segment Anything, aisegment.hpp) - kept (the person's
// desk, a DJ console: forced opaque) or removed (a cupboard, someone behind: forced transparent). For a still
// camera: the mask is found once and kept with the key; the points stay too, to find it again («Пересчитать»).
struct KeyMark {
	float x = 0.5f, y = 0.5f; // frame coordinates 0..1
	bool positive = true;     // a point of the object, or «not this» (trims the object's mask)
};
struct KeyObject {
	std::string name;
	bool remove = false;             // removed (forced transparent) or kept (forced opaque)
	bool enabled = true;
	std::vector<KeyMark> marks;
	std::vector<uint8_t> mask;       // maskW x maskH, 0..255; empty = not found yet
	uint32_t maskW = 0, maskH = 0;
};

// Ai: «AI: человек» - the person cut out by a neural network (aimatte.hpp), no screen needed
enum class KeyMode { Chroma = 0, Luma = 1, Ai = 2 };

struct Key {
	KeyMode mode = KeyMode::Chroma;
	bool bypass = false;                        // off: the input as it is (the settings stay)
	float screen[3] = {0.25f, 0.65f, 0.30f};    // colour of the background, sRGB code values 0..1
	float range = 0.12f;                        // how far from the screen colour still counts as fully screen
	float softness = 0.70f;                     // width of the soft transition
	float gain = 1.0f;                          // strength (Keylight's Screen Gain)
	float balance = 0.7f;                       // protection of colours of other hues (Screen Balance)
	float spill = 1.0f;                         // spill suppression 0..1
	float spillTone[3] = {0.5f, 0.5f, 0.5f};    // what replaces the spill (grey = neutral), sRGB
	float spillLuma = 1.0f;                     // brightness kept where spill was removed: 1 = fully, 0 = the plain subtraction
	float noise = 0.5f;                         // the matte from the pixel and its two neighbours (compression noise on the screen)
	float lumaThreshold = 0.5f, lumaSoftness = 0.1f;
	bool lumaInvert = false;                    // luma: keep the dark part (remove a white background)
	float clipBlack = 0.0f, clipWhite = 1.0f;   // matte levels
	float choke = 0.0f;                         // shrink (−) / grow (+) of the matte, pixels at 1080 lines
	float blur = 0.0f;                          // edge blur, pixels at 1080 lines
	int aiQuality = 1;                          // AI: 0 fast, 1 accurate, 2 maximum (AiQuality)
	std::vector<KeyMask> masks;
	std::vector<KeyObject> objects; // «Метки ИИ»: matte = max(matte, kept) · (1 − removed), after the masks
};

// the shader's numbers (derived from a Key): the CPU reference runs on the same numbers
struct KeyParams {
	int mode = 0;
	float scr[3];       // screen, video gamma
	float u[2];         // unit chroma direction of the screen (Cb, Cr)
	float scrLen;       // its chroma length
	float gain, balance, lo, hi, clipBlack, clipWhite;
	float spill, spillLuma, noise;
	float tone[2];      // chroma of the spill tone / scrLen
	float dom[3];       // 1 on the screen's strongest channel (green / blue screen), 0 on the others
	float domW;         // its Rec.709 weight
	float lumaLo, lumaSoft;
	bool lumaInvert;
};
KeyParams MakeKeyParams(const Key &k);

// Rec.709 Y'CbCr of video-gamma RGB
void KeyYCbCr(const float rgb[3], float &y, float &cb, float &cr);
// the matte of one pixel (video gamma, un-premultiplied): 1 = keep, 0 = removed; range / softness and
// clip black / white applied (shrink / grow, blur, noise averaging and masks are neighbourhood / shape
// operations)
float KeyMatte(const KeyParams &p, const float rgb[3]);
// the colour of a pixel that stays with key alpha `a` (screen subtraction by the pixel's own coverage - its
// matte before shrink / blur, never below `a` - scaled by «spill suppression», then the spill in chroma mode):
// rgb in video gamma, un-premultiplied; out = the foreground colour, un-premultiplied, video gamma
void KeyPixel(const KeyParams &p, float a, const float rgb[3], float out[3]);

// a point on the segment from point a to point b, t 0..1 (cubic Bezier when either end is a curve)
void KeySegmentPoint(const KeyPoint &a, const KeyPoint &b, float t, float &x, float &y);
// the outline in pixels of a w x h frame, curves flattened (tolerance in pixels)
std::vector<std::pair<float, float>> KeyMaskOutline(const KeyMask &m, int w, int h, float tolerancePx = 0.2f);
// coverage of one mask on a w x h grid (0..1, anti-aliased, feathered, inverted when asked)
void RasterKeyMask(const KeyMask &m, int w, int h, std::vector<float> &out);
// all masks of a key on a w x h grid: garbage and holdout coverage (empty vectors when there are none)
void RasterKeyMasks(const std::vector<KeyMask> &masks, int w, int h, std::vector<float> &garbage, std::vector<float> &holdout);
bool KeyHasMasks(const std::vector<KeyMask> &masks, MaskKind kind);
// «Метки ИИ»: the objects with a mask, on a w x h grid: kept and removed coverage 0..1 (empty when none)
void RasterKeyObjects(const std::vector<KeyObject> &objects, int w, int h, std::vector<float> &keep, std::vector<float> &remove);
bool KeyHasObjects(const std::vector<KeyObject> &objects);
// an object's mask in the key's settings: run-length (value, run) bytes in base64 - a few hundred bytes for a
// mask of one object; decoding gives exactly `size` bytes or nothing
std::string EncodeKeyObjectMask(const std::vector<uint8_t> &mask);
std::vector<uint8_t> DecodeKeyObjectMask(const std::string &text, size_t size);

// presets: 0 green screen, 1 blue screen, 2 luma: white background, 3 luma: black background
constexpr int kKeyPresets = 4;
Key KeyPreset(int which);
const char *KeyPresetName(int which); // English (QT_TRANSLATE_NOOP "Core")

// Key <-> obs_data (the filter's settings, the project file); obs_data: new reference
obs_data_t *KeyToData(const Key &k);
Key KeyFromData(obs_data_t *d);
std::string KeyToJson(const Key &k);
Key KeyFromJson(const std::string &json);

// The filter on an input source (any thread). SetInputKey creates it when needed, always under the
// colour correction; the picture takes a change on the next engine frame.
constexpr const char *kKeyFilterId = "myobs_key";
void RegisterKeyFilter(); // once, after obs_startup (Switcher does it)
void SetInputKey(obs_source_t *input, const Key &k);
Key InputKey(obs_source_t *input);
bool HasInputKey(obs_source_t *input);
void RemoveInputKey(obs_source_t *input);
void SetInputKeyBypass(obs_source_t *input, bool bypass);

// The «Кей» window's picture (graphics thread, inside a texture render of w x h): the input as it comes
// into the key, the matte (masks included, white = stays), or the result (the input as everywhere).
enum class KeyView { Source = 0, Matte = 1, Result = 2 };
void DrawKeyView(obs_source_t *input, KeyView view, uint32_t w, uint32_t h);
// tests: the matte texture of the last render (before the masks), read back (graphics context entered inside)
bool ReadKeyMatte(obs_source_t *input, std::vector<float> &out, uint32_t &w, uint32_t &h);
// «Метки ИИ»: the input as it comes into the key (sRGB RGBA 8-bit, at most maxSide on its long side), for the
// object network; false until the key has drawn it (it starts drawing it on this call: ask again a frame later)
bool SnapshotKeyInput(obs_source_t *input, std::vector<uint8_t> &rgba, uint32_t &w, uint32_t &h, uint32_t maxSide = 1024);

// What the keys cost («Аналитика»): per keyed input, GPU time of one key render (measured while
// SetKeyTiming(true), -1 = not measured / not possible), CPU time of its render calls per frame.
struct KeyCost {
	std::string input;
	bool luma = false;
	int masks = 0;
	uint32_t width = 0, height = 0;
	double gpuMs = -1.0;   // one render of the key
	double cpuMs = 0.0;    // all its render calls of one frame (submitting the passes)
	double renders = 0.0;  // render calls per frame (program, preview, tile, multiview ...)
};
std::vector<KeyCost> KeyCosts();
void SetKeyTiming(bool on);

// «AI: человек»: the state of an input's network (false: the input has no AI key running)
struct AiStatus;
bool InputAiStatus(obs_source_t *input, AiStatus &out);
// tests: wait until the input's network has given an alpha for its newest frame (ms)
bool WaitInputAi(obs_source_t *input, int ms);
// «AI: человек» delays the picture by the network's time; the input's sound waits as long (added to its sync
// offset). The operator's own sound delay is the rest: read / set it with these, never the raw sync offset.
int64_t InputAiAudioDelayNs(obs_source_t *input);
int64_t InputSoundDelayNs(obs_source_t *input);
void SetInputSoundDelayNs(obs_source_t *input, int64_t ns);

} // namespace myobs
