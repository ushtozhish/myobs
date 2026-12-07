// MyOBS input «PDF»: one page of a PDF document as a picture (a presentation, a script, a score).
//
// The page is drawn by PDFium (the PDF engine of Chrome, bblanchon/pdfium-binaries) into a BGRA picture
// that fits the project's frame, on a white sheet, and handed to the engine as an async video frame: the
// engine keeps showing it until the next page. Drawing runs on a worker thread; the pages next to the
// current one are drawn ahead, so turning a page is instant.
//
// Settings: "file" (the document), "page" (1-based, kept as the page shown, so a saved show opens where it
// was). Procedures for the program (tile ◀ ▶, commands pdf/next, pdf/prev, pdf/first, pdf/last, pdf/page):
//   void pdf_info(out int page, out int count, out string error)   page 1-based, count 0 = not open
//   void pdf_page(in int page)                                       to a page (clamped)
//   void pdf_step(in int delta)                                      pages forward (+) or back (-)
#include <obs-module.h>
#include <util/platform.h>

#include <fpdfview.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

OBS_DECLARE_MODULE()

namespace {

std::mutex g_pdfium; /* PDFium is not thread-safe: every call under this lock */

struct Picture {
	uint32_t w = 0, h = 0;
	std::vector<uint8_t> bgra;
};

class PdfInput {
public:
	explicit PdfInput(obs_source_t *source) : source_(source)
	{
		proc_handler_t *ph = obs_source_get_proc_handler(source_);
		proc_handler_add(ph, "void pdf_info(out int page, out int count, out string error)", Info, this);
		proc_handler_add(ph, "void pdf_page(in int page)", GoPage, this);
		proc_handler_add(ph, "void pdf_step(in int delta)", Step, this);
		worker_ = std::thread([this]() { Work(); });
	}

	~PdfInput()
	{
		{
			std::lock_guard<std::mutex> l(m_);
			quit_ = true;
		}
		cv_.notify_all();
		worker_.join();
		std::lock_guard<std::mutex> p(g_pdfium);
		if (doc_)
			FPDF_CloseDocument(doc_);
	}

	void Update(obs_data_t *s)
	{
		const std::string file = obs_data_get_string(s, "file");
		const int page = (int)obs_data_get_int(s, "page");
		{
			std::lock_guard<std::mutex> l(m_);
			if (file != file_) {
				file_ = file;
				reopen_ = true;
			}
			want_ = std::max(1, page) - 1;
		}
		cv_.notify_all();
	}

	/* the canvas changed (Project → format): draw again at the new size */
	void Tick()
	{
		obs_video_info ovi = {};
		if (!obs_get_video_info(&ovi))
			return;
		if (ovi.base_width != canvasW_ || ovi.base_height != canvasH_) {
			{
				std::lock_guard<std::mutex> l(m_);
				canvasW_ = ovi.base_width;
				canvasH_ = ovi.base_height;
				cache_.clear();
				shown_ = -1;
			}
			cv_.notify_all();
		}
	}

private:
	static void Info(void *data, calldata_t *cd)
	{
		auto *self = static_cast<PdfInput *>(data);
		std::lock_guard<std::mutex> l(self->m_);
		calldata_set_int(cd, "page", self->want_ + 1);
		calldata_set_int(cd, "count", self->count_);
		calldata_set_string(cd, "error", self->error_.c_str());
	}

	static void GoPage(void *data, calldata_t *cd)
	{
		auto *self = static_cast<PdfInput *>(data);
		self->SetPage((int)calldata_int(cd, "page") - 1);
	}

	static void Step(void *data, calldata_t *cd)
	{
		auto *self = static_cast<PdfInput *>(data);
		int target;
		{
			std::lock_guard<std::mutex> l(self->m_);
			target = self->want_ + (int)calldata_int(cd, "delta");
		}
		self->SetPage(target);
	}

