/* The Media Foundation media source of the Windows 11 virtual camera «MyOBS Camera».
 *
 * Windows' Frame Server (a service) loads this module and asks the class CLSID_MyobsVcamMF for an IMFActivate;
 * the source it makes has one video stream of NV12 frames read from MyOBS's shared memory (common/vcam-shm.*).
 * Applications - Media Foundation ones, browsers (Chrome, Edge), Store apps (Camera, WhatsApp) and, through
 * the Frame Server's DirectShow bridge, DirectShow ones - see it like a real camera.
 *
 * The object model follows Microsoft's virtual camera documentation and the VCamSample by Simon Mourier
 * (MIT licence, https://github.com/smourier/VCamSample): an activator, a source (IMFMediaSourceEx, IKsControl,
 * IMFSampleAllocatorControl, IMFGetService) and a stream (IMFMediaStream2, IKsControl), all IMFAttributes.
 * Written here in plain COM, CPU samples only (no Direct3D), with frames paced by the camera's own frame rate:
 * a request is answered at the next frame time, never in a burst. */
#include <initguid.h>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <mfvirtualcamera.h>
#include <ks.h>
#include <ksproxy.h>
#include <ksmedia.h>

#include "common/vcam-shm.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

extern volatile long g_vcamLocks;

namespace {

template<class T> void SafeRelease(T *&p)
{
	if (p) {
		p->Release();
		p = nullptr;
	}
}

/* IMFAttributes (and IMFActivate, which is one) handed to an inner attribute store */
template<class Base> class Attributes : public Base {
public:
	Attributes() { MFCreateAttributes(&attrs_, 4); }
	virtual ~Attributes() { SafeRelease(attrs_); }

	STDMETHODIMP GetItem(REFGUID k, PROPVARIANT *v) override { return attrs_->GetItem(k, v); }
	STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE *t) override { return attrs_->GetItemType(k, t); }
	STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL *r) override { return attrs_->CompareItem(k, v, r); }
	STDMETHODIMP Compare(IMFAttributes *o, MF_ATTRIBUTES_MATCH_TYPE m, BOOL *r) override { return attrs_->Compare(o, m, r); }
	STDMETHODIMP GetUINT32(REFGUID k, UINT32 *v) override { return attrs_->GetUINT32(k, v); }
	STDMETHODIMP GetUINT64(REFGUID k, UINT64 *v) override { return attrs_->GetUINT64(k, v); }
	STDMETHODIMP GetDouble(REFGUID k, double *v) override { return attrs_->GetDouble(k, v); }
	STDMETHODIMP GetGUID(REFGUID k, GUID *v) override { return attrs_->GetGUID(k, v); }
	STDMETHODIMP GetStringLength(REFGUID k, UINT32 *n) override { return attrs_->GetStringLength(k, n); }
	STDMETHODIMP GetString(REFGUID k, LPWSTR s, UINT32 c, UINT32 *n) override { return attrs_->GetString(k, s, c, n); }
	STDMETHODIMP GetAllocatedString(REFGUID k, LPWSTR *s, UINT32 *n) override { return attrs_->GetAllocatedString(k, s, n); }
	STDMETHODIMP GetBlobSize(REFGUID k, UINT32 *n) override { return attrs_->GetBlobSize(k, n); }
	STDMETHODIMP GetBlob(REFGUID k, UINT8 *b, UINT32 c, UINT32 *n) override { return attrs_->GetBlob(k, b, c, n); }
	STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8 **b, UINT32 *n) override { return attrs_->GetAllocatedBlob(k, b, n); }
	STDMETHODIMP GetUnknown(REFGUID k, REFIID i, LPVOID *p) override { return attrs_->GetUnknown(k, i, p); }
	STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return attrs_->SetItem(k, v); }
	STDMETHODIMP DeleteItem(REFGUID k) override { return attrs_->DeleteItem(k); }
	STDMETHODIMP DeleteAllItems() override { return attrs_->DeleteAllItems(); }
	STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return attrs_->SetUINT32(k, v); }
	STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return attrs_->SetUINT64(k, v); }
	STDMETHODIMP SetDouble(REFGUID k, double v) override { return attrs_->SetDouble(k, v); }
	STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return attrs_->SetGUID(k, v); }
	STDMETHODIMP SetString(REFGUID k, LPCWSTR v) override { return attrs_->SetString(k, v); }
	STDMETHODIMP SetBlob(REFGUID k, const UINT8 *b, UINT32 n) override { return attrs_->SetBlob(k, b, n); }
	STDMETHODIMP SetUnknown(REFGUID k, IUnknown *u) override { return attrs_->SetUnknown(k, u); }
	STDMETHODIMP LockStore() override { return attrs_->LockStore(); }
	STDMETHODIMP UnlockStore() override { return attrs_->UnlockStore(); }
	STDMETHODIMP GetCount(UINT32 *n) override { return attrs_->GetCount(n); }
	STDMETHODIMP GetItemByIndex(UINT32 i, GUID *k, PROPVARIANT *v) override { return attrs_->GetItemByIndex(i, k, v); }
	STDMETHODIMP CopyAllItems(IMFAttributes *d) override { return attrs_->CopyAllItems(d); }

