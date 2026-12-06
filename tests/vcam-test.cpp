// «MyOBS Camera» on Windows, without the engine:
//   1. frames: sizes, NV12 scaling with bands, BGRA -> NV12 (BT.709 limited), the placeholder;
//   2. shared memory: what the writer writes the reader gets (any size), stopped / stalled -> placeholder;
//   3. registration (administrator, as the installer): DirectShow filter registered and listed by Windows,
//      a DirectShow graph (camera -> Sample Grabber -> Null Renderer) receives MyOBS's frames and the
//      placeholder after a stop; Windows 11: the Media Foundation camera made, listed, and read through a
//      Source Reader (the Frame Server loads our module); removed again at the end.
// Exit code: number of failures. Parts the machine cannot do (no administrator, no Frame Server) say SKIP.
#include <windows.h>
#include <shlobj.h>
#include <dshow.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#define MYOBS_VCAM_DEFINE_GUIDS
#include "vcam-protocol.h"
#include "vcam-frames.hpp"
#include "vcam-shm.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace myobs_vcam;

static int g_fail = 0;
static void Check(bool ok, const std::string &what)
{
	std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what.c_str());
	std::fflush(stdout);
	if (!ok)
		g_fail++;
}

static void Sleep(int ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/* ---- 1. frames ---- */

static void Frames()
{
	uint32_t w, h;
	CameraSize(1920, 1080, 0, w, h);
	Check(w == 1920 && h == 1080, "size: a 1920×1080 project gives 1920×1080");
	CameraSize(3840, 2160, 0, w, h);
	Check(w == 1920 && h == 1080, "size: a 4K project is made 1920×1080");
	CameraSize(1080, 1920, 0, w, h);
	Check(w == 1080 && h == 1920, "size: a vertical 1080×1920 project stays vertical");
	CameraSize(1920, 1080, 720, w, h);
	Check(w == 1280 && h == 720, "size: «1280×720»");
	CameraSize(1080, 1920, 720, w, h);
	Check(w == 720 && h == 1280, "size: «1280×720» of a vertical project is 720×1280");
	CameraSize(1280, 1024, 0, w, h);
	Check(w == 1280 && h == 1024 && (uint64_t)w * h <= kMaxPixels, "size: a 5:4 project as it is");

	uint8_t y, u, v;
	RgbToYuv709(255, 255, 255, y, u, v);
	Check(y == 235 && u == 128 && v == 128, "BT.709 limited: white = 235/128/128");
	RgbToYuv709(0, 0, 0, y, u, v);
	Check(y == 16 && u == 128 && v == 128, "BT.709 limited: black = 16/128/128");
	RgbToYuv709(255, 0, 0, y, u, v);
	Check(std::abs(y - 63) <= 1 && std::abs(u - 102) <= 1 && std::abs(v - 240) <= 1, "BT.709 limited: red = 63/102/240");

	/* scaling: a flat colour stays the colour; 16:9 into 4:3 gets black bands top and bottom */
	std::vector<uint8_t> src(Nv12Bytes(640, 360)), dst(Nv12Bytes(640, 480));
	FillNv12(Nv12Out(src.data(), 640, 360), 150, 60, 200);
	ScaleNv12(Nv12In(src.data(), 640, 360), Nv12Out(dst.data(), 640, 480));
	Check(dst[(size_t)240 * 640 + 320] == 150 && dst[(size_t)2 * 640 + 320] == 16, "scaling: the picture fitted, black bands");
	const uint8_t *uv = dst.data() + 640 * 480;
	Check(uv[(size_t)120 * 640 + 320] == 60 && uv[(size_t)120 * 640 + 321] == 200 && uv[(size_t)1 * 640 + 320] == 128,
	      "scaling: colour planes follow, bands neutral");
	std::vector<uint8_t> same(src.size());
	ScaleNv12(Nv12In(src.data(), 640, 360), Nv12Out(same.data(), 640, 360));
	Check(same == src, "scaling: the same size is an exact copy");
	/* bilinear: a gradient stays monotonic when made smaller */
	for (uint32_t r = 0; r < 360; r++)
		for (uint32_t c = 0; c < 640; c++)
			src[(size_t)r * 640 + c] = (uint8_t)(16 + c * 219 / 639);
	std::vector<uint8_t> half(Nv12Bytes(320, 180));
	ScaleNv12(Nv12In(src.data(), 640, 360), Nv12Out(half.data(), 320, 180));
	bool mono = true;
	for (uint32_t c = 1; c < 320; c++)
		mono = mono && half[(size_t)90 * 320 + c] >= half[(size_t)90 * 320 + c - 1];
	Check(mono && half[(size_t)90 * 320] < 20 && half[(size_t)90 * 320 + 319] > 230, "scaling: a gradient stays smooth (bilinear)");

	/* the placeholder: dark like the program, the logo's red, bright text */
	const std::vector<uint8_t> ph = Placeholder(1280, 720);
	uint8_t by, bu, bv;
	RgbToYuv709(0x15, 0x17, 0x1a, by, bu, bv);
	int bright = 0, red = 0;
	for (uint32_t r = (uint32_t)(720 * 0.62); r < (uint32_t)(720 * 0.72); r++)
		for (uint32_t c = 0; c < 1280; c++)
			bright += ph[(size_t)r * 1280 + c] > 180;
	const uint8_t *puv = ph.data() + 1280 * 720;
	for (uint32_t r = 0; r < 360; r++)
		for (uint32_t c = 0; c < 640; c++)
			red += puv[(size_t)r * 1280 + 2 * c + 1] > 200; /* V high = red */
	std::printf("  placeholder: corner Y %d (background %d), bright text pixels %d, red chroma samples %d\n", ph[(size_t)20 * 1280 + 20],
		    by, bright, red);
	Check(std::abs(ph[(size_t)360 * 1280 + 5] - by) <= 2, "placeholder: the program's dark background");
	Check(bright > 2000, "placeholder: the text «MyOBS — камера остановлена» is drawn");
	Check(red > 1000, "placeholder: the logo (Program's red screen)");
	/* every size is drawn for itself (no scaled blur): a half one too */
	const std::vector<uint8_t> ph2 = Placeholder(640, 360);
	Check(ph2.size() == Nv12Bytes(640, 360), "placeholder: drawn at the size asked");
}

/* ---- 2. shared memory ---- */

static void Solid(std::vector<uint8_t> &f, uint32_t w, uint32_t h, uint8_t y, uint8_t u, uint8_t v)
{
	f.resize(Nv12Bytes(w, h));
	FillNv12(Nv12Out(f.data(), w, h), y, u, v);
}

static void Shm()
{
	Writer wr;
	std::string err;
	Check(wr.Open(err), "shared memory: MyOBS makes it (" + err + ")");
	wr.SetFormat(640, 360, 30, 1);
	Reader rd;
	std::vector<uint8_t> f, out(Nv12Bytes(640, 360)), big(Nv12Bytes(1280, 720));
	Check(rd.Fill(Nv12Out(out.data(), 640, 360)) == Reader::Got::Placeholder, "reader: nothing written yet - the placeholder");
	Solid(f, 640, 360, 100, 90, 170);
	wr.Write(f.data(), 640, f.data() + 640 * 360, 640, 640, 360, 1);
	Sleep(600); /* the reader looks again at most twice a second */
	Check(rd.Fill(Nv12Out(out.data(), 640, 360)) == Reader::Got::NewFrame && out == f, "reader: gets the frame as written");
	Check(rd.Fill(Nv12Out(out.data(), 640, 360)) == Reader::Got::SameFrame && out == f, "reader: the same frame again until a new one");
	uint32_t w, h, n, d;
	Check(rd.WriterFormat(w, h, n, d) && w == 640 && h == 360 && n == 30 && d == 1, "reader: knows what MyOBS sends (offered first)");
	Check(rd.Fill(Nv12Out(big.data(), 1280, 720)) == Reader::Got::NewFrame && big[(size_t)360 * 1280 + 640] == 100,
	      "reader: another size asked - the frame scaled to it");
	Check(wr.ReaderFrames() >= 3 && wr.ReaderAgeMs() < 1000, "writer: sees that an application takes frames");
	uint32_t aw, ah;
	wr.ReaderSize(aw, ah);
	Check(aw == 1280 && ah == 720, "writer: knows the size the application asked for");
	/* the frames of the checks above have three different values (Y 100, U 90, V 170); from here on every
	 * frame is one value everywhere, so a frame that is not is a torn one. Take the last of the old ones first. */
	Solid(f, 640, 360, 10, 10, 10);
	wr.Write(f.data(), 640, f.data() + 640 * 360, 640, 640, 360, 2);
	for (int i = 0; i < 20 && rd.Fill(Nv12Out(out.data(), 640, 360)) != Reader::Got::NewFrame; i++)
		Sleep(50);
	/* frames in a row: every new one arrives, none torn (writer much faster than the reader) */
	int torn = 0, got = 0;
	std::atomic<bool> stop{false};
	std::thread t([&]() {
		std::vector<uint8_t> g;
		for (int i = 0; !stop; i++) {
			const uint8_t val = (uint8_t)(20 + (i % 200));
			Solid(g, 640, 360, val, val, val);
			wr.Write(g.data(), 640, g.data() + 640 * 360, 640, 640, 360, 1000 + i);
			Sleep(2);
		}
	});
	for (int i = 0; i < 300; i++) {
		if (rd.Fill(Nv12Out(out.data(), 640, 360)) == Reader::Got::NewFrame) {
			got++;
			const uint8_t a = out[0], b = out[out.size() / 2], c = out[out.size() - 1];
			if (a != b || b != c) {
				if (torn < 3)
					std::printf("  torn frame: first %d, middle %d, last %d\n", a, b, c);
				torn++;
			}
		}
		Sleep(1);
	}
	stop = true;
	t.join();
	Check(got > 50 && torn == 0, "shared memory: " + std::to_string(got) + " frames read while written fast, none torn");
	wr.SetStopped();
	Check(rd.Fill(Nv12Out(out.data(), 640, 360)) == Reader::Got::Placeholder, "writer stopped: the placeholder at once");
	wr.Write(f.data(), 640, f.data() + 640 * 360, 640, 640, 360, 5);
	Check(rd.Fill(Nv12Out(out.data(), 640, 360)) == Reader::Got::NewFrame, "writer again: frames again");
	Sleep((int)kStaleMs + 200);
	Check(rd.Fill(Nv12Out(out.data(), 640, 360)) == Reader::Got::Placeholder,
	      "writer stalled (no frame for a second, MyOBS hung or closed): the placeholder, not a frozen frame");
	Check(!wr.Write(f.data(), 640, f.data(), 640, 4000, 2000, 6), "writer: a frame larger than 1920×1080 is refused");
	wr.Close();
}

/* ---- 3. registration and real use ---- */

static std::wstring Dir()
{
	wchar_t p[MAX_PATH];
	GetModuleFileNameW(nullptr, p, MAX_PATH);
	std::wstring s = p;
	return s.substr(0, s.find_last_of(L"\\/"));
}

static DWORD RunSetup(const std::wstring &args)
{
	std::wstring cmd = L"\"" + Dir() + L"\\myobs-vcam-setup.exe\" " + args;
	STARTUPINFOW si = {sizeof(si)};
	PROCESS_INFORMATION pi = {};
	std::vector<wchar_t> buf(cmd.begin(), cmd.end());
	buf.push_back(0);
	if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi))
		return GetLastError();
	WaitForSingleObject(pi.hProcess, 120000);
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	return code;
}

