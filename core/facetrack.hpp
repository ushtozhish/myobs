// MyOBS «Лицо»: face tracking for the face effects (face.hpp) - no engine in here (tests, a desktop harness).
//
// Networks (Google MediaPipe, Apache-2.0; converted from the official TFLite files by tools/face/tflite_to_onnx.py,
// installed to bin/64bit/ai): BlazeFace short range (face_detection_short_range.onnx, 128 x 128, boxes + 6 key
// points) finds faces; Face Mesh (face_landmark.onnx, 192 x 192) gives 468 points of each face (x, y, depth z)
// in a square crop turned upright by the eyes. As MediaPipe does, a found face is followed by its own points
// (the crop of the next frame comes from the points of this one): the detector runs again only while faces
// are missing (every few frames), so most frames cost one small network per face.
// ONNX Runtime comes from aimatte.cpp (DirectML first, the processor when there is none / MYOBS_AI_CPU).
// The points are smoothed over time (One-Euro filter, as MediaPipe: still when the face is still, no lag on a
// fast turn), so masks do not tremble.
//
// What the tracker gives for every processed frame: the faces (smoothed points in the pixels of the frame it
// was given) and a FIELD - a low-resolution float picture of the whole frame: RG = where a pixel of the
// output samples the input (the warps: slimmer face, bigger eyes; offsets in 0..1 of the frame), B = the skin
// region (face oval without eyes, brows, lips; soft), A = the eyes (their sharpening).
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace myobs {

constexpr int kFacePoints = 468;
constexpr int kMaxFaces = 4;

struct FacePoint {
	float x = 0.0f, y = 0.0f, z = 0.0f; // pixels of the frame (z: depth, same scale, + away from the camera)
};

struct FaceShape {
	int id = 0;          // stays with a face while it is followed
	float score = 0.0f;  // the network's confidence 0..1
	std::array<FacePoint, kFacePoints> pts;
};

// the face's own axes on the picture (pixels): origin between the eye centres, ex = from the right eye's centre
// to the left eye's (the person's; the picture's left to right), ey = down the face with the same length. Both
// are the projection of the face's 3D axes: a turned head shortens ex (the foreshortening of glasses).
struct FaceAxes {
	float ox = 0.0f, oy = 0.0f;
	float exx = 0.0f, exy = 0.0f;
	float eyx = 0.0f, eyy = 0.0f;
	float iod = 0.0f; // the eye distance in 3D (pixels): the face's size
};
FaceAxes FaceAxesOf(const FaceShape &f);

// the masks (original art, data/face/masks): each is one or more pictures placed in face units
enum class FaceMaskKind { None = 0, Sunglasses, Carnival, Cat, Crown, Moustache, Medical, Count };
constexpr int kFaceMaskKinds = (int)FaceMaskKind::Count;
const char *FaceMaskName(FaceMaskKind k); // English for the interface (QT_TRANSLATE_NOOP "Core")
const char *FaceMaskKey(FaceMaskKind k);  // command / file name: none, sunglasses, carnival, cat, crown, moustache, medical
FaceMaskKind FaceMaskFromKey(const std::string &key);

struct FaceMaskPart {
	const char *file;  // data/face/masks/<file>
	float cx, cy;      // the canvas centre, face units
	float width;       // the canvas width, face units (its height from the picture's aspect)
};
// the pictures of a mask (none: empty)
std::vector<FaceMaskPart> FaceMaskParts(FaceMaskKind k);
// a part on the picture: the parallelogram of its canvas (pixels): the corner of the picture's (0,0) and the
// vectors along its width and height; aspect = picture height / width
struct FaceQuad {
	float x, y, ax, ay, bx, by;
};
FaceQuad FaceMaskQuad(const FaceAxes &a, const FaceMaskPart &p, float aspect);

// the strengths that shape the field (0..1)
struct FaceWarp {
	float slim = 0.0f;
	float eyes = 0.0f;
};

struct FaceField {
	uint32_t w = 0, h = 0;
	std::vector<float> px; // RGBA float, w * h * 4
};
// the field of a frame of frameW x frameH for these faces; the field size: about a quarter of the frame, at most
// 480 wide (the warps are smooth, the skin mask is soft)
void FaceFieldSize(uint32_t frameW, uint32_t frameH, uint32_t &w, uint32_t &h);
void BuildFaceField(const std::vector<FaceShape> &faces, uint32_t frameW, uint32_t frameH, const FaceWarp &warp, FaceField &out);

// the point groups used for masks and regions (MediaPipe Face Mesh numbering)
const std::vector<int> &FaceOvalIndices();
const std::vector<int> &FaceRightEyeIndices(); // the person's right eye (left on the picture)
const std::vector<int> &FaceLeftEyeIndices();
const std::vector<int> &FaceLipsIndices();

// One-Euro filter (Casiez et al. 2012), values in units of the face's size
class OneEuro {
public:
	OneEuro(float minCutoff = 0.05f, float beta = 80.0f, float dCutoff = 1.0f) : minCutoff_(minCutoff), beta_(beta), dCutoff_(dCutoff) {}
	float Filter(float v, double t, float scale); // t: seconds; scale: the value's unit (1 / face size)
	void Reset() { init_ = false; }

private:
	float minCutoff_, beta_, dCutoff_;
	bool init_ = false;
	float x_ = 0.0f, dx_ = 0.0f;
	double t_ = 0.0;
};

struct FaceStatus {
	bool ready = false;     // the networks are loaded
	bool gpu = false;       // DirectML or the processor
	std::string device;     // "DirectML" / "CPU"
	std::string model;      // the networks in use
	double ms = 0.0;        // the networks' time per frame (average: detector share + every face)
	double fps = 0.0;       // frames processed per second
	int faces = 0;          // faces followed now
	uint64_t dropped = 0;   // frames skipped: the networks were busy
	std::string error;
};

struct FaceResult {
	uint64_t frame = 0;
	uint32_t frameW = 0, frameH = 0; // the size the points are in
	std::vector<FaceShape> faces;
	FaceField field;
};

// One per input with the face effect: frames in (RGBA 8-bit, any size), its own thread runs the networks on the
// newest one (an older waiting frame is dropped), the result comes back with the frame's number.
class FaceTracker {
public:
	FaceTracker();
	~FaceTracker();
	FaceTracker(const FaceTracker &) = delete;
	FaceTracker &operator=(const FaceTracker &) = delete;

	// tNs: the frame's time (smoothing); maxFaces 1..4
	void Push(uint64_t frame, uint64_t tNs, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, int maxFaces, const FaceWarp &warp);
	// the newest result if newer than afterFrame
	bool Take(uint64_t afterFrame, FaceResult &out);
	FaceStatus Status();
	bool WaitIdle(int ms);
	// tests: faces given instead of the networks' (the frames still go through the same path: field, masks);
	// an empty list ends it
	void SetTestFaces(const std::vector<FaceShape> &faces);

private:
	struct Impl;
	std::unique_ptr<Impl> d_;
};

// the folder of the networks (AiDir) and of the mask pictures (bin/64bit/face-masks; MYOBS_FACE_MASKS overrides)
std::string FaceMasksDir();
// a synthetic frontal face (tests, the demo): eyes at (cx ± iod/2, cy), turned by roll (radians), yaw (-1..1:
// the head turned, foreshortening). Points placed by the shape of an average face.
FaceShape SyntheticFace(float cx, float cy, float iod, float roll = 0.0f, float yaw = 0.0f);

} // namespace myobs
