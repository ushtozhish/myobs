// MyOBS Encoder: frames of a file for the preview player (RGB, scaled down), addressed by number.
//
// Frame numbers as the «Клип» input counts them: (pts - start) at the guessed frame rate. The next
// frame comes from the running decoder; any other from the key frame before it (one seek). Frames
// of the GOP decoded on the way are kept (a short cache), so stepping back and J (reverse) do not
// decode the whole GOP again for every frame.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace myobs::enc {

struct Picture {
	int64_t frame = -1;
	int width = 0, height = 0;
	std::vector<uint8_t> rgb; // RGB888, width * 3 per row
	bool interlaced = false;
};

class FrameReader {
public:
	FrameReader();
	~FrameReader();
	FrameReader(const FrameReader &) = delete;
	FrameReader &operator=(const FrameReader &) = delete;

	bool Open(const std::string &path, int maxW, int maxH);
	void Close();
	bool IsOpen() const;
	double Fps() const;
	int64_t Count() const;
	/* the picture of frame n (clamped to the file); false: not decodable */
	bool Read(int64_t n, Picture &out);

private:
	struct Impl;
	std::unique_ptr<Impl> d_;
};

} // namespace myobs::enc