protected:
	IMFAttributes *attrs_ = nullptr;
};

/* COM reference count and the module lock */
class RefCounted {
public:
	RefCounted() { InterlockedIncrement(&g_vcamLocks); }
	virtual ~RefCounted() { InterlockedDecrement(&g_vcamLocks); }

protected:
	ULONG Inc() { return (ULONG)InterlockedIncrement(&refs_); }
	ULONG Dec()
	{
		const LONG n = InterlockedDecrement(&refs_);
		if (!n)
			delete this;
		return (ULONG)n;
	}

private:
	volatile LONG refs_ = 1;
};

struct Format {
	UINT32 w, h, num, den;
};

std::vector<Format> Formats()
{
	std::vector<Format> list;
	myobs_vcam::Reader r;
	UINT32 w = 0, h = 0, n = 30, d = 1;
	const bool live = r.WriterFormat(w, h, n, d);
	if (live)
		list.push_back({w, h, n, d});
	const bool vertical = live && h > w;
	const Format land[] = {{1920, 1080, 30, 1}, {1280, 720, 30, 1}, {960, 540, 30, 1}, {640, 360, 30, 1}};
	const Format port[] = {{1080, 1920, 30, 1}, {720, 1280, 30, 1}};
	auto add = [&](const Format &f) {
		for (const Format &o : list)
			if (o.w == f.w && o.h == f.h && o.num == f.num && o.den == f.den)
				return;
		list.push_back(f);
	};
	if (vertical)
		for (const Format &f : port)
			add(f);
	for (const Format &f : land)
		add(f);
	if (!vertical)
		for (const Format &f : port)
			add(f);
	return list;
}

HRESULT MakeType(const Format &f, IMFMediaType **out)
{
	IMFMediaType *t = nullptr;
	HRESULT hr = MFCreateMediaType(&t);
	if (FAILED(hr))
		return hr;
	t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
	t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
	MFSetAttributeSize(t, MF_MT_FRAME_SIZE, f.w, f.h);
	t->SetUINT32(MF_MT_DEFAULT_STRIDE, f.w);
	t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
	t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
	t->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
	t->SetUINT32(MF_MT_SAMPLE_SIZE, f.w * f.h * 3 / 2);
	MFSetAttributeRatio(t, MF_MT_FRAME_RATE, f.num, f.den);
	MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
	t->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)std::min<double>(4.0e9, (double)f.w * f.h * 12.0 * f.num / f.den));
	t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
	t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
	t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
	t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
	*out = t;
	return S_OK;
}

class MediaSource;

