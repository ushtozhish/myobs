// MyOBS «Метки ИИ»: objects picked by a click on the picture, for the key (keyer.cpp: keep / remove masks).
//
// The network: Segment Anything 2.1, Hiera-Tiny (Meta, Apache-2.0), exported to ONNX by ci/sam2_export.py:
// an image encoder (the frame squashed to 1024 x 1024, ~0.5-4 s once per picture) and a prompt decoder
// (~50-100 ms per object: the points of the object -> its mask). Files in bin/64bit/ai: sam2_encoder.onnx,
// sam2_decoder.onnx. The same ONNX Runtime as «AI: человек» (aiort.hpp): the encoder on the video card
// (DirectML) first, the processor when there is none; the decoder on the processor (small, any point count).
//
// For a still camera: the mask is found once, when the operator clicks, and the key applies it to every
// frame (no tracking). «Пересчитать» gives a new picture and the same points again (the camera moved).
// Everything runs on its own thread: the picture is never held up.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace myobs {

struct SegPoint {
	float x = 0.5f, y = 0.5f; // 0..1 of the frame (x right, y down)
	bool positive = true;     // part of this object (true) or not (false: «not this», to trim the mask)
};

struct SegStatus {
	bool ready = false;     // the networks are loaded
	bool gpu = false;       // the encoder on the video card (DirectML) or the processor
	std::string device;     // "DirectML" / "CPU"
	std::string error;      // why it cannot run, or the last failure
	bool haveImage = false; // a picture is encoded
	bool busy = false;      // encoding or decoding now, or requests waiting
	double encodeMs = 0.0;  // the last picture's encoder time
	double decodeMs = 0.0;  // the last object's decoder time
	uint32_t imageW = 0, imageH = 0;
};

struct SegResult {
	uint64_t id = 0;
	std::vector<uint8_t> mask; // w x h, 0..255 (soft edge of a pixel or two)
	uint32_t w = 0, h = 0;
	float score = 0.0f;        // the network's own estimate of the mask's quality (0..1)
	std::string error;         // not empty: no mask (no picture, no network, failed)
};

class AiSegmenter {
public:
	AiSegmenter();
	~AiSegmenter();
	AiSegmenter(const AiSegmenter &) = delete;
	AiSegmenter &operator=(const AiSegmenter &) = delete;

	// the picture to pick objects on (RGBA 8-bit rows, sRGB); copied, encoded on the thread. Requests made
	// after this call use it.
	void SetImage(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride);
	// an object's mask from its points, w x h; a request of the same id still waiting is replaced
	void Request(uint64_t id, const std::vector<SegPoint> &points, uint32_t w, uint32_t h);
	// a finished mask (in the order they were made); false when none
	bool Take(SegResult &out);
	SegStatus Status();
	// tests: wait until nothing is waiting or running (ms); false on timeout
	bool WaitIdle(int ms);

private:
	struct Impl;
	std::unique_ptr<Impl> d_;
};

// the decoder's low-resolution logits (lw x lh, > 0 = inside) to a w x h mask, bilinear with a soft edge of a
// pixel or two (the same as the network's own upscaling); also for the tests
void SegMaskFromLogits(const float *logits, uint32_t lw, uint32_t lh, uint32_t w, uint32_t h, std::vector<uint8_t> &out);
// which of the decoder's 4 masks to use: one point - the best of the three guesses (1..3) by the network's
// score; several points - the single answer (0)
int SegPickMask(const float *iou, int count, size_t points);

} // namespace myobs
