// MyOBS test marker (crash test, stress mode): an input whose every picture and every sound block says which
// input it is and which frame it is, so any output (program, screens, multiview, recording, NDI / SRT return,
// virtual camera) can be checked automatically: the right input there, frames moving, none repeated or lost,
// sound with the picture.
//
// Picture: a background colour of its own per id, a moving square (a person sees a freeze at once) and a code
// bar along the bottom (88..98 % of the height, the whole width): 40 cells, white = 1, black = 0 -
//   [1 0] sync, 8 bits id, 24 bits frame number, 4 bits check (xor of the nibbles), [0 1] end.
// The bar is read by the cell centres against the sync cells' levels, so scaling (multiview tiles), video
// compression, a colour correction or a fade's half-level still read; a mix of two markers fails the check.
// Sound: a sine of its own pitch per id (400 Hz + 100 Hz * (id % 32), -12 dBFS), silent 20 ms at every whole
// second of the marker's clock (the picture's frame at that second is the sync point).
#pragma once

#include <obs.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace myobs {
namespace marker {

constexpr const char *kSourceId = "myobs_marker";
constexpr int kCells = 40;
constexpr int kRate = 48000;
constexpr int kGapSamples = 960; // 20 ms

struct Code {
	uint32_t id = 0;
	uint32_t frame = 0;
	float contrast = 0.0f; // white - black of the sync cells, 0..1
};

uint32_t BackgroundBgra(uint32_t id);
double ToneHz(uint32_t id);
// draws the whole picture (background, square, bar) into BGRA (B, G, R, A per pixel)
void Draw(uint8_t *bgra, int w, int h, int stride, uint32_t id, uint32_t frame);
// reads the bar of a picture; rgba: R G B A order (else B G R A). False: no marker or a broken one
bool Decode(const uint8_t *px, int w, int h, int stride, bool rgba, Code &out);
// the bar's sync cells are there (a marker, maybe mixed with another one in a transition)
bool BarPresent(const uint8_t *px, int w, int h, int stride, bool rgba);
// the picture is a mix of marker `id` frames fa and fb (a blend of two pictures in time): weight of fa
bool BlendOf(const uint8_t *px, int w, int h, int stride, bool rgba, uint32_t id, uint32_t fa, uint32_t fb, float *weight);
// the bar's 40 cell levels (0..99) as text, and the picture's mean level at the top / middle (diagnosis)
std::string BarLevels(const uint8_t *px, int w, int h, int stride, bool rgba);
// the marker id whose tone is in the samples (mono float), -1 for none; level = its RMS
int DetectTone(const float *s, size_t n, int rate, double *level = nullptr);
// sample positions (from 0) where the 20 ms gaps start; a gap is found with at most 2 ms error
size_t FindGaps(const float *s, size_t n, int rate, size_t *starts, size_t max);

void RegisterSource(); // once, after obs_startup
bool IsMarker(obs_source_t *source);

} // namespace marker
} // namespace myobs