class MediaStream : public Attributes<IMFAttributes>, public IMFMediaStream2, public IKsControl, public RefCounted {
public:
	HRESULT Init(IMFMediaSource *source)
	{
		source_ = source;
		source_->AddRef();
		SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
		SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0);
		SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
		SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);
		HRESULT hr = MFCreateEventQueue(&queue_);
		if (FAILED(hr))
			return hr;
		const std::vector<Format> formats = Formats();
		std::vector<IMFMediaType *> types;
		for (const Format &f : formats) {
			IMFMediaType *t = nullptr;
			if (SUCCEEDED(MakeType(f, &t)))
				types.push_back(t);
		}
		if (types.empty())
			return E_FAIL;
		hr = MFCreateStreamDescriptor(0, (DWORD)types.size(), types.data(), &desc_);
		if (SUCCEEDED(hr)) {
			IMFMediaTypeHandler *handler = nullptr;
			if (SUCCEEDED(desc_->GetMediaTypeHandler(&handler))) {
				handler->SetCurrentMediaType(types[0]);
				handler->Release();
			}
		}
		for (IMFMediaType *t : types)
			t->Release();
		worker_ = std::thread([this]() { Work(); });
		return hr;
	}

	/* IUnknown */
	STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
	{
		if (!ppv)
			return E_POINTER;
		*ppv = nullptr;
		if (riid == IID_IUnknown || riid == __uuidof(IMFMediaStream) || riid == __uuidof(IMFMediaStream2) ||
		    riid == __uuidof(IMFMediaEventGenerator))
			*ppv = static_cast<IMFMediaStream2 *>(this);
		else if (riid == __uuidof(IMFAttributes))
			*ppv = static_cast<IMFAttributes *>(this);
		else if (riid == __uuidof(IKsControl))
			*ppv = static_cast<IKsControl *>(this);
		else
			return E_NOINTERFACE;
		AddRef();
		return S_OK;
	}
	STDMETHODIMP_(ULONG) AddRef() override { return Inc(); }
	STDMETHODIMP_(ULONG) Release() override { return Dec(); }

	/* IMFMediaEventGenerator */
	STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *state) override
	{
		std::lock_guard<std::mutex> lock(m_);
		return queue_ ? queue_->BeginGetEvent(cb, state) : MF_E_SHUTDOWN;
	}
	STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **e) override
	{
		std::lock_guard<std::mutex> lock(m_);
		return queue_ ? queue_->EndGetEvent(r, e) : MF_E_SHUTDOWN;
	}
	STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **e) override
	{
		IMFMediaEventQueue *q = nullptr;
		{
			std::lock_guard<std::mutex> lock(m_);
			q = queue_;
			if (q)
				q->AddRef();
		}
		if (!q)
			return MF_E_SHUTDOWN;
		const HRESULT hr = q->GetEvent(flags, e); /* may block: not under the lock */
		q->Release();
		return hr;
	}
	STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT s, const PROPVARIANT *v) override
	{
		std::lock_guard<std::mutex> lock(m_);
		return queue_ ? queue_->QueueEventParamVar(t, g, s, v) : MF_E_SHUTDOWN;
	}

	/* IMFMediaStream */
	STDMETHODIMP GetMediaSource(IMFMediaSource **s) override
	{
		if (!s)
			return E_POINTER;
		std::lock_guard<std::mutex> lock(m_);
		if (!source_)
			return MF_E_SHUTDOWN;
		*s = source_;
		source_->AddRef();
		return S_OK;
	}
	STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor **d) override
	{
		if (!d)
			return E_POINTER;
		std::lock_guard<std::mutex> lock(m_);
		if (!desc_)
			return MF_E_SHUTDOWN;
		*d = desc_;
		desc_->AddRef();
		return S_OK;
	}
	STDMETHODIMP RequestSample(IUnknown *token) override
	{
		std::lock_guard<std::mutex> lock(m_);
		if (!queue_)
			return MF_E_SHUTDOWN;
		if (state_ != MF_STREAM_STATE_RUNNING)
			return MF_E_INVALIDREQUEST;
		if (token)
			token->AddRef();
		tokens_.push_back(token);
		cv_.notify_all();
		return S_OK;
	}

	/* IMFMediaStream2 */
	STDMETHODIMP SetStreamState(MF_STREAM_STATE value) override
	{
		if (value == state_)
			return S_OK;
		switch (value) {
		case MF_STREAM_STATE_PAUSED:
			if (state_ != MF_STREAM_STATE_RUNNING)
				return MF_E_INVALID_STATE_TRANSITION;
			state_ = value;
			return S_OK;
		case MF_STREAM_STATE_RUNNING:
			return Start(nullptr);
		case MF_STREAM_STATE_STOPPED:
			return Stop();
		default:
			return MF_E_INVALID_STATE_TRANSITION;
		}
	}
	STDMETHODIMP GetStreamState(MF_STREAM_STATE *value) override
	{
		if (!value)
			return E_POINTER;
		*value = state_;
		return S_OK;
	}

	/* IKsControl: no camera controls */
	STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG *) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
	STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG *) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
	STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG *) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }

	/* the source's calls */
	HRESULT SetAllocator(IUnknown *a)
	{
		std::lock_guard<std::mutex> lock(m_);
		SafeRelease(allocator_);
		return a ? a->QueryInterface(__uuidof(IMFVideoSampleAllocatorEx), (void **)&allocator_) : E_POINTER;
	}

	HRESULT Start(IMFMediaType *type)
	{
		std::lock_guard<std::mutex> lock(m_);
		if (!queue_)
			return MF_E_SHUTDOWN;
		IMFMediaType *t = type;
		if (t)
			t->AddRef();
		else if (desc_) {
			IMFMediaTypeHandler *handler = nullptr;
			if (SUCCEEDED(desc_->GetMediaTypeHandler(&handler))) {
				handler->GetCurrentMediaType(&t);
				handler->Release();
			}
		}
		if (t) {
			UINT32 w = 0, h = 0, n = 0, d = 0;
			MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
			MFGetAttributeRatio(t, MF_MT_FRAME_RATE, &n, &d);
			if (w >= 2 && h >= 2) {
				w_ = w & ~1u;
				h_ = h & ~1u;
			}
			interval_ = (n && d) ? (LONGLONG)(10000000.0 * d / n + 0.5) : 333333;
			if (allocator_) {
				allocator_->UninitializeSampleAllocator();
				allocator_->InitializeSampleAllocator(10, t);
			}
			t->Release();
		}
		next_ = 0;
		state_ = MF_STREAM_STATE_RUNNING;
		return queue_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, nullptr);
	}

	HRESULT Stop()
	{
		std::lock_guard<std::mutex> lock(m_);
		if (!queue_)
			return MF_E_SHUTDOWN;
		DropTokens();
		if (allocator_)
			allocator_->UninitializeSampleAllocator();
		state_ = MF_STREAM_STATE_STOPPED;
		reader_.Close();
		return queue_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
	}

	void Shutdown()
	{
		{
			std::lock_guard<std::mutex> lock(m_);
			quit_ = true;
			cv_.notify_all();
		}
		if (worker_.joinable())
			worker_.join();
		std::lock_guard<std::mutex> lock(m_);
		DropTokens();
		if (queue_)
			queue_->Shutdown();
		SafeRelease(queue_);
		SafeRelease(desc_);
		SafeRelease(allocator_);
		SafeRelease(source_);
		reader_.Close();
	}

	MF_STREAM_STATE State() const { return state_; }

