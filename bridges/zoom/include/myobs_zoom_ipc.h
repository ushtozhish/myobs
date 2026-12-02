// MyOBS Zoom Bridge - IPC protocol between MyOBS and the bridge process.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 MyOBS contributors. See bridges/zoom/LICENSE.
//
// This header is the whole contract between the two programs; both include it:
//   * MyOBS (GPL-3.0) - core/zoomclient.*: starts the bridge, owns the shared memory;
//   * MyOBS Zoom Bridge (MIT, links the proprietary Zoom Meeting SDK) - bridges/zoom/src.
// The two are separate programs that only exchange data through a named pipe and shared memory,
// so the Zoom SDK never becomes part of the GPL program.
//
// Control: one named pipe, created by MyOBS (\\.\pipe\myobs-zoom-<session>), only for the current
// user. Messages are lines of UTF-8 JSON, one flat object per line ({"type":"join","meeting":"..."};
// values are strings, numbers or true/false - no nesting). See the message list at the end.
//
// Media: shared memory blocks (CreateFileMapping, "Local\myobs-zoom-<session>-<what>"), created by
// MyOBS, opened by the bridge:
//   * "in<N>"  - participant input N (0..kMaxSlots-1): written by the bridge, read by MyOBS;
//   * "ret"    - the return feed into the meeting: written by MyOBS, read by the bridge.
// A block holds a ring of video frames (I420 or NV12, up to 1920x1080) and a ring of audio chunks
// (float, planar, up to 2 channels). Every ring entry carries a sequence number (seqlock), so a reader
// never takes a frame the writer is still filling; a reader that falls behind skips to the newest
// frames. A named auto-reset event ("...-<what>-ev") is set after every write.
// Timestamps are in nanoseconds of QueryPerformanceCounter - the clock of libobs (os_gettime_ns).
#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#else /* development on Linux / macOS: the same protocol over a Unix socket and POSIX shared memory */
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#endif

namespace myobs_zoom {

constexpr int kProtocolVersion = 1;
constexpr int kMaxSlots = 16;            // participant inputs at a time
constexpr uint32_t kMaxWidth = 1920, kMaxHeight = 1080;
constexpr uint32_t kVideoSlots = 4;      // video ring length
constexpr uint32_t kAudioSlots = 64;     // audio ring length
constexpr uint32_t kAudioMaxFrames = 4800; // samples per channel in one chunk (100 ms at 48 kHz)
constexpr uint32_t kAudioMaxChannels = 2;
constexpr uint32_t kBlockMagic = 0x315A4F4D; // "MOZ1"

enum PixelFormat : uint32_t { kI420 = 1, kNV12 = 2 };

/* ---------------------------------------------------------------------------------------------
 * Messages: one flat JSON object per line
 * ------------------------------------------------------------------------------------------- */

class Msg {
public:
	Msg() = default;
	explicit Msg(const std::string &type) { Set("type", type); }

	Msg &Set(const std::string &key, const std::string &value) { return Put(key, value, true); }
	Msg &Set(const std::string &key, const char *value) { return Put(key, value ? value : "", true); }
	Msg &Set(const std::string &key, bool value) { return Put(key, value ? "true" : "false", false); }
	Msg &Set(const std::string &key, int value) { return Put(key, std::to_string(value), false); }
	Msg &Set(const std::string &key, unsigned value) { return Put(key, std::to_string(value), false); }
	Msg &Set(const std::string &key, long long value) { return Put(key, std::to_string(value), false); }
	Msg &Set(const std::string &key, unsigned long long value) { return Put(key, std::to_string(value), false); }
	Msg &Set(const std::string &key, double value)
	{
		char b[64];
		std::snprintf(b, sizeof(b), "%.17g", value);
		return Put(key, b, false);
	}

	bool Has(const std::string &key) const { return Find(key) != nullptr; }
	std::string Type() const { return Str("type"); }
	std::string Str(const std::string &key, const std::string &def = "") const
	{
		const Item *i = Find(key);
		return i ? i->value : def;
	}
	double Num(const std::string &key, double def = 0.0) const
	{
		const Item *i = Find(key);
		if (!i || i->value.empty())
			return def;
		char *end = nullptr;
		const double v = std::strtod(i->value.c_str(), &end);
		return end && *end == 0 ? v : def;
	}
	long long Int(const std::string &key, long long def = 0) const { return (long long)Num(key, (double)def); }
	bool Bool(const std::string &key, bool def = false) const
	{
		const Item *i = Find(key);
		if (!i)
			return def;
		return i->value == "true" || i->value == "1";
	}

	std::string ToJson() const
	{
		std::string out = "{";
		for (size_t k = 0; k < items_.size(); k++) {
			if (k)
				out += ',';
			Quote(out, items_[k].key);
			out += ':';
			if (items_[k].text)
				Quote(out, items_[k].value);
			else
				out += items_[k].value.empty() ? "null" : items_[k].value;
		}
		return out + "}";
	}