	void SetPage(int page0)
	{
		{
			std::lock_guard<std::mutex> l(m_);
			if (count_ > 0)
				page0 = std::clamp(page0, 0, count_ - 1);
			else
				page0 = std::max(0, page0);
			want_ = page0;
		}
		/* kept in the settings (a saved show opens on this page), without a reload */
		obs_data_t *s = obs_source_get_settings(source_);
		obs_data_set_int(s, "page", page0 + 1);
		obs_data_release(s);
		cv_.notify_all();
	}

	Picture Draw(int page0, uint32_t cw, uint32_t ch)
	{
		Picture pic;
		std::lock_guard<std::mutex> p(g_pdfium);
		if (!doc_ || page0 < 0 || page0 >= FPDF_GetPageCount(doc_))
			return pic;
		FPDF_PAGE page = FPDF_LoadPage(doc_, page0);
		if (!page)
			return pic;
		const double pw = FPDF_GetPageWidthF(page), ph = FPDF_GetPageHeightF(page);
		if (pw <= 0 || ph <= 0 || cw == 0 || ch == 0) {
			FPDF_ClosePage(page);
			return pic;
		}
		/* the page fitted into the frame, its own proportions (the input's framing places it) */
		const double k = std::min(cw / pw, ch / ph);
		pic.w = std::max<uint32_t>(2, (uint32_t)(pw * k + 0.5)) & ~1u;
		pic.h = std::max<uint32_t>(2, (uint32_t)(ph * k + 0.5)) & ~1u;
		pic.bgra.assign((size_t)pic.w * pic.h * 4, 0);
		FPDF_BITMAP bmp = FPDFBitmap_CreateEx((int)pic.w, (int)pic.h, FPDFBitmap_BGRA, pic.bgra.data(), (int)pic.w * 4);
		if (bmp) {
			FPDFBitmap_FillRect(bmp, 0, 0, (int)pic.w, (int)pic.h, 0xFFFFFFFF); /* a white sheet */
			FPDF_RenderPageBitmap(bmp, page, 0, 0, (int)pic.w, (int)pic.h, 0, FPDF_ANNOT);
			FPDFBitmap_Destroy(bmp);
		} else {
			pic = Picture();
		}
		FPDF_ClosePage(page);
		return pic;
	}

	void Open(const std::string &file)
	{
		std::lock_guard<std::mutex> p(g_pdfium);
		if (doc_)
			FPDF_CloseDocument(doc_);
		doc_ = nullptr;
		int count = 0;
		std::string error;
		if (!file.empty()) {
			doc_ = FPDF_LoadDocument(file.c_str(), nullptr); /* UTF-8 path */
			if (!doc_) {
				const unsigned long e = FPDF_GetLastError();
				error = e == FPDF_ERR_PASSWORD ? "password" : e == FPDF_ERR_FILE ? "file" : "format";
				blog(LOG_WARNING, "[MyOBS PDF] could not open «%s» (%s)", file.c_str(), error.c_str());
			} else {
				count = FPDF_GetPageCount(doc_);
				blog(LOG_INFO, "[MyOBS PDF] «%s»: %d pages", file.c_str(), count);
			}
		}
		std::lock_guard<std::mutex> l(m_);
		count_ = count;
		error_ = error;
		cache_.clear();
		shown_ = -1;
		if (count_ > 0)
			want_ = std::clamp(want_, 0, count_ - 1);
	}

	void Show(const Picture &pic)
	{
		if (pic.bgra.empty()) {
			obs_source_output_video(source_, nullptr);
			return;
		}
		obs_source_frame f = {};
		f.data[0] = const_cast<uint8_t *>(pic.bgra.data());
		f.linesize[0] = pic.w * 4;
		f.width = pic.w;
		f.height = pic.h;
		f.format = VIDEO_FORMAT_BGRA;
		f.full_range = true;
		f.timestamp = os_gettime_ns();
		obs_source_output_video(source_, &f);
	}