private:
	~MediaStream() override
	{
		quit_ = true;
		cv_.notify_all();
		if (worker_.joinable())
			worker_.join();
		DropTokens();
		SafeRelease(queue_);
		SafeRelease(desc_);
		SafeRelease(allocator_);
		SafeRelease(source_);
	}

	void DropTokens()
	{
		for (IUnknown *t : tokens_)
			if (t)
				t->Release();
		tokens_.clear();
	}

	static LONGLONG Now100ns()
	{
		return (LONGLONG)(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 100);
	}

	/* answers each request at the camera's next frame time */
	void Work()
	{
		std::unique_lock<std::mutex> lock(m_);
		while (!quit_) {
			cv_.wait(lock, [this]() { return quit_ || (!tokens_.empty() && state_ == MF_STREAM_STATE_RUNNING); });
			if (quit_)
				break;
			const LONGLONG now = Now100ns();
			if (next_ && now < next_) {
				cv_.wait_for(lock, std::chrono::microseconds((next_ - now) / 10));
				continue; /* re-check: stopped, shut down, or now due */
			}
			IUnknown *token = tokens_.front();
			tokens_.pop_front();
			Deliver(token);
			if (token)
				token->Release();
			next_ = (next_ && now - next_ < 2 * interval_) ? next_ + interval_ : now + interval_;
		}
	}

	void Deliver(IUnknown *token)
	{
		if (!queue_)
			return;
		const UINT32 w = w_, h = h_;
		IMFSample *sample = nullptr;
		HRESULT hr = allocator_ ? allocator_->AllocateSample(&sample) : E_FAIL;
		if (FAILED(hr)) { /* no allocator from the Frame Server: our own memory sample */
			IMFMediaBuffer *b = nullptr;
			if (FAILED(MFCreateSample(&sample)) || FAILED(MFCreateMemoryBuffer(w * h * 3 / 2, &b))) {
				SafeRelease(sample);
				SafeRelease(b);
				return;
			}
			sample->AddBuffer(b);
			b->Release();
		}
		IMFMediaBuffer *buf = nullptr;
		if (SUCCEEDED(sample->GetBufferByIndex(0, &buf))) {
			IMF2DBuffer2 *b2 = nullptr;
			BYTE *scan0 = nullptr, *start = nullptr;
			LONG pitch = 0;
			DWORD len = 0;
			if (SUCCEEDED(buf->QueryInterface(__uuidof(IMF2DBuffer2), (void **)&b2)) &&
			    SUCCEEDED(b2->Lock2DSize(MF2DBuffer_LockFlags_Write, &scan0, &pitch, &start, &len))) {
				if (pitch > 0 && (DWORD)pitch >= w && len >= (DWORD)pitch * h * 3 / 2) {
					myobs_vcam::OutPlane o;
					o.y = scan0;
					o.uv = scan0 + (size_t)pitch * h;
					o.pitchY = o.pitchUV = (uint32_t)pitch;
					o.width = w;
					o.height = h;
					reader_.Fill(o);
				}
				b2->Unlock2D();
			} else {
				BYTE *p = nullptr;
				DWORD max = 0, cur = 0;
				if (SUCCEEDED(buf->Lock(&p, &max, &cur))) {
					if (max >= w * h * 3 / 2)
						reader_.Fill(myobs_vcam::Nv12Out(p, w, h));
					buf->Unlock();
				}
			}
			SafeRelease(b2);
			buf->SetCurrentLength(w * h * 3 / 2);
			buf->Release();
		}
		sample->SetSampleTime(MFGetSystemTime());
		sample->SetSampleDuration(interval_);
		if (token)
			sample->SetUnknown(MFSampleExtension_Token, token);
		queue_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample);
		sample->Release();
	}

	std::mutex m_;
	std::condition_variable cv_;
	std::thread worker_;
	bool quit_ = false;
	std::deque<IUnknown *> tokens_;
	IMFMediaEventQueue *queue_ = nullptr;
	IMFStreamDescriptor *desc_ = nullptr;
	IMFMediaSource *source_ = nullptr;
	IMFVideoSampleAllocatorEx *allocator_ = nullptr;
	volatile MF_STREAM_STATE state_ = MF_STREAM_STATE_STOPPED;
	UINT32 w_ = 1920, h_ = 1080;
	LONGLONG interval_ = 333333, next_ = 0;
	myobs_vcam::Reader reader_;
};