	/* false on anything that is not one flat object */
	static bool Parse(const std::string &json, Msg &out)
	{
		out.items_.clear();
		size_t p = 0;
		Skip(json, p);
		if (p >= json.size() || json[p] != '{')
			return false;
		p++;
		Skip(json, p);
		if (p < json.size() && json[p] == '}')
			return true;
		for (;;) {
			Skip(json, p);
			std::string key, value;
			if (!ReadString(json, p, key))
				return false;
			Skip(json, p);
			if (p >= json.size() || json[p] != ':')
				return false;
			p++;
			Skip(json, p);
			if (p >= json.size())
				return false;
			bool text = false;
			if (json[p] == '{' || json[p] == '[')
				return false;
			if (json[p] == '"') {
				if (!ReadString(json, p, value))
					return false;
				text = true;
			} else {
				const size_t b = p;
				while (p < json.size() && json[p] != ',' && json[p] != '}' && !std::isspace((unsigned char)json[p]))
					p++;
				value = json.substr(b, p - b);
				if (value == "null")
					value.clear();
				if (value.empty() && json.compare(b, 4, "null") != 0)
					return false;
			}
			out.Put(key, value, text);
			Skip(json, p);
			if (p >= json.size())
				return false;
			if (json[p] == ',') {
				p++;
				continue;
			}
			if (json[p] == '}')
				return true;
			return false;
		}
	}

private:
	struct Item {
		std::string key, value;
		bool text;
	};
	std::vector<Item> items_;

	Msg &Put(const std::string &key, const std::string &value, bool text)
	{
		for (Item &i : items_)
			if (i.key == key) {
				i.value = value;
				i.text = text;
				return *this;
			}
		items_.push_back({key, value, text});
		return *this;
	}
	const Item *Find(const std::string &key) const
	{
		for (const Item &i : items_)
			if (i.key == key)
				return &i;
		return nullptr;
	}
	static void Skip(const std::string &s, size_t &p)
	{
		while (p < s.size() && std::isspace((unsigned char)s[p]))
			p++;
	}
	static void Quote(std::string &out, const std::string &s)
	{
		out += '"';
		for (unsigned char c : s) {
			switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20) {
					char b[8];
					std::snprintf(b, sizeof(b), "\\u%04x", c);
					out += b;
				} else {
					out += (char)c;
				}
			}
		}
		out += '"';
	}
	static void PutUtf8(std::string &out, uint32_t cp)
	{
		if (cp < 0x80) {
			out += (char)cp;
		} else if (cp < 0x800) {
			out += (char)(0xC0 | (cp >> 6));
			out += (char)(0x80 | (cp & 0x3F));
		} else if (cp < 0x10000) {
			out += (char)(0xE0 | (cp >> 12));
			out += (char)(0x80 | ((cp >> 6) & 0x3F));
			out += (char)(0x80 | (cp & 0x3F));
		} else {
			out += (char)(0xF0 | (cp >> 18));
			out += (char)(0x80 | ((cp >> 12) & 0x3F));
			out += (char)(0x80 | ((cp >> 6) & 0x3F));
			out += (char)(0x80 | (cp & 0x3F));
		}
	}
	static bool Hex4(const std::string &s, size_t p, uint32_t &v)
	{
		if (p + 4 > s.size())
			return false;
		v = 0;
		for (size_t k = p; k < p + 4; k++) {
			const char c = s[k];
			v <<= 4;
			if (c >= '0' && c <= '9')
				v |= (uint32_t)(c - '0');
			else if (c >= 'a' && c <= 'f')
				v |= (uint32_t)(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F')
				v |= (uint32_t)(c - 'A' + 10);
			else
				return false;
		}
		return true;
	}
	static bool ReadString(const std::string &s, size_t &p, std::string &out)
	{
		if (p >= s.size() || s[p] != '"')
			return false;
		p++;
		while (p < s.size()) {
			const char c = s[p++];
			if (c == '"')
				return true;
			if (c != '\\') {
				out += c;
				continue;
			}
			if (p >= s.size())
				return false;
			const char e = s[p++];
			switch (e) {
			case 'n': out += '\n'; break;
			case 'r': out += '\r'; break;
			case 't': out += '\t'; break;
			case 'b': out += '\b'; break;
			case 'f': out += '\f'; break;
			case 'u': {
				uint32_t cp = 0;
				if (!Hex4(s, p, cp))
					return false;
				p += 4;
				if (cp >= 0xD800 && cp < 0xDC00 && p + 6 <= s.size() && s[p] == '\\' && s[p + 1] == 'u') {
					uint32_t lo = 0;
					if (Hex4(s, p + 2, lo) && lo >= 0xDC00 && lo < 0xE000) {
						cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
						p += 6;
					}
				}
				PutUtf8(out, cp);
				break;
			}
			default: out += e; /* \" \\ \/ */
			}
		}
		return false;
	}
};

/* ---------------------------------------------------------------------------------------------
 * Small helpers
 * ------------------------------------------------------------------------------------------- */

#ifdef _WIN32
/* nanoseconds of QueryPerformanceCounter, exactly as libobs' os_gettime_ns() */
inline uint64_t NowNs()
{
	static const uint64_t freq = []() {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		return (uint64_t)f.QuadPart;
	}();
	LARGE_INTEGER c;
	QueryPerformanceCounter(&c);
	const uint64_t v = (uint64_t)c.QuadPart;
	const uint64_t q = v / freq, r = v % freq;
	return q * 1000000000ULL + r * 1000000000ULL / freq;
}

