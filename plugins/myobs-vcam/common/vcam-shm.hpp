/* MyOBS virtual camera: the shared memory of vcam-protocol.h - MyOBS writes frames (Writer), the camera
 * modules read them (Reader) and give the application a frame of the size it asked for: the newest frame,
 * the last one again while no newer is there yet, or the placeholder when MyOBS sends nothing. Windows only
 * (elsewhere every call fails, so the engine's code and its tests still build on Linux). */
#pragma once

#include "vcam-frames.hpp"
#include "vcam-protocol.h"

#include <cstdint>
#include <string>
#include <vector>

namespace myobs_vcam {

class Writer {
public:
	Writer();
	~Writer();
	Writer(const Writer &) = delete;
	Writer &operator=(const Writer &) = delete;

	bool Open(std::string &error); /* Local (always) and Global (if there or if allowed) */
	void Close();                   /* marks stopped and lets go */
	bool IsOpen() const;
	/* one NV12 frame (w×h at most kMaxPixels, even); tsNs = the engine's time of the frame */
	bool Write(const uint8_t *y, uint32_t pitchY, const uint8_t *uv, uint32_t pitchUV, uint32_t w, uint32_t h, uint64_t tsNs);
	void SetFormat(uint32_t w, uint32_t h, uint32_t fpsNum, uint32_t fpsDen);
	void SetStopped(); /* readers show the placeholder from now on */
	bool HasGlobal() const; /* the Frame Server's (Windows 11 camera) memory is reached */
	uint64_t ReaderFrames() const;   /* frames applications took (all readers) */
	uint64_t ReaderAgeMs() const;    /* since an application last took a frame; UINT64_MAX never */
	void ReaderSize(uint32_t &w, uint32_t &h) const;
	uint64_t Written() const { return written_; }

private:
	struct Map;
	void TryGlobal();
	Map *local_ = nullptr, *global_ = nullptr;
	int64_t seq_ = -1;
	uint64_t written_ = 0, nextGlobalTry_ = 0;
	uint32_t w_ = 0, h_ = 0, fpsNum_ = 30, fpsDen_ = 1;
};

class Reader {
public:
	enum class Got { Placeholder, NewFrame, SameFrame };

	Reader();
	~Reader();
	Reader(const Reader &) = delete;
	Reader &operator=(const Reader &) = delete;

	/* fills dst (any size): the newest frame fitted in it, the last one again, or the placeholder */
	Got Fill(const OutPlane &dst);
	/* what MyOBS sends now (false: nothing) - the size and rate offered first to applications */
	bool WriterFormat(uint32_t &w, uint32_t &h, uint32_t &fpsNum, uint32_t &fpsDen);
	/* the shared memory is not opened before it is needed, and is let go when the camera stops */
	void Close();

private:
	struct Map;
	bool Ensure();
	bool Alive() const;
	Map *map_ = nullptr;
	uint64_t nextTry_ = 0;
	int64_t lastSeq_ = -1;
	std::vector<uint8_t> last_, scratch_, placeholder_;
	uint32_t lastW_ = 0, lastH_ = 0, phW_ = 0, phH_ = 0;
};

} // namespace myobs_vcam