static std::string Kind()
{
	wchar_t v[64] = {};
	DWORD n = sizeof(v);
	if (RegGetValueW(HKEY_LOCAL_MACHINE, MYOBS_VCAM_REG_KEY_W, L"Kind", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, v, &n) != ERROR_SUCCESS)
		return "";
	char b[64];
	WideCharToMultiByte(CP_UTF8, 0, v, -1, b, 64, nullptr, nullptr);
	return b;
}

static bool DShowListed()
{
	bool found = false;
	ICreateDevEnum *de = nullptr;
	IEnumMoniker *em = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum, (void **)&de)) &&
	    de->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &em, 0) == S_OK) {
		IMoniker *m = nullptr;
		while (em->Next(1, &m, nullptr) == S_OK) {
			IPropertyBag *bag = nullptr;
			if (SUCCEEDED(m->BindToStorage(nullptr, nullptr, IID_IPropertyBag, (void **)&bag))) {
				VARIANT v;
				VariantInit(&v);
				if (SUCCEEDED(bag->Read(L"FriendlyName", &v, nullptr)) && v.vt == VT_BSTR && wcscmp(v.bstrVal, MYOBS_VCAM_NAME_W) == 0)
					found = true;
				VariantClear(&v);
				bag->Release();
			}
			m->Release();
		}
		em->Release();
	}
	if (de)
		de->Release();
	return found;
}

