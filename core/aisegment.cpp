// MyOBS «Метки ИИ» - see aisegment.hpp.
#include "aisegment.hpp"
#include "aiort.hpp"

#include <obs.h>
#include <util/platform.h>
#include <util/threading.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

namespace myobs {

void SegMaskFromLogits(const float *logits, uint32_t lw, uint32_t lh, uint32_t w, uint32_t h, std::vector<uint8_t> &out)
{
	out.assign((size_t)w * h, 0);
	if (!logits || !lw || !lh || !w || !h)
		return;
	const float sx = (float)lw / w, sy = (float)lh / h;
	/* the edge: logit 0 is the border, ±1 around it (about a pixel of the upscaled mask) the soft part */
	const float k = 0.5f;
	for (uint32_t y = 0; y < h; y++) {
		const float fy = std::clamp((y + 0.5f) * sy - 0.5f, 0.0f, (float)(lh - 1));
		const uint32_t y0 = (uint32_t)fy, y1 = std::min(y0 + 1, lh - 1);
		const float ty = fy - y0;
		for (uint32_t x = 0; x < w; x++) {
			const float fx = std::clamp((x + 0.5f) * sx - 0.5f, 0.0f, (float)(lw - 1));
			const uint32_t x0 = (uint32_t)fx, x1 = std::min(x0 + 1, lw - 1);
			const float tx = fx - x0;
			const float a = logits[(size_t)y0 * lw + x0] * (1 - tx) + logits[(size_t)y0 * lw + x1] * tx;
			const float b = logits[(size_t)y1 * lw + x0] * (1 - tx) + logits[(size_t)y1 * lw + x1] * tx;
			const float v = a * (1 - ty) + b * ty;
			out[(size_t)y * w + x] = (uint8_t)std::lround(std::clamp(v * k + 0.5f, 0.0f, 1.0f) * 255.0f);
		}
	}
}

int SegPickMask(const float *iou, int count, size_t points)
{
	if (!iou || count < 1)
		return 0;
	if (points > 1 || count < 4)
		return 0;
	int best = 1;
	for (int i = 2; i < count; i++)
		if (iou[i] > iou[best])
			best = i;
	return best;
}

struct AiSegmenter::Impl {
	struct Req {
		uint64_t id;
		std::vector<SegPoint> points;
		uint32_t w, h;
	};
	std::mutex m;
	std::condition_variable cv;
	bool quit = false;
	/* the picture waiting to be encoded */
	bool newImage = false;
	std::vector<uint8_t> img;
	uint32_t imgW = 0, imgH = 0;
	std::deque<Req> reqs;
	std::deque<SegResult> done;
	bool working = false;
	SegStatus status;
	std::thread worker;

	void Run();
};

AiSegmenter::AiSegmenter() : d_(std::make_unique<Impl>())
{
	d_->worker = std::thread([this]() { d_->Run(); });
}

AiSegmenter::~AiSegmenter()
{
	{
		std::lock_guard<std::mutex> lock(d_->m);
		d_->quit = true;
	}
	d_->cv.notify_all();
	if (d_->worker.joinable())
		d_->worker.join();
}

void AiSegmenter::SetImage(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride)
{
	if (!rgba || !w || !h)
		return;
	std::lock_guard<std::mutex> lock(d_->m);
	d_->img.resize((size_t)w * h * 4);
	for (uint32_t y = 0; y < h; y++)
		std::memcpy(&d_->img[(size_t)y * w * 4], rgba + (size_t)y * stride, (size_t)w * 4);
	d_->imgW = w;
	d_->imgH = h;
	d_->newImage = true;
	d_->status.busy = true;
	d_->cv.notify_all();
}

void AiSegmenter::Request(uint64_t id, const std::vector<SegPoint> &points, uint32_t w, uint32_t h)
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->reqs.erase(std::remove_if(d_->reqs.begin(), d_->reqs.end(), [id](const Impl::Req &r) { return r.id == id; }), d_->reqs.end());
	d_->reqs.push_back({id, points, w, h});
	d_->status.busy = true;
	d_->cv.notify_all();
}

bool AiSegmenter::Take(SegResult &out)
{
	std::lock_guard<std::mutex> lock(d_->m);
	if (d_->done.empty())
		return false;
	out = std::move(d_->done.front());
	d_->done.pop_front();
	return true;
}

SegStatus AiSegmenter::Status()
{
	std::lock_guard<std::mutex> lock(d_->m);
	SegStatus s = d_->status;
	s.busy = d_->working || d_->newImage || !d_->reqs.empty();
	return s;
}

bool AiSegmenter::WaitIdle(int ms)
{
	std::unique_lock<std::mutex> lock(d_->m);
	return d_->cv.wait_for(lock, std::chrono::milliseconds(ms), [this]() { return !d_->working && !d_->newImage && d_->reqs.empty(); });
}