	void Work()
	{
		std::unique_lock<std::mutex> l(m_);
		for (;;) {
			cv_.wait(l, [this]() {
				return quit_ || reopen_ || (canvasW_ && (shown_ != want_ || NeedAhead()));
			});
			if (quit_)
				return;
			if (reopen_) {
				reopen_ = false;
				const std::string file = file_;
				l.unlock();
				Open(file);
				l.lock();
				if (count_ == 0) {
					l.unlock();
					Show(Picture());
					l.lock();
					shown_ = want_;
				}
				continue;
			}
			if (count_ == 0) {
				shown_ = want_;
				continue;
			}
			const uint32_t cw = canvasW_, ch = canvasH_;
			if (shown_ != want_) {
				const int page = want_;
				auto it = cache_.find(page);
				std::shared_ptr<Picture> pic = it != cache_.end() ? it->second : nullptr;
				if (!pic) {
					l.unlock();
					pic = std::make_shared<Picture>(Draw(page, cw, ch));
					l.lock();
					if (cw != canvasW_ || ch != canvasH_)
						continue; /* drawn for an old size */
					cache_[page] = pic;
				}
				l.unlock();
				Show(*pic);
				l.lock();
				shown_ = page;
				Trim();
				continue;
			}
			/* the neighbours ahead (next first, then previous) */
			for (int n : {shown_ + 1, shown_ - 1}) {
				if (n < 0 || n >= count_ || cache_.count(n))
					continue;
				l.unlock();
				auto pic = std::make_shared<Picture>(Draw(n, cw, ch));
				l.lock();
				if (cw == canvasW_ && ch == canvasH_)
					cache_[n] = pic;
				break;
			}
		}
	}

	bool NeedAhead() const
	{
		if (count_ == 0 || shown_ < 0)
			return false;
		for (int n : {shown_ + 1, shown_ - 1})
			if (n >= 0 && n < count_ && !cache_.count(n))
				return true;
		return false;
	}

	/* keep the shown page and its neighbours (a 4K page is 33 MB) */
	void Trim()
	{
		for (auto it = cache_.begin(); it != cache_.end();)
			it = std::abs(it->first - shown_) > 1 ? cache_.erase(it) : std::next(it);
	}

	obs_source_t *source_;
	std::thread worker_;
	std::mutex m_;
	std::condition_variable cv_;
	bool quit_ = false, reopen_ = false;
	std::string file_, error_;
	int count_ = 0, want_ = 0, shown_ = -1;
	uint32_t canvasW_ = 0, canvasH_ = 0;
	std::map<int, std::shared_ptr<Picture>> cache_;
	FPDF_DOCUMENT doc_ = nullptr; /* under g_pdfium */
};

const char *Name(void *)
{
	return "PDF";
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	auto *p = new PdfInput(source);
	p->Tick();
	p->Update(settings);
	return p;
}

void Destroy(void *data)
{
	delete static_cast<PdfInput *>(data);
}

void Update(void *data, obs_data_t *settings)
{
	static_cast<PdfInput *>(data)->Update(settings);
}

void Tick(void *data, float)
{
	static_cast<PdfInput *>(data)->Tick();
}

void Defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "page", 1);
}

obs_properties_t *Properties(void *)
{
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_path(p, "file", "PDF", OBS_PATH_FILE, "PDF (*.pdf)", nullptr);
	obs_properties_add_int(p, "page", "Page", 1, 100000, 1);
	return p;
}

} // namespace

bool obs_module_load(void)
{
	{
		std::lock_guard<std::mutex> p(g_pdfium);
		FPDF_LIBRARY_CONFIG cfg = {};
		cfg.version = 2;
		FPDF_InitLibraryWithConfig(&cfg);
	}
	obs_source_info info = {};
	info.id = "myobs_pdf";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.get_name = Name;
	info.create = Create;
	info.destroy = Destroy;
	info.update = Update;
	info.video_tick = Tick;
	info.get_defaults = Defaults;
	info.get_properties = Properties;
	info.icon_type = OBS_ICON_TYPE_IMAGE;
	obs_register_source(&info);
	return true;
}

void obs_module_unload(void)
{
	std::lock_guard<std::mutex> p(g_pdfium);
	FPDF_DestroyLibrary();
}
