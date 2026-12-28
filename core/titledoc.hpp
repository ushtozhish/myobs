// MyOBS Title Designer: the title document («.myobstitle»), its animation and its data (no Qt, no GPU).
//
// A document is a canvas (the project's format or its own size) with layers drawn bottom to top: text,
// rectangle, ellipse, line, picture, logo, timer / clock (a text with {timer} / {clock}) and groups.
// Every layer maps its own box [0..W] x [0..H] into its parent (the canvas, or the box of its group):
//   parent = T(X, Y) * R(rotation) * S(scale) * T(-anchor * size)
// so X, Y is where the anchor point (0..100 % of the box) sits. Values in the UI's units: pixels of the
// document's canvas, degrees, percent.
//
// Animation (After Effects style): any property of a layer can have a track of key frames (time in seconds
// from the start of the title, value, the curve to the next key). Three markers cut the time line into
// phases (vMix GT «Storyboard»: TransitionIn / Continuous / TransitionOut):
//   In   = 0 .. inEnd          plays when the title appears,
//   Hold = inEnd .. outStart   stays (the time stops at inEnd) or loops this part (loopHold),
//   Out  = outStart .. end     plays when the title goes; after it the title is gone.
// The simple level («Появление», «Уход», «Цикл» of a layer: preset, duration, delay, curve) GENERATES key
// frames (Keyframe::gen) - they are made again from the layer's values whenever those change, and become
// the layer's own keys once moved on the time line.
//
// Data fields: a text layer with a `field` name («Имя», «Должность») takes its text from the input's
// settings (key "fields"), changed without the designer: tile «Текст», commands title/set, title/next,
// title/prev, title/row (hot keys, OSC, MIDI, triggers). `rows` (a list typed by hand or read from a CSV
// file, vMix «Data Source») fill all fields at once: «next» / «previous» row.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

typedef struct obs_data obs_data_t;

