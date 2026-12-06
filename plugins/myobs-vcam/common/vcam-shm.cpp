#include "vcam-shm.hpp"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#endif

namespace myobs_vcam {

#ifdef _WIN32

namespace {

uint64_t NowMs()
{
	return GetTickCount64();
}

/* every local user, the services (Frame Server = LOCAL SERVICE) and app containers may read and write;
 * low integrity label so that sandboxed callers are not refused by the integrity level either */
bool Permissive(SECURITY_ATTRIBUTES &sa, PSECURITY_DESCRIPTOR &sd)
{
	sd = nullptr;
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;WD)(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;GA;;;AC)S:(ML;;NW;;;LW)",
								  SDDL_REVISION_1, &sd, nullptr))
		return false;
	sa.nLength = sizeof(sa);
	sa.lpSecurityDescriptor = sd;
	sa.bInheritHandle = FALSE;
	return true;
}

void InitHeader(Header *h)
{
	std::memset(h, 0, sizeof(Header));
	h->headerBytes = kHeaderBytes;
	h->slotBytes = kSlotBytes;
	h->slots = kSlots;
	h->version = kVersion;
	h->state = kStopped;
	h->lastSeq = -1;
	for (uint32_t i = 0; i < kSlots; i++)
		h->slot[i].seq = -1;
	MemoryBarrier();
	h->magic = kMagic;
}

bool Valid(const Header *h)
{
	return h->magic == kMagic && h->version == kVersion && h->headerBytes == kHeaderBytes && h->slotBytes == kSlotBytes &&
	       h->slots == kSlots;
}

} // namespace

struct Writer::Map {
	HANDLE handle = nullptr;
	uint8_t *base = nullptr;
	Header *Hdr() const { return reinterpret_cast<Header *>(base); }
	~Map()
	{
		if (base)
			UnmapViewOfFile(base);
		if (handle)
			CloseHandle(handle);
	}
};

struct Reader::Map {
	HANDLE handle = nullptr;
	uint8_t *base = nullptr;
	Header *Hdr() const { return reinterpret_cast<Header *>(base); }
	~Map()
	{
		if (base)
			UnmapViewOfFile(base);
		if (handle)
			CloseHandle(handle);
	}
};

namespace {

template<class M> M *MapView(HANDLE h)
{
	if (!h)
		return nullptr;
	void *v = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)kMappingBytes);
	if (!v) {
		CloseHandle(h);
		return nullptr;
	}
	M *m = new M();
	m->handle = h;
	m->base = static_cast<uint8_t *>(v);
	return m;
}

HANDLE Create(const wchar_t *name, bool permissive, bool &existed)
{
	SECURITY_ATTRIBUTES sa = {};
	PSECURITY_DESCRIPTOR sd = nullptr;
	const bool haveSd = permissive && Permissive(sa, sd);
	HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, haveSd ? &sa : nullptr, PAGE_READWRITE, (DWORD)(kMappingBytes >> 32),
				      (DWORD)(kMappingBytes & 0xFFFFFFFFu), name);
	existed = h && GetLastError() == ERROR_ALREADY_EXISTS;
	if (sd)
		LocalFree(sd);
	return h;
}

} // namespace

Writer::Writer() = default;

Writer::~Writer()
{
	Close();
}

bool Writer::Open(std::string &error)
{
	if (local_)
		return true;
	bool existed = false;
	HANDLE h = Create(MYOBS_VCAM_SHM_LOCAL_W, true, existed);
	local_ = MapView<Map>(h);
	if (!local_) {
		error = "the shared memory of the camera could not be made (" + std::to_string(GetLastError()) + ")";
		return false;
	}
	if (!existed || !Valid(local_->Hdr()))
		InitHeader(local_->Hdr());
	seq_ = std::max<int64_t>(seq_, (int64_t)local_->Hdr()->lastSeq);
	nextGlobalTry_ = 0;
	TryGlobal();
	return true;
}

void Writer::TryGlobal()
{
	if (global_ || NowMs() < nextGlobalTry_)
		return;
	nextGlobalTry_ = NowMs() + 1000;
	HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, MYOBS_VCAM_SHM_GLOBAL_W);
	bool existed = true;
	if (!h) /* only with the right to make global objects (administrator); else the Frame Server makes it */
		h = Create(MYOBS_VCAM_SHM_GLOBAL_W, true, existed);
	global_ = MapView<Map>(h);
	if (global_) {
		if (!existed || !Valid(global_->Hdr()))
			InitHeader(global_->Hdr());
		seq_ = std::max<int64_t>(seq_, (int64_t)global_->Hdr()->lastSeq);
		Header *hd = global_->Hdr();
		hd->width = w_;
		hd->height = h_;
		hd->fpsNum = fpsNum_;
		hd->fpsDen = fpsDen_;
	}
}

bool Writer::IsOpen() const
{
	return local_ != nullptr;
}

bool Writer::HasGlobal() const
{
	return global_ != nullptr;
}