/* qedit.h is not in the Windows SDK any more; the Sample Grabber itself still is in Windows */
struct __declspec(uuid("0579154A-2B53-4994-B0D0-E773148EFF85")) ISampleGrabberCB : public IUnknown {
	virtual HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample *) = 0;
	virtual HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE *, long) = 0;
};
struct __declspec(uuid("6B652FFF-11FE-4fce-92AD-0266B5D7C78F")) ISampleGrabber : public IUnknown {
	virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE *) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long *, long *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample **) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB *, long) = 0;
};
static const CLSID kSampleGrabber = {0xC1F400A0, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
static const CLSID kNullRenderer = {0xC1F400A4, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};

class Grab : public ISampleGrabberCB {
public:
	STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
	{
		if (riid == IID_IUnknown || riid == __uuidof(ISampleGrabberCB)) {
			*ppv = static_cast<ISampleGrabberCB *>(this);
			return S_OK;
		}
		*ppv = nullptr;
		return E_NOINTERFACE;
	}
	STDMETHODIMP_(ULONG) AddRef() override { return 2; }
	STDMETHODIMP_(ULONG) Release() override { return 1; }
	STDMETHODIMP SampleCB(double, IMediaSample *) override { return S_OK; }
	STDMETHODIMP BufferCB(double, BYTE *p, long n) override
	{
		std::lock_guard<std::mutex> lock(m);
		last.assign(p, p + n);
		frames++;
		return S_OK;
	}
	std::mutex m;
	std::vector<uint8_t> last;
	std::atomic<int> frames{0};
};

static IPin *FirstPin(IBaseFilter *f, PIN_DIRECTION dir)
{
	IEnumPins *e = nullptr;
	IPin *p = nullptr, *found = nullptr;
	if (FAILED(f->EnumPins(&e)))
		return nullptr;
	while (!found && e->Next(1, &p, nullptr) == S_OK) {
		PIN_DIRECTION d;
		if (SUCCEEDED(p->QueryDirection(&d)) && d == dir)
			found = p;
		else
			p->Release();
	}
	e->Release();
	return found;
}

/* MyOBS writes frames while a test reads the camera */
struct Feeder {
	Writer wr;
	std::atomic<bool> stop{false};
	std::atomic<uint8_t> y{100};
	std::thread t;
	void Start()
	{
		std::string err;
		wr.Open(err);
		wr.SetFormat(640, 360, 30, 1);
		t = std::thread([this]() {
			std::vector<uint8_t> f;
			uint64_t ts = 0;
			while (!stop) {
				Solid(f, 640, 360, y, 90, 170);
				wr.Write(f.data(), 640, f.data() + 640 * 360, 640, 640, 360, ts += 33333333);
				Sleep(33);
			}
		});
	}
	void Finish()
	{
		stop = true;
		if (t.joinable())
			t.join();
		wr.SetStopped();
	}
};

static void DirectShowGraph(Feeder &feed)
{
	IBaseFilter *cam = nullptr, *grab = nullptr, *null = nullptr;
	IGraphBuilder *g = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_MyobsVcamDShow, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, (void **)&cam);
	Check(SUCCEEDED(hr), "DirectShow: «MyOBS Camera» filter made through its registration");
	if (FAILED(hr))
		return;
	if (FAILED(CoCreateInstance(kSampleGrabber, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, (void **)&grab)) ||
	    FAILED(CoCreateInstance(kNullRenderer, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, (void **)&null)) ||
	    FAILED(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder, (void **)&g))) {
		std::printf("SKIP DirectShow graph: no Sample Grabber / Null Renderer on this Windows\n");
		if (cam)
			cam->Release();
		if (grab)
			grab->Release();
		if (null)
			null->Release();
		return;
	}
	Grab cb;
	ISampleGrabber *sg = nullptr;
	grab->QueryInterface(__uuidof(ISampleGrabber), (void **)&sg);
	AM_MEDIA_TYPE mt = {};
	mt.majortype = MEDIATYPE_Video;
	mt.subtype = MEDIASUBTYPE_NV12;
	sg->SetMediaType(&mt);
	sg->SetCallback(&cb, 1);
	g->AddFilter(cam, L"MyOBS Camera");
	g->AddFilter(grab, L"Grabber");
	g->AddFilter(null, L"Null");
	IPin *camOut = FirstPin(cam, PINDIR_OUTPUT), *gIn = FirstPin(grab, PINDIR_INPUT), *gOut = FirstPin(grab, PINDIR_OUTPUT),
	     *nIn = FirstPin(null, PINDIR_INPUT);
	hr = g->ConnectDirect(camOut, gIn, nullptr);
	Check(SUCCEEDED(hr), "DirectShow: the camera connects (NV12)");
	if (SUCCEEDED(hr))
		g->ConnectDirect(gOut, nIn, nullptr);
	AM_MEDIA_TYPE got = {};
	if (SUCCEEDED(sg->GetConnectedMediaType(&got)) && got.formattype == FORMAT_VideoInfo && got.pbFormat) {
		const VIDEOINFOHEADER *vih = reinterpret_cast<const VIDEOINFOHEADER *>(got.pbFormat);
		std::printf("  DirectShow format: %ldx%ld, %.2f fps\n", vih->bmiHeader.biWidth, vih->bmiHeader.biHeight,
			    vih->AvgTimePerFrame ? 1e7 / vih->AvgTimePerFrame : 0.0);
		Check(vih->bmiHeader.biWidth == 640 && std::abs(vih->bmiHeader.biHeight) == 360,
		      "DirectShow: offers what MyOBS sends first (640×360 here)");
		CoTaskMemFree(got.pbFormat);
	}
	IMediaControl *mc = nullptr;
	g->QueryInterface(IID_IMediaControl, (void **)&mc);
	if (mc && SUCCEEDED(hr)) {
		mc->Run();
		Sleep(1500);
		std::vector<uint8_t> last;
		{
			std::lock_guard<std::mutex> lock(cb.m);
			last = cb.last;
		}
		std::printf("  DirectShow: %d frames in 1.5 s\n", cb.frames.load());
		Check(cb.frames > 25 && cb.frames < 70, "DirectShow: frames at the camera's rate (30 fps)");
		Check(last.size() == Nv12Bytes(640, 360) && last[(size_t)180 * 640 + 320] == 100 && last[640 * 360 + 90 * 640 + 320] == 90 &&
			      last[640 * 360 + 90 * 640 + 321] == 170,
		      "DirectShow: the application gets MyOBS's frame (Y 100, U 90, V 170)");
		feed.y = 200;
		Sleep(300);
		{
			std::lock_guard<std::mutex> lock(cb.m);
			last = cb.last;
		}
		Check(!last.empty() && last[(size_t)180 * 640 + 320] == 200, "DirectShow: and the next ones as they change");
		feed.Finish();
		Sleep(300);
		{
			std::lock_guard<std::mutex> lock(cb.m);
			last = cb.last;
		}
		const std::vector<uint8_t> ph = Placeholder(640, 360);
		size_t diff = 0;
		for (size_t i = 0; i < std::min(ph.size(), last.size()); i++)
			diff += (size_t)std::abs((int)ph[i] - (int)last[i]);
		Check(last.size() == ph.size() && diff / std::max<size_t>(1, ph.size()) < 2,
		      "DirectShow: MyOBS stopped - the application gets the placeholder «MyOBS — камера остановлена»");
		mc->Stop();
		mc->Release();
	}
	for (IPin *p : {camOut, gIn, gOut, nIn})
		if (p)
			p->Release();
	sg->Release();
	g->Release();
	cam->Release();
	grab->Release();
	null->Release();
}