inline std::wstring Wide(const std::string &s)
{
	if (s.empty())
		return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w((size_t)n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
	return w;
}

inline std::string Utf8(const wchar_t *w)
{
	if (!w || !*w)
		return {};
	const int len = (int)wcslen(w);
	const int n = WideCharToMultiByte(CP_UTF8, 0, w, len, nullptr, 0, nullptr, nullptr);
	std::string s((size_t)n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w, len, s.data(), n, nullptr, nullptr);
	return s;
}
#else
inline uint64_t NowNs()
{
	return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
#endif

/* "https://us02web.zoom.us/j/85012345678?pwd=AbC.1" / "850 1234 5678" -> meeting number and password
 * (the password of the link; an explicit one wins). False if no meeting number is found. */
inline bool ParseMeetingLink(const std::string &text, std::string &number, std::string &password)
{
	std::string digits;
	size_t at = text.find("/j/");
	if (at == std::string::npos)
		at = text.find("/s/");
	if (at == std::string::npos)
		at = text.find("/w/");
	if (at == std::string::npos)
		at = text.find("confno=");
	size_t p = at == std::string::npos ? 0 : at + (text[at] == 'c' ? 7 : 3);
	for (; p < text.size(); p++) {
		const char c = text[p];
		if (c >= '0' && c <= '9')
			digits += c;
		else if (c == ' ' || c == '-' || (at == std::string::npos && c == '\t'))
			continue;
		else if (!digits.empty() || at != std::string::npos)
			break;
	}
	if (digits.size() < 9 || digits.size() > 12)
		return false;
	number = digits;
	const size_t pw = text.find("pwd=");
	if (pw != std::string::npos) {
		size_t e = pw + 4;
		while (e < text.size() && text[e] != '&' && text[e] != '#' && text[e] != ' ')
			e++;
		password = text.substr(pw + 4, e - pw - 4);
	}
	return true;
}

/* ---------------------------------------------------------------------------------------------
 * Shared memory block: video ring + audio ring
 * ------------------------------------------------------------------------------------------- */

struct BlockHeader {
	uint32_t magic;
	uint32_t version;
	uint32_t videoSlots, audioSlots;
	uint32_t videoSlotBytes, audioSlotBytes;
	uint64_t videoOffset, audioOffset, totalBytes;
	alignas(64) std::atomic<uint64_t> videoWritten; // frames written so far
	alignas(64) std::atomic<uint64_t> audioWritten; // chunks written so far
	alignas(64) std::atomic<uint64_t> readerSeen;   // last time (NowNs) the reader took something
};

struct VideoInfo {
	std::atomic<uint64_t> seq; // 2n+1 while frame n is written, 2n+2 when it is complete
	uint64_t timestampNs;
	uint32_t format, width, height;
	uint32_t linesize[3];
	uint32_t offset[3]; // of each plane, from the start of the frame data
	uint32_t bytes;
	uint32_t code; // test code of the frame (mock bridge, tests); 0 otherwise
	uint32_t user; // Zoom user id of the participant (0 = none / return feed)
	uint32_t rotation;
	uint32_t fullRange;
};
constexpr uint32_t kVideoInfoBytes = 128;
static_assert(sizeof(VideoInfo) <= kVideoInfoBytes, "video info");

struct AudioInfo {
	std::atomic<uint64_t> seq;
	uint64_t timestampNs;
	uint64_t firstSample; // running sample number of the chunk's first sample (continuity checks)
	uint32_t frames, channels, sampleRate, user;
};
constexpr uint32_t kAudioInfoBytes = 64;
static_assert(sizeof(AudioInfo) <= kAudioInfoBytes, "audio info");

struct FrameCopy {
	uint64_t index = 0; // frame number in the ring
	uint64_t timestampNs = 0;
	uint32_t format = kI420, width = 0, height = 0;
	uint32_t linesize[3] = {};
	uint32_t offset[3] = {};
	uint32_t code = 0, user = 0, rotation = 0;
	bool fullRange = false;
	std::vector<uint8_t> data;
	const uint8_t *Plane(int i) const { return data.data() + offset[i]; }
};

struct AudioCopy {
	uint64_t index = 0;
	uint64_t timestampNs = 0, firstSample = 0;
	uint32_t frames = 0, channels = 0, sampleRate = 0, user = 0;
	std::vector<float> data; // planar: channel c at data[c * frames]
};

inline uint32_t FrameBytes(uint32_t format, uint32_t w, uint32_t h)
{
	(void)format; /* I420 and NV12: both 1.5 bytes per pixel */
	return w * h + 2 * ((w + 1) / 2) * ((h + 1) / 2);
}

class MediaBlock {
public:
	MediaBlock() = default;
	~MediaBlock() { Close(); }
	MediaBlock(const MediaBlock &) = delete;
	MediaBlock &operator=(const MediaBlock &) = delete;

	static std::string MappingName(const std::string &session, const std::string &what)
	{
		return "Local\\myobs-zoom-" + session + "-" + what;
	}

	/* the owner (MyOBS) */
	bool Create(const std::string &name)
	{
		Close();
		const uint32_t vBytes = Align(kVideoInfoBytes + FrameBytes(kI420, kMaxWidth, kMaxHeight));
		const uint32_t aBytes = Align(kAudioInfoBytes + kAudioMaxFrames * kAudioMaxChannels * (uint32_t)sizeof(float));
		const uint64_t vOff = Align((uint32_t)sizeof(BlockHeader));
		const uint64_t aOff = vOff + (uint64_t)vBytes * kVideoSlots;
		const uint64_t total = aOff + (uint64_t)aBytes * kAudioSlots;
#ifdef _WIN32
		map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, (DWORD)(total >> 32), (DWORD)total,
					  Wide(name).c_str());
		if (!map_)
			return false;
		base_ = (uint8_t *)MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)total);
		event_ = CreateEventW(nullptr, FALSE, FALSE, Wide(name + "-ev").c_str());
		if (!base_ || !event_) {
			Close();
			return false;
		}
#else
		const std::string shm = PosixName(name);
		shm_unlink(shm.c_str());
		fd_ = shm_open(shm.c_str(), O_CREAT | O_RDWR, 0600);
		if (fd_ < 0 || ftruncate(fd_, (off_t)total) != 0) {
			Close();
			return false;
		}
		void *p = mmap(nullptr, (size_t)total, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
		if (p == MAP_FAILED) {
			Close();
			return false;
		}
		base_ = (uint8_t *)p;
		size_ = (size_t)total;
		owner_ = true;
#endif
		auto *h = new (base_) BlockHeader();
		h->version = kProtocolVersion;
		h->videoSlots = kVideoSlots;
		h->audioSlots = kAudioSlots;
		h->videoSlotBytes = vBytes;
		h->audioSlotBytes = aBytes;
		h->videoOffset = vOff;
		h->audioOffset = aOff;
		h->totalBytes = total;
		h->videoWritten.store(0);
		h->audioWritten.store(0);
		h->readerSeen.store(0);
		for (uint32_t i = 0; i < kVideoSlots; i++)
			new (base_ + vOff + (uint64_t)i * vBytes) VideoInfo();
		for (uint32_t i = 0; i < kAudioSlots; i++)
			new (base_ + aOff + (uint64_t)i * aBytes) AudioInfo();
		std::atomic_thread_fence(std::memory_order_release);
		h->magic = kBlockMagic;
		name_ = name;
		return true;
	}

	/* the other side (the bridge) */
	bool Open(const std::string &name)
	{
		Close();
#ifdef _WIN32
		map_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, Wide(name).c_str());
		if (!map_)
			return false;
		base_ = (uint8_t *)MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, 0);
		event_ = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, Wide(name + "-ev").c_str());
		if (!base_ || !event_ || Header()->magic != kBlockMagic || Header()->version != (uint32_t)kProtocolVersion) {
			Close();
			return false;
		}
		name_ = name;
		return true;