void Writer::SetFormat(uint32_t w, uint32_t h, uint32_t fpsNum, uint32_t fpsDen)
{
	w_ = w;
	h_ = h;
	fpsNum_ = fpsNum ? fpsNum : 30;
	fpsDen_ = fpsDen ? fpsDen : 1;
	for (Map *m : {local_, global_})
		if (m) {
			Header *hd = m->Hdr();
			hd->width = w_;
			hd->height = h_;
			hd->fpsNum = fpsNum_;
			hd->fpsDen = fpsDen_;
		}
}

bool Writer::Write(const uint8_t *y, uint32_t pitchY, const uint8_t *uv, uint32_t pitchUV, uint32_t w, uint32_t h, uint64_t tsNs)
{
	if (!local_ || w < 2 || h < 2 || (uint64_t)w * h > kMaxPixels || w > kMaxSide || h > kMaxSide)
		return false;
	TryGlobal();
	const int64_t seq = ++seq_;
	const uint32_t i = (uint32_t)(seq % kSlots);
	for (Map *m : {local_, global_}) {
		if (!m)
			continue;
		Header *hd = m->Hdr();
		Slot &s = hd->slot[i];
		InterlockedExchange64((volatile LONG64 *)&s.seq, -1);
		uint8_t *dst = m->base + kHeaderBytes + (size_t)i * kSlotBytes;
		for (uint32_t r = 0; r < h; r++)
			std::memcpy(dst + (size_t)r * w, y + (size_t)r * pitchY, w);
		uint8_t *duv = dst + (size_t)w * h;
		for (uint32_t r = 0; r < h / 2; r++)
			std::memcpy(duv + (size_t)r * w, uv + (size_t)r * pitchUV, w);
		s.width = w;
		s.height = h;
		s.timestampNs = tsNs;
		MemoryBarrier();
		InterlockedExchange64((volatile LONG64 *)&s.seq, seq);
		hd->width = w;
		hd->height = h;
		hd->fpsNum = fpsNum_;
		hd->fpsDen = fpsDen_;
		hd->writerBeatMs = NowMs();
		hd->state = kRunning;
		InterlockedExchange64((volatile LONG64 *)&hd->lastSeq, seq);
	}
	written_++;
	return true;
}

void Writer::SetStopped()
{
	for (Map *m : {local_, global_})
		if (m) {
			m->Hdr()->state = kStopped;
			MemoryBarrier();
		}
}

void Writer::Close()
{
	SetStopped();
	delete global_;
	global_ = nullptr;
	delete local_;
	local_ = nullptr;
}

uint64_t Writer::ReaderFrames() const
{
	uint64_t n = 0;
	for (Map *m : {local_, global_})
		if (m)
			n += m->Hdr()->readerFrames;
	return n;
}

uint64_t Writer::ReaderAgeMs() const
{
	uint64_t beat = 0;
	for (Map *m : {local_, global_})
		if (m)
			beat = std::max<uint64_t>(beat, (uint64_t)m->Hdr()->readerBeatMs);
	return beat ? NowMs() - std::min(beat, NowMs()) : UINT64_MAX;
}

void Writer::ReaderSize(uint32_t &w, uint32_t &h) const
{
	w = h = 0;
	uint64_t beat = 0;
	for (Map *m : {local_, global_})
		if (m && m->Hdr()->readerBeatMs >= beat && m->Hdr()->readerWidth) {
			beat = m->Hdr()->readerBeatMs;
			w = m->Hdr()->readerWidth;
			h = m->Hdr()->readerHeight;
		}
}

/* ---- reader ---- */

Reader::Reader() = default;

Reader::~Reader()
{
	Close();
}

void Reader::Close()
{
	delete map_;
	map_ = nullptr;
	lastSeq_ = -1;
}

bool Reader::Ensure()
{
	if (map_)
		return true;
	if (NowMs() < nextTry_)
		return false;
	nextTry_ = NowMs() + 500;
	HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, MYOBS_VCAM_SHM_LOCAL_W);
	if (!h)
		h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, MYOBS_VCAM_SHM_GLOBAL_W);
	bool made = false;
	if (!h) {
		/* the Frame Server (session 0, a service) makes the global memory MyOBS then opens */
		DWORD session = 1;
		if (ProcessIdToSessionId(GetCurrentProcessId(), &session) && session == 0) {
			bool existed = false;
			h = Create(MYOBS_VCAM_SHM_GLOBAL_W, true, existed);
			made = h && !existed;
		}
	}
	map_ = MapView<Map>(h);
	if (map_ && (made || !Valid(map_->Hdr())))
		InitHeader(map_->Hdr());
	return map_ != nullptr;
}

bool Reader::Alive() const
{
	if (!map_ || !Valid(map_->Hdr()))
		return false;
	const Header *hd = map_->Hdr();
	const uint64_t now = NowMs(), beat = hd->writerBeatMs;
	return hd->state == kRunning && hd->lastSeq >= 0 && beat <= now + 100 && now - std::min(beat, now) < kStaleMs;
}