namespace myobs {
namespace title {

enum class LayerType { Text = 0, Rect, Ellipse, Line, Image, Logo, Timer, Group };
constexpr int kLayerTypes = 8;
const char *LayerTypeWord(LayerType t);   // "text", "rect"... (saved)
const char *LayerTypeName(LayerType t);   // English, translated by the program (context "Titles")
bool IsTextLayer(LayerType t);            // text or timer / clock
bool IsShapeLayer(LayerType t);           // rectangle, ellipse, line

// the animatable properties (saved by word; new ones are appended)
// RotX, RotY, Z: 3D - the layer turned around its anchor's horizontal / vertical axis and moved toward (−) or
// away from (+) the viewer, seen in perspective (Doc::persp)
enum class Prop { X = 0, Y, W, H, Rotation, AnchorX, AnchorY, ScaleX, ScaleY, Opacity, CropL, CropT, CropR, CropB, Blur, Reveal, RotX, RotY, Z };
constexpr int kProps = 19;
const char *PropWord(Prop p);
const char *PropName(Prop p); // English (context "Titles")
bool PropFromWord(const std::string &w, Prop &out);
struct PropRange {
	double lo, hi, def;
	int dec;
	const char *unit;
};
PropRange PropLimits(Prop p);

// curve from a key to the next one
enum class Ease { Linear = 0, In, Out, InOut, BackIn, BackOut, ElasticIn, ElasticOut, Hold };
constexpr int kEases = 9;
const char *EaseWord(Ease e);
const char *EaseName(Ease e);
bool EaseFromWord(const std::string &w, Ease &out);
double EaseValue(Ease e, double p); // p 0..1 -> 0..1 (back / elastic go beyond)

struct Keyframe {
	double t = 0.0;
	double v = 0.0;
	Ease ease = Ease::Linear;
	bool gen = false; // made by a simple animation (made again when the layer changes)
};
struct Track {
	Prop prop = Prop::X;
	std::vector<Keyframe> keys; // sorted by t
};

// the simple level: presets
enum class Preset {
	None = 0, Fade, SlideLeft, SlideRight, SlideTop, SlideBottom, WipeLeft, WipeRight, WipeTop, WipeBottom,
	Scale, Rotate, TypeLetters, TypeWords, Blur,
	/* 0.17: more motion and 3D */
	Zoom,        // from big and blurred (in) / grows and fades (out)
	Pop,         // from nothing with an overshoot
	Drop,        // falls from above and bounces (in) / falls down (out)
	Unfold,      // opens from a line (height)
	Stretch,     // opens sideways (width)
	SlideBlurLeft, SlideBlurRight, // a fast slide with a motion blur
	FlipX,       // 3D: turns over the horizontal axis
	FlipY,       // 3D: turns over the vertical axis
	Door,        // 3D: swings like a door
	FlyFar,      // 3D: comes from the distance (in) / flies away into the distance (out)
	FlyCamera,   // 3D: comes from behind the camera (in) / flies at the viewer (out)
	Spin3D,      // 3D: a full turn around the vertical axis
	Tumble       // 3D: falls in tumbling (in) / tumbles away (out)
};
constexpr int kPresets = 29;
bool PresetIs3D(Preset p);
enum class LoopPreset {
	None = 0, Pulse, Blink, Bob, Spin, Sway,
	/* 0.17 */
	Crawl,       // ticker: runs right to left across the canvas, again and again (one pass = the cycle)
	Roll,        // credits: run up from below the canvas over the top (one pass = the cycle)
	Swing3D,     // 3D: sways around the vertical axis
	Float3D,     // 3D: rocks gently in depth
	Turn3D,      // 3D: keeps turning around the vertical axis
	Breathe,     // slow scale and opacity
	Shake        // a short nervous shake
};
constexpr int kLoopPresets = 13;
// curves offered by the simple level (Back / Elastic: overshoot at the end of an «in», at the start of an «out»)
enum class SimpleEase { Linear = 0, EaseIn, EaseOut, EaseInOut, Back, Elastic };
constexpr int kSimpleEases = 6;
const char *PresetName(Preset p, bool out); // «from the left» / «to the left»
const char *LoopPresetName(LoopPreset p);
const char *SimpleEaseName(SimpleEase e);

struct SimpleAnim {
	int preset = 0;       // Preset (in / out) or LoopPreset (loop)
	double dur = 0.5;     // s (loop: one cycle)
	double delay = 0.0;   // s after the start of its phase
	SimpleEase ease = SimpleEase::EaseOut;
	double amount = 0.0;  // loop: size of the motion (0 = the preset's own)
};

struct Gradient {
	bool on = false;
	int type = 0;           // 0 linear, 1 radial, 2 diamond, 3 conic (as titles.hpp GradientType)
	double angle = 0.0;     // degrees
	double cx = 0.5, cy = 0.5, scale = 1.0;
	std::vector<std::pair<double, uint32_t>> stops; // pos 0..1, colour 0xAABBGGRR
};

struct Layer {
	std::string id;
	std::string name;
	LayerType type = LayerType::Rect;
	std::string parent; // id of its group, "" = the canvas
	bool visible = true;
	bool locked = false;
	std::array<double, kProps> v{}; // the values without animation

	/* fill and stroke (shapes; text colour = fill) */
	uint32_t fill = 0xFFFFFFFF;
	Gradient grad;
	uint32_t stroke = 0xFF000000;
	double strokeW = 0.0;
	double radius = 0.0; // rounded corners of a rectangle (px)

	/* effects */
	bool shadow = false;
	uint32_t shadowColor = 0xA0000000;
	double shadowDist = 4.0, shadowAngle = 45.0, shadowBlur = 4.0;
	bool outline = false;
	uint32_t outlineColor = 0xFF000000;
	double outlineW = 3.0;

	/* text, timer / clock */
	std::string text;
	std::string field; // data field name, "" = fixed text
	std::string font = "Segoe UI";
	double size = 54.0;
	bool bold = false, italic = false;
	double letter = 0.0;   // extra space between letters, px
	double line = 1.0;     // line height x
	int align = 0;         // 0 left, 1 centre, 2 right
	int valign = 0;        // 0 top, 1 middle, 2 bottom
	bool shrink = true;    // smaller until it fits the box
	bool wrap = true;      // word wrap
	bool caps = false;     // ALL CAPITALS
	bool revealWords = false; // typewriter by words (else by letters)

	/* a bar of the input's timer: this layer is cropped from the right by the timer's progress
	 * (0 off, 1 the time left: full at the start, empty at zero, 2 the time passed: grows) - any layer */
	int timerBar = 0;