#else
		fd_ = shm_open(PosixName(name).c_str(), O_RDWR, 0600);
		struct stat st = {};
		if (fd_ < 0 || fstat(fd_, &st) != 0 || st.st_size < (off_t)sizeof(BlockHeader)) {
			Close();
			return false;
		}
		void *p = mmap(nullptr, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
		if (p == MAP_FAILED) {
			Close();
			return false;
		}
		base_ = (uint8_t *)p;
		size_ = (size_t)st.st_size;
		if (Header()->magic != kBlockMagic || Header()->version != (uint32_t)kProtocolVersion) {
			Close();
			return false;
		}
		name_ = name;
		return true;
#endif
	}

	void Close()
	{
#ifdef _WIN32
		if (base_)
			UnmapViewOfFile(base_);
		if (map_)
			CloseHandle(map_);
		if (event_)
			CloseHandle(event_);
		map_ = event_ = nullptr;
#else
		if (base_)
			munmap(base_, size_);
		if (fd_ >= 0)
			close(fd_);
		if (owner_ && !name_.empty())
			shm_unlink(PosixName(name_).c_str());
		fd_ = -1;
		owner_ = false;
#endif
		base_ = nullptr;
		name_.clear();
	}

	bool Valid() const { return base_ != nullptr; }
	const std::string &Name() const { return name_; }
	BlockHeader *Header() const { return reinterpret_cast<BlockHeader *>(base_); }

	/* ---- writer ---- */

	/* planes of I420 (3) or NV12 (2); copied tightly packed (linesize = width) */
	bool WriteVideo(uint32_t format, uint32_t width, uint32_t height, const uint8_t *const planes[3], const uint32_t linesize[3],
			uint64_t timestampNs, uint32_t code = 0, uint32_t user = 0, bool fullRange = false)
	{
		if (!base_ || width == 0 || height == 0 || width > kMaxWidth || height > kMaxHeight)
			return false;
		BlockHeader *h = Header();
		const uint64_t n = h->videoWritten.load(std::memory_order_relaxed);
		uint8_t *slot = base_ + h->videoOffset + (n % h->videoSlots) * (uint64_t)h->videoSlotBytes;
		auto *info = reinterpret_cast<VideoInfo *>(slot);
		uint8_t *data = slot + kVideoInfoBytes;
		info->seq.store(2 * n + 1, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		const uint32_t cw = (width + 1) / 2, ch = (height + 1) / 2;
		info->format = format;
		info->width = width;
		info->height = height;
		info->timestampNs = timestampNs;
		info->code = code;
		info->user = user;
		info->rotation = 0;
		info->fullRange = fullRange ? 1 : 0;
		uint32_t off = 0;
		const int planesN = format == kNV12 ? 2 : 3;
		for (int p = 0; p < 3; p++) {
			info->offset[p] = off;
			info->linesize[p] = 0;
			if (p >= planesN)
				continue;
			const uint32_t rowBytes = p == 0 ? width : format == kNV12 ? cw * 2 : cw;
			const uint32_t rows = p == 0 ? height : ch;
			info->linesize[p] = rowBytes;
			for (uint32_t y = 0; y < rows; y++)
				std::memcpy(data + off + (size_t)y * rowBytes, planes[p] + (size_t)y * linesize[p], rowBytes);
			off += rowBytes * rows;
		}
		info->bytes = off;
		std::atomic_thread_fence(std::memory_order_release);
		info->seq.store(2 * n + 2, std::memory_order_release);
		h->videoWritten.store(n + 1, std::memory_order_release);
		Signal();
		return true;
	}

	/* float planar (or interleaved when `interleaved`), channels 1..2, frames <= kAudioMaxFrames */
	bool WriteAudio(const float *const *planes, uint32_t channels, uint32_t frames, uint32_t sampleRate, uint64_t timestampNs,
			uint64_t firstSample, uint32_t user = 0)
	{
		if (!base_ || channels == 0 || channels > kAudioMaxChannels || frames == 0 || frames > kAudioMaxFrames)
			return false;
		BlockHeader *h = Header();
		const uint64_t n = h->audioWritten.load(std::memory_order_relaxed);
		uint8_t *slot = base_ + h->audioOffset + (n % h->audioSlots) * (uint64_t)h->audioSlotBytes;
		auto *info = reinterpret_cast<AudioInfo *>(slot);
		auto *data = reinterpret_cast<float *>(slot + kAudioInfoBytes);
		info->seq.store(2 * n + 1, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		info->timestampNs = timestampNs;
		info->firstSample = firstSample;
		info->frames = frames;
		info->channels = channels;
		info->sampleRate = sampleRate;
		info->user = user;
		for (uint32_t c = 0; c < channels; c++)
			std::memcpy(data + (size_t)c * frames, planes[c], frames * sizeof(float));
		std::atomic_thread_fence(std::memory_order_release);
		info->seq.store(2 * n + 2, std::memory_order_release);
		h->audioWritten.store(n + 1, std::memory_order_release);
		Signal();
		return true;
	}

	/* ---- reader: `cursor` = next frame number wanted; skipped = frames lost by falling behind ---- */

	bool ReadVideo(uint64_t &cursor, FrameCopy &out, uint64_t *skipped = nullptr)
	{
		if (!base_)
			return false;
		BlockHeader *h = Header();
		for (;;) {
			const uint64_t written = h->videoWritten.load(std::memory_order_acquire);
			if (cursor >= written) {
				if (cursor > written) /* the writer started over (new block): follow it */
					cursor = written;
				return false;
			}
			if (written - cursor > h->videoSlots - 1) {
				if (skipped)
					*skipped += written - (h->videoSlots - 1) - cursor;
				cursor = written - (h->videoSlots - 1);
			}
			const uint64_t n = cursor;
			const uint8_t *slot = base_ + h->videoOffset + (n % h->videoSlots) * (uint64_t)h->videoSlotBytes;
			auto *info = reinterpret_cast<const VideoInfo *>(slot);
			const uint64_t s1 = info->seq.load(std::memory_order_acquire);
			if (s1 != 2 * n + 2) { /* overwritten meanwhile: try the newer ones */
				cursor++;
				if (skipped)
					(*skipped)++;
				continue;
			}
			out.index = n;
			out.timestampNs = info->timestampNs;
			out.format = info->format;
			out.width = info->width;
			out.height = info->height;
			out.code = info->code;
			out.user = info->user;
			out.rotation = info->rotation;
			out.fullRange = info->fullRange != 0;
			for (int p = 0; p < 3; p++) {
				out.linesize[p] = info->linesize[p];
				out.offset[p] = info->offset[p];
			}
			const uint32_t bytes = std::min(info->bytes, h->videoSlotBytes - kVideoInfoBytes);
			out.data.resize(bytes);
			std::memcpy(out.data.data(), slot + kVideoInfoBytes, bytes);
			std::atomic_thread_fence(std::memory_order_acquire);
			const uint64_t s2 = info->seq.load(std::memory_order_acquire);
			cursor++;
			if (s2 != s1) {
				if (skipped)
					(*skipped)++;
				continue;
			}
			h->readerSeen.store(NowNsSafe(), std::memory_order_relaxed);
			return true;
		}
	}

	bool ReadAudio(uint64_t &cursor, AudioCopy &out, uint64_t *skipped = nullptr)
	{
		if (!base_)
			return false;
		BlockHeader *h = Header();
		for (;;) {
			const uint64_t written = h->audioWritten.load(std::memory_order_acquire);
			if (cursor >= written) {
				if (cursor > written)
					cursor = written;
				return false;
			}
			if (written - cursor > h->audioSlots - 1) {
				if (skipped)
					*skipped += written - (h->audioSlots - 1) - cursor;
				cursor = written - (h->audioSlots - 1);
			}
			const uint64_t n = cursor;
			const uint8_t *slot = base_ + h->audioOffset + (n % h->audioSlots) * (uint64_t)h->audioSlotBytes;
			auto *info = reinterpret_cast<const AudioInfo *>(slot);
			const uint64_t s1 = info->seq.load(std::memory_order_acquire);
			if (s1 != 2 * n + 2) {
				cursor++;
				if (skipped)
					(*skipped)++;
				continue;
			}
			out.index = n;
			out.timestampNs = info->timestampNs;
			out.firstSample = info->firstSample;
			out.frames = std::min(info->frames, kAudioMaxFrames);
			out.channels = std::min(info->channels, kAudioMaxChannels);
			out.sampleRate = info->sampleRate;
			out.user = info->user;
			out.data.resize((size_t)out.frames * out.channels);
			std::memcpy(out.data.data(), slot + kAudioInfoBytes, out.data.size() * sizeof(float));
			std::atomic_thread_fence(std::memory_order_acquire);
			const uint64_t s2 = info->seq.load(std::memory_order_acquire);
			cursor++;
			if (s2 != s1) {
				if (skipped)
					(*skipped)++;
				continue;
			}
			return true;
		}
	}

	/* where a new reader starts: only what comes from now on */
	uint64_t VideoEnd() const { return base_ ? Header()->videoWritten.load() : 0; }
	uint64_t AudioEnd() const { return base_ ? Header()->audioWritten.load() : 0; }

	void Signal()
	{
#ifdef _WIN32
		if (event_)
			SetEvent(event_);
#endif
	}
	/* true when something was written (or the time ran out with data already waiting) */
	bool Wait(uint32_t ms)
	{
#ifdef _WIN32
		return event_ && WaitForSingleObject(event_, ms) == WAIT_OBJECT_0;
#else
		std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32_t>(ms, 2)));
		return false;
#endif
	}

