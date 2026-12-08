// The crash test's check of a recorded file: every video frame decoded, its marker read (marker.hpp).
// Within a run of one marker the frame number must go up by one per recorded frame; a repeat (0) or a
// jump (2 or more) is a picture the recording got wrong (a frame doubled or lost on the way to the file).
#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace myobs {
namespace marker {

struct FileReport {
	std::string error;
	uint64_t frames = 0, read = 0, unreadable = 0, blends = 0, transitions = 0, repeats = 0, jumps = 0, switches = 0;
	double seconds = 0.0, fps = 0.0;
	std::set<uint32_t> ids;
	bool audio = false;
	double audioSeconds = 0.0;
	uint64_t gaps = 0;           // the markers' sync gaps heard in the first sound track
	uint64_t syncCount = 0;      // of them measured against the picture
	double syncMedianMs = 0.0;   // sound against picture (+ = sound late)
	double syncSpreadMs = 0.0;   // 95 % of the measurements within this of the median
	std::vector<std::string> unreadSamples; // BarLevels of a few unread pictures
};

// reads at most maxSeconds of video (0 = all)
// dumpDir: up to 4 pictures that did not read are saved there as unread-<n>.ppm (384x216) to look at
FileReport InspectFile(const std::string &path, double maxSeconds = 0.0, const std::string &dumpDir = "");

} // namespace marker
} // namespace myobs
