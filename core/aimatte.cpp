// MyOBS «AI: человек» key - see aimatte.hpp.
#include "aimatte.hpp"
#include "aiort.hpp"

#include <obs.h>
#include <util/platform.h>
#include <util/threading.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

#if MYOBS_HAVE_ORT
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace myobs {

AiSize AiSizeFor(AiQuality q, uint32_t cx, uint32_t cy)
{
	/* the long side fed to the network, and its inner ratio: RVM's own advice is an inner picture of
	 * about 256-512 px for a person filling the frame; we give it more for finer edges */
	uint32_t longSide;
	float ratio;
	switch (q) {
	case AiQuality::Fast:
		longSide = 960;
		ratio = 0.5f; /* inner 480 px */
		break;
	case AiQuality::Max:
		longSide = 1920;
		ratio = 0.6f; /* inner 1152 px */
		break;
	default:
		longSide = 1920;
		ratio = 0.4f; /* inner 768 px */
		break;
	}
	if (!cx || !cy) {
		cx = 1920;
		cy = 1080;
	}
	const double k = std::min(1.0, (double)longSide / std::max(cx, cy));
	/* even sizes (the network halves the picture several times) */
	uint32_t w = std::max<uint32_t>(64, (uint32_t)std::lround(cx * k / 16.0) * 16);
	uint32_t h = std::max<uint32_t>(64, (uint32_t)std::lround(cy * k / 16.0) * 16);
	return {w, h, ratio};
}

const char *AiQualityName(AiQuality q)
{
	switch (q) {
	case AiQuality::Fast:
		return "Fast (960 px)";
	case AiQuality::Max:
		return "Maximum (1920 px, finest edges)";
	default:
		return "Accurate (1920 px)";
	}
}

std::string AiDir()
{
	if (const char *e = std::getenv("MYOBS_AI_DIR"); e && *e)
		return e;
	char *exe = os_get_executable_path_ptr("");
	std::string d = exe ? exe : "";
	bfree(exe);
	if (!d.empty() && d.back() != '/' && d.back() != '\\')
		d += '/';
	return d + "ai/";
}

#if MYOBS_HAVE_ORT

namespace {

using AppendDml = OrtStatus *(ORT_API_CALL *)(OrtSessionOptions *, int);

struct Runtime {
	std::mutex m;
	bool tried = false, ok = false;
	std::string why;
	HMODULE dll = nullptr;
	AppendDml appendDml = nullptr;
	std::unique_ptr<Ort::Env> env;
};
Runtime &Rt()
{
	static Runtime r;
	return r;
}

std::wstring Wide(const std::string &s)
{
	if (s.empty())
		return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w((size_t)n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
	return w;
}

bool LoadRuntime(std::string *why)
{
	Runtime &r = Rt();
	std::lock_guard<std::mutex> lock(r.m);
	if (!r.tried) {
		r.tried = true;
		const std::string dir = AiDir();
		/* its own folder first: DirectML.dll next to it, never an older onnxruntime.dll of Windows */
		r.dll = LoadLibraryExW(Wide(dir + "onnxruntime.dll").c_str(), nullptr,
				       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
		if (!r.dll) {
			r.why = "onnxruntime.dll is not in " + dir;
		} else {
			using GetBase = const OrtApiBase *(ORT_API_CALL *)();
			auto base = reinterpret_cast<GetBase>(GetProcAddress(r.dll, "OrtGetApiBase"));
			const OrtApi *api = base ? base()->GetApi(ORT_API_VERSION) : nullptr;
			if (!api) {
				r.why = std::string("onnxruntime.dll in ") + dir + " is older than this build (API " + std::to_string(ORT_API_VERSION) + ")";
			} else {
				Ort::InitApi(api);
				r.appendDml = reinterpret_cast<AppendDml>(GetProcAddress(r.dll, "OrtSessionOptionsAppendExecutionProvider_DML"));
				try {
					r.env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "myobs-ai");
					r.ok = true;
					blog(LOG_INFO, "[MyOBS AI] ONNX Runtime %s from %s, DirectML %s", base()->GetVersionString(), dir.c_str(),
					     r.appendDml ? "available" : "not in this build");
				} catch (const std::exception &e) {
					r.why = e.what();
				}
			}
		}
		if (!r.ok)
			blog(LOG_WARNING, "[MyOBS AI] not available: %s", r.why.c_str());
	}
	if (why)
		*why = r.why;
	return r.ok;
}

} // namespace

namespace aiort {

bool Load(std::string *why)
{
	return LoadRuntime(why);
}

std::unique_ptr<Ort::Session> Open(const std::string &file, bool allowGpu, bool &gpu, std::string &why)
{
	gpu = false;
	std::unique_ptr<Ort::Session> session;
	if (!LoadRuntime(&why))
		return session;
	Runtime &r = Rt();
	const std::string model = AiDir() + file;
	auto open = [&](bool dml) -> bool {
		try {
			Ort::SessionOptions o;
			o.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
			/* the pool's threads sleep between runs: by default they spin a while after each run, and a network
			 * run every frame (or a network loaded and waiting) keeps processor cores busy for nothing */
			o.AddConfigEntry("session.intra_op.allow_spinning", "0");
			o.AddConfigEntry("session.inter_op.allow_spinning", "0");
			if (dml) {
				/* DirectML wants these two (its own memory planning, one stream) */
				o.DisableMemPattern();
				o.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
				Ort::ThrowOnError(r.appendDml(o, 0));
			} else {
				o.SetIntraOpNumThreads(std::max(1u, std::thread::hardware_concurrency() / 2));
			}
			session = std::make_unique<Ort::Session>(*r.env, Wide(model).c_str(), o);
			return true;
		} catch (const std::exception &e) {
			why = std::string(dml ? "DirectML: " : "CPU: ") + e.what();
			blog(LOG_WARNING, "[MyOBS AI] %s: %s", file.c_str(), why.c_str());
			session.reset();
			return false;
		}
	};
	const char *noGpu = std::getenv("MYOBS_AI_CPU");
	gpu = allowGpu && r.appendDml && !(noGpu && *noGpu) && open(true);
	if (!gpu)
		open(false);
	return session;
}

} // namespace aiort

bool AiAvailable(std::string *why)
{
	return LoadRuntime(why);
}

bool AiRuntime(void **ortEnv, void **appendDml, std::string *why)
{
	if (!LoadRuntime(why))
		return false;
	*ortEnv = Rt().env.get();
	*appendDml = reinterpret_cast<void *>(Rt().appendDml);
	return true;
}

struct AiMatter::Impl {
	std::mutex m;
	std::condition_variable cv;
	bool quit = false;
	/* the frame waiting */
	bool pending = false;
	uint64_t inFrame = 0;
	std::vector<uint8_t> in;
	uint32_t inW = 0, inH = 0;
	float inRatio = 0.4f;
	bool reset = false;
	/* the newest alpha */
	uint64_t outFrame = 0;
	bool haveOut = false;
	std::vector<uint8_t> out;
	uint32_t outW = 0, outH = 0;
	uint64_t lastDone = 0;
	AiStatus status;
	std::thread worker;

	void Run();
};

AiMatter::AiMatter() : d_(std::make_unique<Impl>())
{
	d_->worker = std::thread([this]() { d_->Run(); });
}

AiMatter::~AiMatter()
{
	{
		std::lock_guard<std::mutex> lock(d_->m);
		d_->quit = true;
	}
	d_->cv.notify_all();
	if (d_->worker.joinable())
		d_->worker.join();
}

void AiMatter::Push(uint64_t frame, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, float ratio)
{
	std::lock_guard<std::mutex> lock(d_->m);
	if (d_->pending)
		d_->status.dropped++;
	d_->in.resize((size_t)w * h * 4);
	for (uint32_t y = 0; y < h; y++)
		std::memcpy(&d_->in[(size_t)y * w * 4], rgba + (size_t)y * stride, (size_t)w * 4);
	d_->inW = w;
	d_->inH = h;
	d_->inFrame = frame;
	d_->inRatio = ratio;
	d_->pending = true;
	d_->cv.notify_all();
}

bool AiMatter::Take(uint64_t afterFrame, uint64_t &frame, std::vector<uint8_t> &alpha, uint32_t &w, uint32_t &h)
{
	std::lock_guard<std::mutex> lock(d_->m);
	if (!d_->haveOut || d_->outFrame <= afterFrame)
		return false;
	frame = d_->outFrame;
	alpha = d_->out;
	w = d_->outW;
	h = d_->outH;
	return true;
}

void AiMatter::Reset()
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->reset = true;
}

AiStatus AiMatter::Status()
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->status;
}