private:
	static uint32_t Align(uint32_t v) { return (v + 4095u) & ~4095u; }
	static uint64_t NowNsSafe() { return NowNs(); }

	std::string name_;
	uint8_t *base_ = nullptr;
#ifdef _WIN32
	HANDLE map_ = nullptr;
	HANDLE event_ = nullptr;
#else
	static std::string PosixName(const std::string &name)
	{
		std::string n = "/";
		for (char c : name)
			n += (c == '\\' || c == '/') ? '_' : c;
		return n;
	}
	int fd_ = -1;
	size_t size_ = 0;
	bool owner_ = false;
#endif
};

/* ---------------------------------------------------------------------------------------------
 * Control pipe (overlapped: one thread reads while others write)
 * ------------------------------------------------------------------------------------------- */

#ifdef _WIN32
class Pipe {
public:
	Pipe() = default;
	~Pipe() { Close(); }
	Pipe(const Pipe &) = delete;
	Pipe &operator=(const Pipe &) = delete;

	static std::string PipeName(const std::string &session) { return "\\\\.\\pipe\\myobs-zoom-" + session; }

	/* MyOBS: the server end, open only to the current user (the messages carry the app secret) */
	bool CreateServer(const std::string &name)
	{
		Close();
		SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, FALSE};
		PSECURITY_DESCRIPTOR sd = nullptr;
		std::wstring sddl = L"D:P(A;;GA;;;SY)";
		HANDLE token = nullptr;
		if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
			DWORD len = 0;
			GetTokenInformation(token, TokenUser, nullptr, 0, &len);
			std::vector<uint8_t> buf(len);
			if (len && GetTokenInformation(token, TokenUser, buf.data(), len, &len)) {
				LPWSTR sid = nullptr;
				if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buf.data())->User.Sid, &sid)) {
					sddl += L"(A;;GA;;;" + std::wstring(sid) + L")";
					LocalFree(sid);
				}
			}
			CloseHandle(token);
		}
		if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr))
			sa.lpSecurityDescriptor = sd;
		handle_ = CreateNamedPipeW(Wide(name).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
					   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 16, 1 << 16, 0,
					   sd ? &sa : nullptr);
		if (sd)
			LocalFree(sd);
		if (handle_ == INVALID_HANDLE_VALUE)
			handle_ = nullptr;
		return Init();
	}

	/* MyOBS: waits until the bridge connects; false on timeout or `cancel` */
	bool WaitClient(DWORD timeoutMs, HANDLE cancel)
	{
		if (!handle_)
			return false;
		OVERLAPPED ov = {};
		ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		bool ok = false;
		if (ConnectNamedPipe(handle_, &ov)) {
			ok = true;
		} else {
			const DWORD e = GetLastError();
			if (e == ERROR_PIPE_CONNECTED) {
				ok = true;
			} else if (e == ERROR_IO_PENDING) {
				HANDLE hs[2] = {ov.hEvent, cancel};
				const DWORD w = WaitForMultipleObjects(cancel ? 2 : 1, hs, FALSE, timeoutMs);
				if (w == WAIT_OBJECT_0) {
					DWORD n = 0;
					ok = GetOverlappedResult(handle_, &ov, &n, FALSE) != 0;
				} else {
					CancelIoEx(handle_, &ov);
					DWORD n = 0;
					GetOverlappedResult(handle_, &ov, &n, TRUE);
				}
			}
		}
		CloseHandle(ov.hEvent);
		return ok;
	}

	/* the bridge: the client end */
	bool Connect(const std::string &name, DWORD timeoutMs)
	{
		Close();
		const std::wstring w = Wide(name);
		const ULONGLONG end = GetTickCount64() + timeoutMs;
		for (;;) {
			handle_ = CreateFileW(w.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
			if (handle_ != INVALID_HANDLE_VALUE)
				break;
			handle_ = nullptr;
			if (GetTickCount64() >= end)
				return false;
			if (GetLastError() == ERROR_PIPE_BUSY)
				WaitNamedPipeW(w.c_str(), 200);
			else
				Sleep(50);
		}
		return Init();
	}

	bool Open() const { return handle_ != nullptr && !broken_; }

	bool Send(const Msg &m) { return WriteLine(m.ToJson()); }

	bool WriteLine(const std::string &line)
	{
		std::lock_guard<std::mutex> lock(writeMutex_);
		if (!handle_ || broken_)
			return false;
		const std::string data = line + "\n";
		OVERLAPPED ov = {};
		ov.hEvent = writeEvent_;
		ResetEvent(writeEvent_);
		DWORD n = 0;
		if (!WriteFile(handle_, data.data(), (DWORD)data.size(), &n, &ov)) {
			if (GetLastError() != ERROR_IO_PENDING) {
				broken_ = true;
				return false;
			}
			if (WaitForSingleObject(writeEvent_, 5000) != WAIT_OBJECT_0) {
				CancelIoEx(handle_, &ov);
				GetOverlappedResult(handle_, &ov, &n, TRUE);
				broken_ = true;
				return false;
			}
			if (!GetOverlappedResult(handle_, &ov, &n, FALSE)) {
				broken_ = true;
				return false;
			}
		}
		return n == data.size();
	}

	/* 1 = a line, 0 = nothing within timeoutMs (or `cancel` set), -1 = the other side has gone */
	int ReadLine(std::string &line, DWORD timeoutMs, HANDLE cancel = nullptr)
	{
		for (;;) {
			const size_t nl = buffer_.find('\n');
			if (nl != std::string::npos) {
				line = buffer_.substr(0, nl);
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				buffer_.erase(0, nl + 1);
				return 1;
			}
			if (!handle_ || broken_)
				return -1;
			if (!readPending_) {
				std::memset(&readOv_, 0, sizeof(readOv_));
				readOv_.hEvent = readEvent_;
				ResetEvent(readEvent_);
				DWORD n = 0;
				if (ReadFile(handle_, readBuf_, sizeof(readBuf_), &n, &readOv_)) {
					if (n == 0) {
						broken_ = true;
						return -1;
					}
					buffer_.append(readBuf_, n);
					continue;
				}
				if (GetLastError() != ERROR_IO_PENDING) {
					broken_ = true;
					return -1;
				}
				readPending_ = true;
			}
			HANDLE hs[2] = {readEvent_, cancel};
			const DWORD w = WaitForMultipleObjects(cancel ? 2 : 1, hs, FALSE, timeoutMs);
			if (w != WAIT_OBJECT_0)
				return 0;
			DWORD n = 0;
			readPending_ = false;
			if (!GetOverlappedResult(handle_, &readOv_, &n, FALSE) || n == 0) {
				broken_ = true;
				return -1;
			}
			buffer_.append(readBuf_, n);
		}
	}

	void Close()
	{
		std::lock_guard<std::mutex> lock(writeMutex_);
		if (handle_) {
			if (readPending_) {
				CancelIoEx(handle_, &readOv_);
				DWORD n = 0;
				GetOverlappedResult(handle_, &readOv_, &n, TRUE);
			}
			CloseHandle(handle_);
		}
		if (readEvent_)
			CloseHandle(readEvent_);
		if (writeEvent_)
			CloseHandle(writeEvent_);
		handle_ = readEvent_ = writeEvent_ = nullptr;
		readPending_ = false;
		broken_ = false;
		buffer_.clear();
	}

private:
	bool Init()
	{
		if (!handle_)
			return false;
		readEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		writeEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		broken_ = false;
		return readEvent_ && writeEvent_;
	}

	HANDLE handle_ = nullptr;
	HANDLE readEvent_ = nullptr, writeEvent_ = nullptr;
	OVERLAPPED readOv_ = {};
	bool readPending_ = false;
	std::atomic<bool> broken_{false};
	char readBuf_[1 << 16];
	std::string buffer_;
	std::mutex writeMutex_;
};
#else
/* development on Linux / macOS: a Unix socket with the same interface */
using HANDLE = void *;
class Pipe {
public:
	Pipe() = default;
	~Pipe() { Close(); }
	Pipe(const Pipe &) = delete;
	Pipe &operator=(const Pipe &) = delete;

