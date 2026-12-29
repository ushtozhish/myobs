// MyOBS Encoder: synthetic test sources (tests, CI demo).
//
// Every frame carries its number as 16 black / white blocks in a row at 1/18 of the height
// (block b centred at x = (2b + 1) / 32 of the width - the layout MyOBS's own tests read), a grey
// ramp and a moving bar; interlaced files move the bar between the two fields (combing until
// deinterlaced). A variable rate drops every `dropEvery`-th frame (its number is missing).
// Sound: a 440 Hz tone at `level` with a 1 kHz beep on every whole second.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace myobs::enc {

struct SynthOptions {
	int width = 720, height = 480;
	int fpsNum = 30000, fpsDen = 1001;
	double seconds = 4.0;
	bool interlaced = true;
	int dropEvery = 7;          // 0 = constant rate
	int audioRate = 44100;      // 0 = no sound
	double level = 0.25;
	std::string container = "matroska";
	std::string videoCodec = "libx264"; // "mpeg2video", "libx264"
	int gop = 30;
	int bframes = 2;
	bool alpha = false;         // ProRes 4444 with alpha (videoCodec ignored): the left half transparent, the right opaque
};

bool MakeSynthetic(const std::string &path, const SynthOptions &o, std::string *error = nullptr,
		   std::vector<int64_t> *codes = nullptr /* frame numbers written, in order */);

/* the frame number of a decoded 8-bit luma plane (-1: not a clean code) */
int ReadFrameCode(const uint8_t *y, int linesize, int width, int height);

} // namespace myobs::enc