bool Reader::WriterFormat(uint32_t &w, uint32_t &h, uint32_t &fpsNum, uint32_t &fpsDen)
{
	if (!Ensure() || !Alive())
		return false;
	const Header *hd = map_->Hdr();
	w = hd->width;
	h = hd->height;
	fpsNum = hd->fpsNum ? hd->fpsNum : 30;
	fpsDen = hd->fpsDen ? hd->fpsDen : 1;
	return w >= 2 && h >= 2;
}

Reader::Got Reader::Fill(const OutPlane &dst)
{
	const size_t bytes = Nv12Bytes(dst.width, dst.height);
	auto copyFrom = [&](const std::vector<uint8_t> &buf) { ScaleNv12(Nv12In(buf.data(), dst.width, dst.height), dst); };
	if (Ensure() && Alive()) {
		Header *hd = map_->Hdr();
		hd->readerBeatMs = NowMs();
		hd->readerWidth = dst.width;
		hd->readerHeight = dst.height;
		InterlockedIncrement64((volatile LONG64 *)&hd->readerFrames);
		/* a frame is taken out of its slot as a whole: its number is read before and after the copy (the
		 * writer marks the slot -1 while it writes it), and the picture only becomes the one we show when
		 * both agree. A slot that changed under us is read again - never half of one frame and half of another. */
		for (int attempt = 0; attempt < 8; attempt++) {
			const int64_t seq = hd->lastSeq;
			if (seq < 0)
				break;
			if (seq == lastSeq_ && lastW_ == dst.width && lastH_ == dst.height && last_.size() == bytes) {
				copyFrom(last_);
				return Got::SameFrame;
			}
			const Slot &s = hd->slot[seq % kSlots];
			if (s.seq != seq)
				continue;
			const uint32_t w = s.width, h = s.height;
			if (w < 2 || h < 2 || (uint64_t)w * h > kMaxPixels || w > kMaxSide || h > kMaxSide)
				break;
			const size_t raw = Nv12Bytes(w, h);
			scratch_.resize(raw);
			std::memcpy(scratch_.data(), map_->base + kHeaderBytes + (size_t)(seq % kSlots) * kSlotBytes, raw);
			MemoryBarrier();
			if (s.seq != seq || hd->slot[seq % kSlots].seq != seq)
				continue; /* the writer overwrote this slot while we copied: take the newest frame instead */
			last_.resize(bytes);
			ScaleNv12(Nv12In(scratch_.data(), w, h), Nv12Out(last_.data(), dst.width, dst.height));
			lastSeq_ = seq;
			lastW_ = dst.width;
			lastH_ = dst.height;
			copyFrom(last_);
			return Got::NewFrame;
		}
		if (last_.size() == bytes && lastW_ == dst.width && lastH_ == dst.height) {
			copyFrom(last_); /* the newest frame could not be taken whole: the last one again, never a torn one */
			return Got::SameFrame;
		}
	}
	if (phW_ != dst.width || phH_ != dst.height || placeholder_.size() != bytes) {
		placeholder_ = Placeholder(dst.width, dst.height);
		phW_ = dst.width;
		phH_ = dst.height;
	}
	copyFrom(placeholder_);
	lastSeq_ = -1;
	return Got::Placeholder;
}

#else /* not Windows: no camera; the engine's code still builds */

struct Writer::Map {};
struct Reader::Map {};
Writer::Writer() = default;
Writer::~Writer() = default;
bool Writer::Open(std::string &error)
{
	error = "the virtual camera needs Windows";
	return false;
}
void Writer::Close() {}
bool Writer::IsOpen() const
{
	return false;
}
bool Writer::Write(const uint8_t *, uint32_t, const uint8_t *, uint32_t, uint32_t, uint32_t, uint64_t)
{
	return false;
}
void Writer::SetFormat(uint32_t w, uint32_t h, uint32_t n, uint32_t d)
{
	w_ = w;
	h_ = h;
	fpsNum_ = n;
	fpsDen_ = d;
}
void Writer::SetStopped() {}
bool Writer::HasGlobal() const
{
	return false;
}
void Writer::TryGlobal() {}
uint64_t Writer::ReaderFrames() const
{
	return 0;
}
uint64_t Writer::ReaderAgeMs() const
{
	return UINT64_MAX;
}
void Writer::ReaderSize(uint32_t &w, uint32_t &h) const
{
	w = h = 0;
}
Reader::Reader() = default;
Reader::~Reader() = default;
void Reader::Close() {}
bool Reader::Ensure()
{
	return false;
}
bool Reader::Alive() const
{
	return false;
}
bool Reader::WriterFormat(uint32_t &, uint32_t &, uint32_t &, uint32_t &)
{
	return false;
}
Reader::Got Reader::Fill(const OutPlane &dst)
{
	if (phW_ != dst.width || phH_ != dst.height) {
		placeholder_ = Placeholder(dst.width, dst.height);
		phW_ = dst.width;
		phH_ = dst.height;
	}
	ScaleNv12(Nv12In(placeholder_.data(), dst.width, dst.height), dst);
	return Got::Placeholder;
}

#endif

} // namespace myobs_vcam