#if MYOBS_HAVE_ORT

namespace {
constexpr uint32_t kSide = 1024; /* SAM 2's picture */

/* RGBA rows (w x h) -> RGB planes 0..255 of kSide x kSide, bilinear (the frame squashed, as SAM 2 does) */
void ToPlanes(const std::vector<uint8_t> &rgba, uint32_t w, uint32_t h, std::vector<float> &out)
{
	out.resize((size_t)3 * kSide * kSide);
	const size_t plane = (size_t)kSide * kSide;
	const float sx = (float)w / kSide, sy = (float)h / kSide;
	for (uint32_t y = 0; y < kSide; y++) {
		const float fy = std::clamp((y + 0.5f) * sy - 0.5f, 0.0f, (float)(h - 1));
		const uint32_t y0 = (uint32_t)fy, y1 = std::min(y0 + 1, h - 1);
		const float ty = fy - y0;
		for (uint32_t x = 0; x < kSide; x++) {
			const float fx = std::clamp((x + 0.5f) * sx - 0.5f, 0.0f, (float)(w - 1));
			const uint32_t x0 = (uint32_t)fx, x1 = std::min(x0 + 1, w - 1);
			const float tx = fx - x0;
			const uint8_t *p00 = &rgba[((size_t)y0 * w + x0) * 4], *p01 = &rgba[((size_t)y0 * w + x1) * 4];
			const uint8_t *p10 = &rgba[((size_t)y1 * w + x0) * 4], *p11 = &rgba[((size_t)y1 * w + x1) * 4];
			for (int c = 0; c < 3; c++) {
				const float a = p00[c] * (1 - tx) + p01[c] * tx, b = p10[c] * (1 - tx) + p11[c] * tx;
				out[c * plane + (size_t)y * kSide + x] = a * (1 - ty) + b * ty;
			}
		}
	}
}

struct Feature {
	std::vector<float> data;
	std::vector<int64_t> shape;
};
} // namespace