bool AiMatter::WaitIdle(int ms)
{
	std::unique_lock<std::mutex> lock(d_->m);
	return d_->cv.wait_for(lock, std::chrono::milliseconds(ms), [this]() { return !d_->pending && d_->lastDone >= d_->inFrame; });
}

void AiMatter::Impl::Run()
{
	os_set_thread_name("myobs-ai-matte");
	std::string why;
	std::unique_ptr<Ort::Session> session;
	bool gpu = false;
	session = aiort::Open("rvm_mobilenetv3_fp32.onnx", true, gpu, why);
	{
		std::lock_guard<std::mutex> lock(m);
		status.ready = session != nullptr;
		status.gpu = gpu;
		status.device = session ? (gpu ? "DirectML" : "CPU") : "";
		status.error = session ? std::string() : why;
		if (session)
			blog(LOG_INFO, "[MyOBS AI] the person-cutting network runs on %s", gpu ? "the video card (DirectML)" : "the processor");
	}
	/* the network's memory between frames (RVM r1..r4): a 1x1x1x1 zero to start */
	std::vector<Ort::Value> rec;
	auto zeroState = [&]() {
		rec.clear();
		static float zero = 0.0f;
		Ort::MemoryInfo mi = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
		const int64_t shape[4] = {1, 1, 1, 1};
		for (int i = 0; i < 4; i++)
			rec.push_back(Ort::Value::CreateTensor<float>(mi, &zero, 1, shape, 4));
	};
	zeroState();
	std::vector<float> src;
	std::vector<uint8_t> frameIn;
	double avgMs = 0.0;
	uint64_t made = 0, madeStart = os_gettime_ns();
	uint32_t lastW = 0, lastH = 0;
	for (;;) {
		uint64_t frame;
		uint32_t w, h;
		float ratio;
		bool doReset;
		{
			std::unique_lock<std::mutex> lock(m);
			cv.wait(lock, [this]() { return quit || pending; });
			if (quit)
				return;
			frameIn.swap(in);
			frame = inFrame;
			w = inW;
			h = inH;
			ratio = inRatio;
			doReset = reset;
			reset = false;
			pending = false;
		}
		if (!session) {
			std::lock_guard<std::mutex> lock(m);
			lastDone = frame;
			cv.notify_all();
			continue;
		}
		if (doReset || w != lastW || h != lastH)
			zeroState();
		lastW = w;
		lastH = h;
		/* RGBA 8-bit rows -> RGB planes 0..1 */
		const size_t n = (size_t)w * h;
		src.resize(n * 3);
		for (size_t i = 0; i < n; i++) {
			src[i] = frameIn[i * 4 + 0] * (1.0f / 255.0f);
			src[n + i] = frameIn[i * 4 + 1] * (1.0f / 255.0f);
			src[2 * n + i] = frameIn[i * 4 + 2] * (1.0f / 255.0f);
		}
		const uint64_t t0 = os_gettime_ns();
		try {
			Ort::MemoryInfo mi = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
			const int64_t shape[4] = {1, 3, (int64_t)h, (int64_t)w};
			const int64_t rshape[1] = {1};
			float r = ratio;
			std::vector<Ort::Value> inputs;
			inputs.push_back(Ort::Value::CreateTensor<float>(mi, src.data(), src.size(), shape, 4));
			for (Ort::Value &v : rec)
				inputs.push_back(std::move(v));
			inputs.push_back(Ort::Value::CreateTensor<float>(mi, &r, 1, rshape, 1));
			static const char *inNames[] = {"src", "r1i", "r2i", "r3i", "r4i", "downsample_ratio"};
			static const char *outNames[] = {"pha", "r1o", "r2o", "r3o", "r4o"};
			std::vector<Ort::Value> outs = session->Run(Ort::RunOptions{nullptr}, inNames, inputs.data(), inputs.size(), outNames, 5);
			rec.clear();
			for (int i = 1; i < 5; i++)
				rec.push_back(std::move(outs[(size_t)i]));
			const float *pha = outs[0].GetTensorData<float>();
			std::vector<uint8_t> a(n);
			for (size_t i = 0; i < n; i++)
				a[i] = (uint8_t)std::lround(std::clamp(pha[i], 0.0f, 1.0f) * 255.0f);
			const double ms = (os_gettime_ns() - t0) / 1e6;
			avgMs = made ? avgMs * 0.9 + ms * 0.1 : ms;
			made++;
			std::lock_guard<std::mutex> lock(m);
			out.swap(a);
			outW = w;
			outH = h;
			outFrame = frame;
			haveOut = true;
			lastDone = frame;
			status.ms = avgMs;
			const uint64_t now = os_gettime_ns();
			if (now - madeStart >= 1000000000ULL) {
				status.fps = made * 1e9 / (double)(now - madeStart);
				made = 0;
				madeStart = now;
			}
			cv.notify_all();
		} catch (const std::exception &e) {
			std::lock_guard<std::mutex> lock(m);
			status.error = e.what();
			lastDone = frame;
			zeroState();
			cv.notify_all();
		}
	}
}

#else /* no ONNX Runtime in this build */

bool AiAvailable(std::string *why)
{
	if (why)
		*why = "this build has no ONNX Runtime";
	return false;
}

bool AiRuntime(void **, void **, std::string *why)
{
	return AiAvailable(why);
}

struct AiMatter::Impl {
	uint64_t last = 0;
};
AiMatter::AiMatter() : d_(std::make_unique<Impl>()) {}
AiMatter::~AiMatter() = default;
void AiMatter::Push(uint64_t frame, const uint8_t *, uint32_t, uint32_t, uint32_t, float)
{
	d_->last = frame;
}
bool AiMatter::Take(uint64_t, uint64_t &, std::vector<uint8_t> &, uint32_t &, uint32_t &)
{
	return false;
}
void AiMatter::Reset() {}
AiStatus AiMatter::Status()
{
	AiStatus s;
	s.error = "this build has no ONNX Runtime";
	return s;
}
bool AiMatter::WaitIdle(int)
{
	return true;
}

#endif

} // namespace myobs