static void MediaFoundation(Feeder &feed)
{
	if (FAILED(MFStartup(MF_VERSION))) {
		std::printf("SKIP Media Foundation: MFStartup failed\n");
		return;
	}
	IMFAttributes *a = nullptr;
	MFCreateAttributes(&a, 1);
	a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
	IMFActivate **devs = nullptr;
	UINT32 n = 0;
	IMFActivate *mine = nullptr;
	for (int attempt = 0; attempt < 10 && !mine; attempt++) {
		if (SUCCEEDED(MFEnumDeviceSources(a, &devs, &n))) {
			for (UINT32 i = 0; i < n; i++) {
				WCHAR *name = nullptr;
				UINT32 len = 0;
				if (!mine && SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len)) &&
				    wcsstr(name, L"MyOBS Camera")) {
					mine = devs[i];
					mine->AddRef();
				}
				if (name)
					CoTaskMemFree(name);
				devs[i]->Release();
			}
			CoTaskMemFree(devs);
		}
		if (!mine)
			Sleep(500);
	}
	Check(mine != nullptr, "Media Foundation: «MyOBS Camera» is listed as a camera (browsers, Store apps see this list)");
	if (mine) {
		IMFMediaSource *src = nullptr;
		HRESULT hr = mine->ActivateObject(IID_PPV_ARGS(&src));
		IMFSourceReader *r = nullptr;
		if (SUCCEEDED(hr))
			hr = MFCreateSourceReaderFromMediaSource(src, nullptr, &r);
		std::printf("  Media Foundation: camera opened: 0x%08lx\n", (unsigned long)hr);
		int samples = 0;
		uint8_t y = 0;
		for (int i = 0; SUCCEEDED(hr) && i < 60 && samples < 10; i++) {
			DWORD stream = 0, flags = 0;
			LONGLONG ts = 0;
			IMFSample *s = nullptr;
			hr = r->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream, &flags, &ts, &s);
			if (s) {
				IMFMediaBuffer *b = nullptr;
				if (SUCCEEDED(s->ConvertToContiguousBuffer(&b))) {
					BYTE *p = nullptr;
					DWORD max = 0, cur = 0;
					if (SUCCEEDED(b->Lock(&p, &max, &cur)) && cur > 0) {
						IMFMediaType *t = nullptr;
						UINT32 w = 0, h = 0;
						if (SUCCEEDED(r->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &t))) {
							MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
							t->Release();
						}
						if (w && h && cur >= w * h)
							y = p[(size_t)(h / 2) * w + w / 2];
						b->Unlock();
						samples++;
					}
					b->Release();
				}
				s->Release();
			}
		}
		std::printf("  Media Foundation: %d frames read, centre Y %d (MyOBS sends %d)\n", samples, y, (int)feed.y.load());
		Check(samples >= 10, "Media Foundation: the Frame Server gives frames of «MyOBS Camera» to an application");
		Check(std::abs((int)y - (int)feed.y.load()) <= 2, "Media Foundation: the frames are MyOBS's (through the Frame Server's memory)");
		if (r)
			r->Release();
		if (src) {
			src->Shutdown();
			src->Release();
		}
		mine->ShutdownObject();
		mine->Release();
	}
	a->Release();
	MFShutdown();
}