void AiSegmenter::Impl::Run()
{
	os_set_thread_name("myobs-ai-segment");
	std::unique_ptr<Ort::Session> enc, dec;
	bool tried = false, gpu = false;
	Feature feats[3]; /* image_embed, high_res_feats_0, high_res_feats_1 */
	bool haveFeats = false;
	std::vector<float> planes;
	std::vector<uint8_t> local;

	auto open = [&]() {
		tried = true;
		std::string why, why2;
		bool g2 = false;
		enc = aiort::Open("sam2_encoder.onnx", true, gpu, why);
		dec = aiort::Open("sam2_decoder.onnx", false, g2, why2);
		std::lock_guard<std::mutex> lock(m);
		status.ready = enc && dec;
		status.gpu = gpu;
		status.device = status.ready ? (gpu ? "DirectML" : "CPU") : "";
		status.error = status.ready ? std::string() : (!enc ? why : why2);
		if (status.ready)
			blog(LOG_INFO, "[MyOBS AI] object marks (Segment Anything 2.1) run on %s", gpu ? "the video card (DirectML)" : "the processor");
	};

	auto encode = [&](uint32_t w, uint32_t h) -> std::string {
		ToPlanes(local, w, h, planes);
		const int64_t shape[4] = {1, 3, (int64_t)kSide, (int64_t)kSide};
		const char *inNames[] = {"image"};
		const char *outNames[] = {"image_embed", "high_res_feats_0", "high_res_feats_1"};
		for (int attempt = 0; attempt < 2; attempt++) {
			try {
				Ort::MemoryInfo mi = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
				Ort::Value in = Ort::Value::CreateTensor<float>(mi, planes.data(), planes.size(), shape, 4);
				std::vector<Ort::Value> outs = enc->Run(Ort::RunOptions{nullptr}, inNames, &in, 1, outNames, 3);
				for (int i = 0; i < 3; i++) {
					auto info = outs[(size_t)i].GetTensorTypeAndShapeInfo();
					feats[i].shape = info.GetShape();
					const float *p = outs[(size_t)i].GetTensorData<float>();
					feats[i].data.assign(p, p + info.GetElementCount());
				}
				return {};
			} catch (const std::exception &e) {
				if (attempt == 0 && gpu) { /* the video card could not run it: the processor */
					blog(LOG_WARNING, "[MyOBS AI] object marks on DirectML failed (%s), the processor takes it", e.what());
					std::string why;
					enc = aiort::Open("sam2_encoder.onnx", false, gpu, why);
					if (!enc)
						return why;
					std::lock_guard<std::mutex> lock(m);
					status.gpu = false;
					status.device = "CPU";
					continue;
				}
				return e.what();
			}
		}
		return "encoder failed";
	};

	auto decode = [&](const Req &r, SegResult &res) {
		if (!haveFeats) {
			res.error = "no picture";
			return;
		}
		std::vector<float> coords, labels;
		for (const SegPoint &p : r.points) {
			coords.push_back(std::clamp(p.x, 0.0f, 1.0f) * kSide);
			coords.push_back(std::clamp(p.y, 0.0f, 1.0f) * kSide);
			labels.push_back(p.positive ? 1.0f : 0.0f);
		}
		if (labels.empty()) {
			res.error = "no points";
			return;
		}
		try {
			Ort::MemoryInfo mi = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
			std::vector<Ort::Value> in;
			for (Feature &f : feats)
				in.push_back(Ort::Value::CreateTensor<float>(mi, f.data.data(), f.data.size(), f.shape.data(), f.shape.size()));
			const int64_t n = (int64_t)labels.size();
			const int64_t cs[3] = {1, n, 2}, ls[2] = {1, n};
			in.push_back(Ort::Value::CreateTensor<float>(mi, coords.data(), coords.size(), cs, 3));
			in.push_back(Ort::Value::CreateTensor<float>(mi, labels.data(), labels.size(), ls, 2));
			const char *inNames[] = {"image_embed", "high_res_feats_0", "high_res_feats_1", "point_coords", "point_labels"};
			const char *outNames[] = {"masks", "iou_predictions"};
			std::vector<Ort::Value> outs = dec->Run(Ort::RunOptions{nullptr}, inNames, in.data(), in.size(), outNames, 2);
			const std::vector<int64_t> ms = outs[0].GetTensorTypeAndShapeInfo().GetShape();
			if (ms.size() != 4 || ms[1] < 1) {
				res.error = "unexpected decoder output";
				return;
			}
			const int count = (int)ms[1];
			const float *iou = outs[1].GetTensorData<float>();
			const int pick = SegPickMask(iou, count, r.points.size());
			const uint32_t lh = (uint32_t)ms[2], lw = (uint32_t)ms[3];
			const float *lg = outs[0].GetTensorData<float>() + (size_t)pick * lw * lh;
			SegMaskFromLogits(lg, lw, lh, r.w, r.h, res.mask);
			res.w = r.w;
			res.h = r.h;
			res.score = iou[pick];
		} catch (const std::exception &e) {
			res.error = e.what();
		}
	};

	for (;;) {
		bool doImage = false;
		Req req{};
		bool haveReq = false;
		uint32_t w = 0, h = 0;
		{
			std::unique_lock<std::mutex> lock(m);
			working = false;
			cv.notify_all();
			cv.wait(lock, [this]() { return quit || newImage || !reqs.empty(); });
			if (quit)
				return;
			working = true;
			if (newImage) {
				doImage = true;
				local.swap(img);
				w = imgW;
				h = imgH;
				newImage = false;
			} else {
				req = std::move(reqs.front());
				reqs.pop_front();
				haveReq = true;
			}
		}
		if (!tried)
			open();
		if (doImage) {
			if (!enc)
				continue;
			const uint64_t t0 = os_gettime_ns();
			const std::string err = encode(w, h);
			const double ms = (os_gettime_ns() - t0) / 1e6;
			haveFeats = err.empty();
			std::lock_guard<std::mutex> lock(m);
			status.haveImage = haveFeats;
			status.encodeMs = ms;
			status.imageW = w;
			status.imageH = h;
			status.error = err;
			if (haveFeats)
				blog(LOG_INFO, "[MyOBS AI] object marks: picture %ux%u encoded in %.0f ms on %s", w, h, ms, status.device.c_str());
			continue;
		}
		if (!haveReq)
			continue;
		SegResult res;
		res.id = req.id;
		const uint64_t t0 = os_gettime_ns();
		if (!enc || !dec) {
			std::lock_guard<std::mutex> lock(m);
			res.error = status.error.empty() ? "the network is not loaded" : status.error;
		} else {
			decode(req, res);
		}
		const double ms = (os_gettime_ns() - t0) / 1e6;
		std::lock_guard<std::mutex> lock(m);
		if (res.error.empty())
			status.decodeMs = ms;
		done.push_back(std::move(res));
	}
}

#else /* no ONNX Runtime in this build: every request answers so */

void AiSegmenter::Impl::Run()
{
	for (;;) {
		Req req{};
		{
			std::unique_lock<std::mutex> lock(m);
			working = false;
			cv.notify_all();
			cv.wait(lock, [this]() { return quit || newImage || !reqs.empty(); });
			if (quit)
				return;
			status.error = "this build has no ONNX Runtime";
			if (newImage) {
				newImage = false;
				continue;
			}
			req = std::move(reqs.front());
			reqs.pop_front();
			SegResult r;
			r.id = req.id;
			r.error = status.error;
			done.push_back(std::move(r));
		}
	}
}

#endif

} // namespace myobs
