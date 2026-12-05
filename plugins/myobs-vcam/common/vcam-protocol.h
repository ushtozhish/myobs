/* MyOBS virtual camera «MyOBS Camera»: what MyOBS (the writer) and the camera modules (readers: the
 * DirectShow filter in the calling application, the Media Foundation source in Windows' Frame Server) share.
 *
 * Frames go through a named shared memory: a header and kSlots NV12 frames (BT.709, limited range, up to
 * 1920×1080 or 1080×1920 pixels). The writer fills the slot after the last written one and then publishes
 * its sequence number (seqlock: a reader checks the slot's number before and after its copy). The writer
 * beats a heartbeat with every frame; a reader that sees no frame for kStaleMs, a header marked stopped or
 * no shared memory at all shows the placeholder «MyOBS — камера остановлена», never a frozen frame.
 *
 * Names: the writer always makes «Local\…» (its own session: the DirectShow filter inside Zoom, Skype,
 * vMix…). Windows' Frame Server (Media Foundation camera of Windows 11) runs in session 0 as LOCAL SERVICE
 * and sees only «Global\…»: the camera module there makes it (services may create global objects) with a
 * security descriptor that lets every local user write it, and MyOBS opens it. Both get the same frames. */
#pragma once

#include <stdint.h>

#define MYOBS_VCAM_NAME_W L"MyOBS Camera"
#define MYOBS_VCAM_SHM_LOCAL_W L"Local\\MyOBSVirtualCamera.v1"
#define MYOBS_VCAM_SHM_GLOBAL_W L"Global\\MyOBSVirtualCamera.v1"
/* HKLM: what the installer registered (Kind = "mf" | "dshow", Error = text) */
#define MYOBS_VCAM_REG_KEY_W L"Software\\MyOBS\\VirtualCamera"

namespace myobs_vcam {

constexpr uint32_t kMagic = 0x3143564Du; /* "MVC1" */
constexpr uint32_t kVersion = 1;
constexpr uint32_t kSlots = 4;
constexpr uint32_t kMaxPixels = 1920u * 1080u;
constexpr uint32_t kMaxSide = 1920u;
constexpr uint32_t kSlotBytes = kMaxPixels * 3u / 2u;
constexpr uint32_t kHeaderBytes = 4096u;
constexpr uint64_t kMappingBytes = (uint64_t)kHeaderBytes + (uint64_t)kSlots * kSlotBytes;
constexpr uint64_t kStaleMs = 1000; /* no frame for a second: the writer is gone or stalled */

enum State : uint32_t { kStopped = 0, kRunning = 1 };

struct Slot {
	volatile int64_t seq; /* frame number written in it; -1 while it is being written */
	uint64_t timestampNs; /* the engine's time of the frame */
	uint32_t width, height;
	uint32_t pad[2];
};

struct Header {
	uint32_t magic, version, headerBytes, slotBytes, slots;
	volatile uint32_t state; /* State */
	volatile uint32_t width, height, fpsNum, fpsDen; /* what the writer sends now */
	volatile int64_t lastSeq;     /* last complete frame, -1 none */
	volatile uint64_t writerBeatMs; /* GetTickCount64 of the writer's last frame */
	volatile uint64_t readerBeatMs; /* GetTickCount64 of a reader's last frame */
	volatile uint64_t readerFrames; /* frames given to applications (all readers) */
	volatile uint32_t readerWidth, readerHeight; /* what the last application asked for */
	Slot slot[kSlots];
};

static_assert(sizeof(Header) <= kHeaderBytes, "header fits its page");

} // namespace myobs_vcam

#ifdef _WIN32
#ifdef MYOBS_VCAM_DEFINE_GUIDS
#include <initguid.h>
#endif
#include <guiddef.h>
/* the DirectShow filter (Windows 10, or Windows 11 when the Media Foundation camera cannot be made) */
DEFINE_GUID(CLSID_MyobsVcamDShow, 0x3eb7e485, 0xa00c, 0x4660, 0xa4, 0xfa, 0x00, 0x37, 0x03, 0x9b, 0xd8, 0xe9);
/* the Media Foundation media source of the Windows 11 virtual camera (MFCreateVirtualCamera) */
DEFINE_GUID(CLSID_MyobsVcamMF, 0x39aff376, 0x2b7c, 0x4e2e, 0xab, 0xa8, 0x30, 0xf8, 0x3a, 0xf5, 0xac, 0xcb);
#endif