static void Registration()
{
	if (!IsUserAnAdmin()) {
		std::printf("SKIP registration: not an administrator (the installer does it as administrator)\n");
		return;
	}
	OSVERSIONINFOW v = {sizeof(v)};
	using RtlGetVersionFn = LONG(WINAPI *)(OSVERSIONINFOW *);
	if (auto fn = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))
		fn(&v);
	std::printf("  Windows build %lu\n", v.dwBuildNumber);

	/* DirectShow (Windows 10 path, or forced) */
	Feeder feed;
	feed.Start();
	Check(RunSetup(L"install --dshow") == 0, "setup: install --dshow");
	Check(DShowListed(), "DirectShow: Windows lists «MyOBS Camera» under video capture sources");
	DirectShowGraph(feed);
	feed.Finish();
	Check(RunSetup(L"uninstall") == 0 && !DShowListed() && Kind().empty(), "setup: uninstall removes the DirectShow camera and its record");

	/* what the installer does: Windows 11 -> Media Foundation camera */
	Feeder feed2;
	feed2.Start();
	const DWORD code = RunSetup(L"install");
	const std::string kind = Kind();
	std::printf("  installed as «%s»\n", kind.c_str());
	Check(code == 0 && !kind.empty(), "setup: install (as the installer runs it)");
	if (v.dwBuildNumber >= 22000) {
		if (kind.find("mf") != std::string::npos) {
			Check(!DShowListed() || kind.find("dshow") != std::string::npos,
			      "Windows 11: no second DirectShow entry next to the Media Foundation camera");
			MediaFoundation(feed2);
		} else {
			std::printf("SKIP Media Foundation camera: not made on this machine (Frame Server); DirectShow instead\n");
			Check(DShowListed(), "Windows 11 without the Media Foundation camera: the DirectShow camera instead");
		}
	} else {
		Check(kind == "dshow" && DShowListed(), "Windows 10: the DirectShow camera");
	}
	feed2.Finish();
	Check(RunSetup(L"uninstall") == 0 && Kind().empty() && !DShowListed(), "setup: uninstall removes everything");
	RunSetup(L"status");
}

int main()
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	std::printf("MyOBS virtual camera test\n");
	Frames();
	Shm();
	Registration();
	std::printf("%s: %d failure(s)\n", g_fail ? "FAILED" : "PASSED", g_fail);
	return g_fail;
}