	static std::string PipeName(const std::string &session) { return "/tmp/myobs-zoom-" + session + ".sock"; }

	bool CreateServer(const std::string &name)
	{
		Close();
		listen_ = socket(AF_UNIX, SOCK_STREAM, 0);
		sockaddr_un a = {};
		a.sun_family = AF_UNIX;
		std::snprintf(a.sun_path, sizeof(a.sun_path), "%s", name.c_str());
		unlink(name.c_str());
		if (listen_ < 0 || bind(listen_, (sockaddr *)&a, sizeof(a)) != 0 || listen(listen_, 1) != 0) {
			Close();
			return false;
		}
		chmod(name.c_str(), 0600);
		path_ = name;
		return true;
	}

	bool WaitClient(unsigned timeoutMs, HANDLE)
	{
		pollfd p = {listen_, POLLIN, 0};
		if (listen_ < 0 || poll(&p, 1, (int)timeoutMs) <= 0)
			return false;
		fd_ = accept(listen_, nullptr, nullptr);
		broken_ = fd_ < 0;
		return fd_ >= 0;
	}

	bool Connect(const std::string &name, unsigned timeoutMs)
	{
		Close();
		const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
		for (;;) {
			fd_ = socket(AF_UNIX, SOCK_STREAM, 0);
			sockaddr_un a = {};
			a.sun_family = AF_UNIX;
			std::snprintf(a.sun_path, sizeof(a.sun_path), "%s", name.c_str());
			if (fd_ >= 0 && connect(fd_, (sockaddr *)&a, sizeof(a)) == 0) {
				broken_ = false;
				return true;
			}
			if (fd_ >= 0)
				close(fd_);
			fd_ = -1;
			if (std::chrono::steady_clock::now() >= end)
				return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
	}

	bool Open() const { return fd_ >= 0 && !broken_; }
	bool Send(const Msg &m) { return WriteLine(m.ToJson()); }

	bool WriteLine(const std::string &line)
	{
		std::lock_guard<std::mutex> lock(writeMutex_);
		if (fd_ < 0 || broken_)
			return false;
		const std::string data = line + "\n";
		size_t done = 0;
		while (done < data.size()) {
			const ssize_t n = send(fd_, data.data() + done, data.size() - done, MSG_NOSIGNAL);
			if (n <= 0) {
				broken_ = true;
				return false;
			}
			done += (size_t)n;
		}
		return true;
	}

	int ReadLine(std::string &line, unsigned timeoutMs, HANDLE = nullptr)
	{
		for (;;) {
			const size_t nl = buffer_.find('\n');
			if (nl != std::string::npos) {
				line = buffer_.substr(0, nl);
				buffer_.erase(0, nl + 1);
				return 1;
			}
			if (fd_ < 0 || broken_)
				return -1;
			pollfd p = {fd_, POLLIN, 0};
			const int r = poll(&p, 1, (int)timeoutMs);
			if (r == 0)
				return 0;
			char buf[65536];
			const ssize_t n = r > 0 ? recv(fd_, buf, sizeof(buf), 0) : -1;
			if (n <= 0) {
				broken_ = true;
				return -1;
			}
			buffer_.append(buf, (size_t)n);
		}
	}

	void Close()
	{
		std::lock_guard<std::mutex> lock(writeMutex_);
		if (fd_ >= 0)
			close(fd_);
		if (listen_ >= 0)
			close(listen_);
		if (!path_.empty())
			unlink(path_.c_str());
		fd_ = listen_ = -1;
		path_.clear();
		buffer_.clear();
		broken_ = false;
	}

private:
	int fd_ = -1, listen_ = -1;
	std::string path_;
	std::string buffer_;
	std::atomic<bool> broken_{false};
	std::mutex writeMutex_;
};
#endif

/* ---------------------------------------------------------------------------------------------
 * Messages (protocol version 1)
 *
 * MyOBS -> bridge
 *   hello      {version, session}                          first message; the bridge answers hello
 *   auth       {client_id, client_secret}                  Meeting SDK app credentials; the bridge makes
 *                                                          the SDK JWT itself (HS256) and authorises the SDK
 *   join       {meeting, password, name, zak, obf, host, capture: "recording"|"streaming", sample_rate}
 *                                                          host=true: start the meeting as its host (needs zak)
 *   leave      {}
 *   subscribe  {slot, user, audio: "isolated"|"mixed"|"none", resolution: 360|720|1080}
 *                                                          the input in shared memory "in<slot>" shows user
 *                                                          (0 = nobody: black, silence)
 *   unsubscribe{slot}
 *   return     {video: bool, audio: bool}                  start / stop sending block "ret" into the meeting
 *   chat_send  {text}                                      a chat message to everyone
 *   mock       {action: "crash"|"manual"|"join"|"leave"|"speak"|"hand"|"chat", user, name, text, raised}
 *                                                          mock bridge only: drives its synthetic meeting
 *   bye        {}                                          the bridge leaves the meeting and exits
 *
 * bridge -> MyOBS
 *   hello      {version, backend: "mock"|"sdk", sdk_version, pid}
 *   status     {state: "idle"|"auth"|"joining"|"waiting_host"|"waiting_room"|"in_meeting"|"ended"|"failed",
 *               error, code, meeting, host, raw: "ok"|"requesting"|"denied"|"none", raw_note}
 *   auth       {ok, error, code}
 *   participant{user, name, video, muted, talking, hand, host, self, order}   added or changed
 *   left       {user, name}
 *   speaker    {user}                                      the active speaker (0 = nobody)
 *   hand       {user, raised}
 *   chat       {user, name, text, time}
 *   slot       {slot, user, width, height, state: "ok"|"no_video"|"waiting"|"error", error}
 *   return_format {width, height, fps}                     what the meeting wants for the return picture
 *   return_stats  {video_frames, audio_chunks, out_of_order, last_code, audio_gaps}
 *   log        {text}
 * ------------------------------------------------------------------------------------------- */

} // namespace myobs_zoom