	/* picture / logo */
	std::string asset; // id in Doc::assets
	int fit = 1;       // 0 stretch, 1 fit inside, 2 fill (crop)

	/* rectangle: its width follows the text of these layers (+ fitPad on each side) */
	// (W = the widest of their texts + 2 * fitPad + fitExtra; any layer with a size, also a group)
	std::vector<std::string> fitIds;
	double fitPad = 0.0, fitExtra = 0.0;

	SimpleAnim in, out, loop;
	std::vector<Track> tracks;

	double Get(Prop p) const { return v[(int)p]; }
	void Set(Prop p, double x) { v[(int)p] = x; }
	const Track *FindTrack(Prop p) const;
	Track *FindTrack(Prop p);
	Track &TrackOf(Prop p); // made when missing
};

struct Asset {
	std::string id, name; // name: the file name it came from (for its extension)
	std::string data;     // base64 of the file
};

struct DataRows {
	std::vector<std::string> columns;
	std::vector<std::vector<std::string>> rows;
	std::string csv; // the file the rows came from ("" = typed by hand)
};

struct Doc {
	int w = 1920, h = 1080;
	bool projectSize = true; // the canvas follows the project's format
	double inEnd = 1.0, outStart = 3.0, end = 4.0;
	bool loopHold = true;    // Hold plays inEnd..outStart again and again (when it has key frames)
	bool waitOut = true;     // a CUT / FADE away from the title waits for its Out (false: cut it off)
	int textFadeMs = 300;    // a new text on air crossfades
	double persp = 1600.0;   // 3D: the viewer's distance from the canvas, px (smaller = stronger perspective)
	std::string tpl;         // the template it was made from
	std::vector<Layer> layers;
	std::vector<Asset> assets;
	DataRows data;

	int Find(const std::string &id) const;
	std::string NewId(const std::string &base) const;
	std::vector<std::string> Fields() const; // field names, in layer order, each once
	const Asset *FindAsset(const std::string &id) const;
};

// ---- JSON (the «.myobstitle» file = this JSON; pictures inside, base64) ----
constexpr const char *kFileFormat = "myobstitle";
constexpr const char *kFileExt = ".myobstitle";
std::string ToJson(const Doc &d, bool pretty = false);
bool FromJson(const std::string &json, Doc &out, std::string *error = nullptr);
void WriteDoc(obs_data_t *o, const Doc &d);
Doc ReadDoc(obs_data_t *o);

// ---- animation ----
double Value(const Layer &l, Prop p, double t);
// all values of a layer at time t
std::array<double, kProps> Values(const Layer &l, double t);
// the keys of the simple animations made again (In, Out, Loop) from the layer's values
void Regenerate(Doc &d, Layer &l);
void RegenerateAll(Doc &d);
// a key at t (replaces one within 1 ms): the track becomes the layer's own (gen keys of it kept)
void SetKey(Layer &l, Prop p, double t, double v, Ease e = Ease::InOut);
bool RemoveKey(Layer &l, Prop p, double t);
// the layer changed at time t: a property with keys of its own gets a key there, else its value changes
// (and its generated keys follow). Returns true if a key was set.
bool EditValue(Doc &d, Layer &l, Prop p, double t, double v);
bool HasOwnKeys(const Layer &l, Prop p);
double Duration(const Doc &d);

// ---- geometry ----
struct Affine {
	double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0; // x' = a x + c y + e, y' = b x + d y + f
	void Map(double x, double y, double &ox, double &oy) const
	{
		ox = a * x + c * y + e;
		oy = b * x + d * y + f;
	}
	Affine operator*(const Affine &o) const; // this after o
	Affine Inverse() const;
};
// box of the layer -> its parent (W, H may be the fitted ones: sizes = runtime sizes or nullptr)
Affine LocalMatrix(const std::array<double, kProps> &v);
// box of the layer -> canvas, through its groups, at time t
Affine CanvasMatrix(const Doc &d, int index, double t, const std::map<std::string, std::pair<double, double>> *sizes = nullptr);

// 3D: a projective map (x', y', w') = H (x, y, 1), point = (x'/w', y'/w')
struct Homography {
	double m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; // row major
	bool Map(double x, double y, double &ox, double &oy) const; // false: behind the viewer
	Homography operator*(const Homography &o) const;
	Homography Inverse() const;
	static Homography From(const Affine &a);
};
bool Has3D(const std::array<double, kProps> &v); // RotX, RotY or Z used
// box of the layer -> its parent with 3D: the parent's affine map M (parent -> canvas) gives where the
// canvas centre is (the perspective's centre) and its scale; persp = Doc::persp in canvas px
Homography LocalHomography(const std::array<double, kProps> &v, const Affine &parentToCanvas, double canvasCx, double canvasCy, double persp);
// box of the layer -> canvas with 3D (the designer's outline and hit test)
Homography CanvasHomography(const Doc &d, int index, double t, const std::map<std::string, std::pair<double, double>> *sizes = nullptr);
// group / layer order for drawing: indices bottom to top, children right after their group (depth first)
std::vector<int> DrawOrder(const Doc &d);
int Depth(const Doc &d, int index);
bool IsInside(const Doc &d, int index, const std::string &groupId); // in that group (any depth)

// ---- the player: phases In / Hold / Out on the engine's frame clock ----
struct Player {
	enum class Phase { Hidden = 0, In, Hold, Out };
	Phase phase = Phase::Hidden;
	double t = 0.0;     // time on the time line
	double holdT = 0.0; // time spent in Hold
	enum Event { Appeared = 1, Gone = 2 };
	int events = 0;     // since TakeEvents