using CreateProfileFn = HRESULT(WINAPI *)(REFGUID, UINT32, LPCWSTR, IMFSensorProfile **);
using CreateCollectionFn = HRESULT(WINAPI *)(IMFSensorProfileCollection **);

class MediaSource : public Attributes<IMFAttributes>,
		    public IMFMediaSourceEx,
		    public IMFGetService,
		    public IKsControl,
		    public IMFSampleAllocatorControl,
		    public RefCounted {
public:
	HRESULT Init(IMFAttributes *from)
	{
		if (from)
			from->CopyAllItems(static_cast<IMFAttributes *>(this));
		/* sensor profiles (Windows 11): as Microsoft's sample does; not needed to work, so failures are ignored */
		if (HMODULE m = LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
			auto mkProfile = (CreateProfileFn)GetProcAddress(m, "MFCreateSensorProfile");
			auto mkCollection = (CreateCollectionFn)GetProcAddress(m, "MFCreateSensorProfileCollection");
			IMFSensorProfileCollection *collection = nullptr;
			if (mkProfile && mkCollection && SUCCEEDED(mkCollection(&collection))) {
				IMFSensorProfile *p = nullptr;
				if (SUCCEEDED(mkProfile(KSCAMERAPROFILE_Legacy, 0, nullptr, &p))) {
					p->AddProfileFilter(0, L"((RES==;FRT<=30,1;SUT==))");
					collection->AddProfile(p);
					p->Release();
				}
				p = nullptr;
				if (SUCCEEDED(mkProfile(KSCAMERAPROFILE_HighFrameRate, 0, nullptr, &p))) {
					p->AddProfileFilter(0, L"((RES==;FRT>=60,1;SUT==))");
					collection->AddProfile(p);
					p->Release();
				}
				SetUnknown(MF_DEVICEMFT_SENSORPROFILE_COLLECTION, collection);
				collection->Release();
			}
			/* the module stays loaded with this one */
		}
		stream_ = new MediaStream();
		HRESULT hr = stream_->Init(static_cast<IMFMediaSourceEx *>(this));
		if (FAILED(hr))
			return hr;
		IMFStreamDescriptor *sd = nullptr;
		hr = stream_->GetStreamDescriptor(&sd);
		if (FAILED(hr))
			return hr;
		hr = MFCreatePresentationDescriptor(1, &sd, &pd_);
		sd->Release();
		if (FAILED(hr))
			return hr;
		return MFCreateEventQueue(&queue_);
	}

	/* IUnknown */
	STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
	{
		if (!ppv)
			return E_POINTER;
		*ppv = nullptr;
		if (riid == IID_IUnknown || riid == __uuidof(IMFMediaSource) || riid == __uuidof(IMFMediaSourceEx) ||
		    riid == __uuidof(IMFMediaEventGenerator))
			*ppv = static_cast<IMFMediaSourceEx *>(this);
		else if (riid == __uuidof(IMFAttributes))
			*ppv = static_cast<IMFAttributes *>(this);
		else if (riid == __uuidof(IMFGetService))
			*ppv = static_cast<IMFGetService *>(this);
		else if (riid == __uuidof(IKsControl))
			*ppv = static_cast<IKsControl *>(this);
		else if (riid == __uuidof(IMFSampleAllocatorControl))
			*ppv = static_cast<IMFSampleAllocatorControl *>(this);
		else
			return E_NOINTERFACE;
		AddRef();
		return S_OK;
	}
	STDMETHODIMP_(ULONG) AddRef() override { return Inc(); }
	STDMETHODIMP_(ULONG) Release() override { return Dec(); }

	/* IMFMediaEventGenerator */
	STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *state) override
	{
		std::lock_guard<std::mutex> lock(m_);
		return queue_ ? queue_->BeginGetEvent(cb, state) : MF_E_SHUTDOWN;
	}
	STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **e) override
	{
		std::lock_guard<std::mutex> lock(m_);
		return queue_ ? queue_->EndGetEvent(r, e) : MF_E_SHUTDOWN;
	}
	STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **e) override
	{
		IMFMediaEventQueue *q = nullptr;
		{
			std::lock_guard<std::mutex> lock(m_);
			q = queue_;
			if (q)
				q->AddRef();
		}
		if (!q)
			return MF_E_SHUTDOWN;
		const HRESULT hr = q->GetEvent(flags, e);
		q->Release();
		return hr;
	}
	STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT s, const PROPVARIANT *v) override
	{
		std::lock_guard<std::mutex> lock(m_);
		return queue_ ? queue_->QueueEventParamVar(t, g, s, v) : MF_E_SHUTDOWN;
	}

	/* IMFMediaSource */
	STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor **pd) override
	{
		if (!pd)
			return E_POINTER;
		std::lock_guard<std::mutex> lock(m_);
		return pd_ ? pd_->Clone(pd) : MF_E_SHUTDOWN;
	}
	STDMETHODIMP GetCharacteristics(DWORD *c) override
	{
		if (!c)
			return E_POINTER;
		*c = MFMEDIASOURCE_IS_LIVE;
		return S_OK;
	}
	STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }
	STDMETHODIMP Shutdown() override
	{
		std::lock_guard<std::mutex> lock(m_);
		if (!queue_)
			return MF_E_SHUTDOWN;
		queue_->Shutdown();
		SafeRelease(queue_);
		if (stream_) {
			stream_->Shutdown();
			stream_->Release();
			stream_ = nullptr;
		}
		SafeRelease(pd_);
		return S_OK;
	}
	STDMETHODIMP Start(IMFPresentationDescriptor *pd, const GUID *timeFormat, const PROPVARIANT *) override
	{
		if (!pd)
			return E_POINTER;
		if (timeFormat && *timeFormat != GUID_NULL)
			return MF_E_UNSUPPORTED_TIME_FORMAT;
		std::lock_guard<std::mutex> lock(m_);
		if (!queue_ || !pd_ || !stream_)
			return MF_E_SHUTDOWN;
		DWORD count = 0;
		HRESULT hr = pd->GetStreamDescriptorCount(&count);
		if (FAILED(hr))
			return hr;
		for (DWORD i = 0; i < count; i++) {
			BOOL selected = FALSE;
			IMFStreamDescriptor *sd = nullptr;
			if (FAILED(pd->GetStreamDescriptorByIndex(i, &selected, &sd)))
				continue;
			DWORD id = 1;
			sd->GetStreamIdentifier(&id);
			if (id == 0) {
				const bool wasRunning = stream_->State() != MF_STREAM_STATE_STOPPED;
				if (selected) {
					pd_->SelectStream(0);
					queue_->QueueEventParamUnk(wasRunning ? MEUpdatedStream : MENewStream, GUID_NULL, S_OK,
								   static_cast<IMFMediaStream2 *>(stream_));
					IMFMediaTypeHandler *handler = nullptr;
					IMFMediaType *type = nullptr;
					if (SUCCEEDED(sd->GetMediaTypeHandler(&handler))) {
						handler->GetCurrentMediaType(&type);
						handler->Release();
					}
					hr = stream_->Start(type);
					SafeRelease(type);
				} else {
					pd_->DeselectStream(0);
					if (wasRunning)
						stream_->Stop();
				}
			}
			sd->Release();
		}
		PROPVARIANT t;
		PropVariantInit(&t);
		t.vt = VT_I8;
		t.hVal.QuadPart = MFGetSystemTime();
		queue_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &t);
		return S_OK;
	}
	STDMETHODIMP Stop() override
	{
		std::lock_guard<std::mutex> lock(m_);
		if (!queue_ || !pd_ || !stream_)
			return MF_E_SHUTDOWN;
		if (stream_->State() != MF_STREAM_STATE_STOPPED)
			stream_->Stop();
		pd_->DeselectStream(0);
		PROPVARIANT t;
		PropVariantInit(&t);
		t.vt = VT_I8;
		t.hVal.QuadPart = MFGetSystemTime();
		return queue_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, &t);
	}

	/* IMFMediaSourceEx */
	STDMETHODIMP GetSourceAttributes(IMFAttributes **a) override { return QueryInterface(__uuidof(IMFAttributes), (void **)a); }
	STDMETHODIMP GetStreamAttributes(DWORD id, IMFAttributes **a) override
	{
		if (!a)
			return E_POINTER;
		*a = nullptr;
		std::lock_guard<std::mutex> lock(m_);
		if (id != 0 || !stream_)
			return E_INVALIDARG;
		*a = static_cast<IMFAttributes *>(stream_);
		(*a)->AddRef();
		return S_OK;
	}
	STDMETHODIMP SetD3DManager(IUnknown *) override { return S_OK; /* CPU samples only */ }

	/* IMFGetService */
	STDMETHODIMP GetService(REFGUID, REFIID, LPVOID *p) override
	{
		if (p)
			*p = nullptr;
		return MF_E_UNSUPPORTED_SERVICE;
	}

	/* IMFSampleAllocatorControl */
	STDMETHODIMP SetDefaultAllocator(DWORD id, IUnknown *a) override
	{
		std::lock_guard<std::mutex> lock(m_);
		if (id != 0 || !stream_)
			return E_INVALIDARG;
		return stream_->SetAllocator(a);
	}
	STDMETHODIMP GetAllocatorUsage(DWORD id, DWORD *in, MFSampleAllocatorUsage *usage) override
	{
		if (!in || !usage)
			return E_POINTER;
		if (id != 0)
			return E_INVALIDARG;
		*in = id;
		*usage = MFSampleAllocatorUsage_UsesProvidedAllocator;
		return S_OK;
	}

	/* IKsControl: no camera controls */
	STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG *) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
	STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG *) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
	STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG *) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }

private:
	~MediaSource() override
	{
		if (stream_) {
			stream_->Shutdown();
			stream_->Release();
		}
		SafeRelease(queue_);
		SafeRelease(pd_);
	}

	std::mutex m_;
	MediaStream *stream_ = nullptr;
	IMFMediaEventQueue *queue_ = nullptr;
	IMFPresentationDescriptor *pd_ = nullptr;
};

class Activator : public Attributes<IMFActivate>, public RefCounted {
public:
	Activator()
	{
		started_ = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
		SetUINT32(MF_VIRTUALCAMERA_PROVIDE_ASSOCIATED_CAMERA_SOURCES, 1);
		SetGUID(MFT_TRANSFORM_CLSID_Attribute, CLSID_MyobsVcamMF);
	}

	STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
	{
		if (!ppv)
			return E_POINTER;
		*ppv = nullptr;
		if (riid == IID_IUnknown || riid == __uuidof(IMFActivate) || riid == __uuidof(IMFAttributes))
			*ppv = static_cast<IMFActivate *>(this);
		else
			return E_NOINTERFACE;
		AddRef();
		return S_OK;
	}
	STDMETHODIMP_(ULONG) AddRef() override { return Inc(); }
	STDMETHODIMP_(ULONG) Release() override { return Dec(); }

	STDMETHODIMP ActivateObject(REFIID riid, void **ppv) override
	{
		if (!ppv)
			return E_POINTER;
		*ppv = nullptr;
		std::lock_guard<std::mutex> lock(m_);
		if (!source_) {
			source_ = new MediaSource();
			const HRESULT hr = source_->Init(static_cast<IMFAttributes *>(this));
			if (FAILED(hr)) {
				source_->Release();
				source_ = nullptr;
				return hr;
			}
		}
		return source_->QueryInterface(riid, ppv);
	}
	STDMETHODIMP ShutdownObject() override { return S_OK; }
	STDMETHODIMP DetachObject() override
	{
		std::lock_guard<std::mutex> lock(m_);
		if (source_) {
			source_->Release();
			source_ = nullptr;
		}
		return S_OK;
	}

private:
	~Activator() override
	{
		if (source_)
			source_->Release();
		if (started_)
			MFShutdown();
	}

	std::mutex m_;
	MediaSource *source_ = nullptr;
	bool started_ = false;
};

} // namespace

HRESULT CreateMfActivator(REFIID riid, void **ppv)
{
	Activator *a = new Activator();
	const HRESULT hr = a->QueryInterface(riid, ppv);
	a->Release();
	return hr;
}