	void Start(const Doc &d);     // the title appears: In from 0
	void Leave(const Doc &d);     // the title goes: Out from outStart
	void Stop();                  // gone at once (no Out)
	void Advance(const Doc &d, double dt);
	bool Visible() const { return phase != Phase::Hidden; }
	double OutLeft(const Doc &d) const; // s until gone if it left now (Out running: what is left)
	int TakeEvents()
	{
		const int e = events;
		events = 0;
		return e;
	}
};

// ---- data ----
// CSV text -> rows (first line = column names; separator , ; or tab, whichever the first line has most;
// quotes "" as in RFC 4180; a UTF-8 BOM is skipped)
bool ParseCsv(const std::string &text, DataRows &out);
// the row's values by column name = field name (case not minded); missing fields keep their text
std::map<std::string, std::string> RowValues(const DataRows &rows, int row);
std::string Lower(const std::string &utf8); // ASCII and Cyrillic (incl. Kazakh) to lower case

// ---- templates ----
// legacy title settings (titles.cpp keys: title, subtitle, box, accent, position...) -> a document that
// looks the same. The 8 built-in templates are made this way.
Doc FromLegacy(obs_data_t *legacySettings, uint32_t canvasW, uint32_t canvasH);
// a built-in template (TitleTemplates() ids) in the new format
Doc BuiltinTemplate(const std::string &id, uint32_t canvasW, uint32_t canvasH);

// the style library (0.17): ready titles drawn in the new format, by category
struct StyleInfo {
	const char *id;
	const char *category; // English (context "Titles"): Lower thirds, News, Timers and clocks...
	const char *name;     // English (context "Titles")
};
const std::vector<StyleInfo> &Styles();
// a style as a document for this canvas; false: no such id
bool StyleDoc(const std::string &id, uint32_t canvasW, uint32_t canvasH, Doc &out);

// animation presets for a whole title (0.17): In / Out / Loop of every layer at once, with a stagger
struct MotionPreset {
	const char *id;
	const char *name; // English (context "Titles")
};
const std::vector<MotionPreset> &MotionPresets();
// applies to the layers `ids` (empty: every layer that is not in a group); stagger = s between layers
void ApplyMotionPreset(Doc &d, const std::string &id, const std::vector<std::string> &ids, double stagger);
// a new empty document with one text layer
Doc NewDoc(uint32_t canvasW, uint32_t canvasH);
// a new layer of a type, centred on the canvas, with a name and id not used yet
Layer NewLayer(const Doc &d, LayerType type);

// ---- base64 (pictures in the file) ----
std::string Base64Encode(const std::vector<uint8_t> &bytes);
std::vector<uint8_t> Base64Decode(const std::string &text);

} // namespace title
} // namespace myobs
