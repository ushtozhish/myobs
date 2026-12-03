#include "ndiout.hpp"

#include <util/platform.h>

#include <algorithm>
#include <chrono>

namespace myobs {
namespace {

/* what a feed source draws: the resolver's picture, or one input held for the output */
struct FeedLink {
	std::shared_ptr<NdiOutputs::Resolver> resolver;
	NdiFeed feed = NdiFeed::Program;
	int index = 0;
	obs_source_t *fixed = nullptr; // Input: referenced and active while the output runs
};

void RegisterFeedSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_ndi_feed";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS NDI feed"; };
	info.create = [](obs_data_t *settings, obs_source_t *) -> void * {
		return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "link"));
	};
	info.destroy = [](void *) {}; /* the link belongs to the output */
	info.get_width = [](void *) -> uint32_t {
		obs_video_info ovi = {};
		return obs_get_video_info(&ovi) ? ovi.base_width : 0;
	};
	info.get_height = [](void *) -> uint32_t {
		obs_video_info ovi = {};
		return obs_get_video_info(&ovi) ? ovi.base_height : 0;
	};
	info.video_render = [](void *data, gs_effect_t *) {
		auto *link = static_cast<FeedLink *>(data);
		if (!link)
			return;
		obs_source_t *src = link->fixed;
		if (!src && link->resolver && *link->resolver)
			src = (*link->resolver)(link->feed, link->index);
		if (src)
			obs_source_video_render(src);
	};
	obs_register_source(&info);
}

int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

const char *NdiFeedKey(NdiFeed f)
{
	switch (f) {
	case NdiFeed::Program:
		return "program";
	case NdiFeed::Preview:
		return "preview";
	case NdiFeed::Clean:
		return "clean";
	case NdiFeed::Multiview:
		return "multiview";
	case NdiFeed::Bus:
		return "bus";
	case NdiFeed::Input:
		return "input";
	}
	return "program";
}

NdiFeed NdiFeedFromKey(const std::string &k)
{
	for (NdiFeed f : {NdiFeed::Program, NdiFeed::Preview, NdiFeed::Clean, NdiFeed::Multiview, NdiFeed::Bus, NdiFeed::Input})
		if (k == NdiFeedKey(f))
			return f;
	return NdiFeed::Program;
}

struct NdiOutputs::Out {
	NdiOutputConfig cfg;
	obs_output_t *output = nullptr;
	obs_view_t *view = nullptr;
	obs_source_t *feed = nullptr;
	std::unique_ptr<FeedLink> link;
	std::string error;
	int64_t lastFrames = 0, sampleMs = 0;
	double fps = 0;
};

NdiOutputs::NdiOutputs() : resolver_(std::make_shared<Resolver>()) {}

NdiOutputs::~NdiOutputs()
{
	StopAll();
}

void NdiOutputs::SetResolver(Resolver r)
{
	std::lock_guard<std::mutex> lock(mutex_);
	*resolver_ = std::move(r); /* set once at start, before any output runs */
}

bool NdiOutputs::Available()
{
	const char *id = nullptr;
	for (size_t i = 0; obs_enum_output_types(i, &id); i++)
		if (id && std::string(id) == "myobs_ndi_output")
			return true;
	return false;
}

std::string NdiOutputs::Error() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return error_;
}

bool NdiOutputs::Start(const NdiOutputConfig &c)
{
	std::lock_guard<std::mutex> lock(mutex_);
	error_.clear();
	for (auto &o : outs_)
		if (o->cfg.id == c.id)
			return true; /* already on */
	if (!Available()) {
		error_ = "the NDI output module is not loaded";
		return false;
	}
	for (auto &o : outs_)
		if (o->cfg.name == c.name) {
			error_ = "another NDI output already has this name";
			return false;
		}
	auto o = std::make_unique<Out>();
	o->cfg = c;
	video_t *video = obs_get_video();
	if (c.feed != NdiFeed::Program) {
		RegisterFeedSource();
		o->link = std::make_unique<FeedLink>();
		o->link->resolver = resolver_;
		o->link->feed = c.feed;
		o->link->index = c.index;
		if (c.feed == NdiFeed::Input) {
			obs_source_t *src = *resolver_ ? (*resolver_)(c.feed, c.index) : nullptr;
			if (!src) {
				error_ = "no such input";
				return false;
			}
			o->link->fixed = obs_source_get_ref(src);
			obs_source_inc_active(o->link->fixed); /* the input runs (clips play, cameras open) like on a screen */
		}
		obs_data_t *s = obs_data_create();
		obs_data_set_int(s, "link", (long long)(uintptr_t)o->link.get());
		o->feed = obs_source_create_private("myobs_ndi_feed", ("MyOBS NDI feed " + c.name).c_str(), s);
		obs_data_release(s);
		obs_video_info ovi = {};
		if (!o->feed || !obs_get_video_info(&ovi)) {
			error_ = "the picture of the output could not be made";
			Release(*o);
			return false;
		}
		/* NDI's own format: NV12, BT.709, limited range, project size and rate */
		ovi.output_format = VIDEO_FORMAT_NV12;
		ovi.colorspace = VIDEO_CS_709;
		ovi.range = VIDEO_RANGE_PARTIAL;
		ovi.output_width = ovi.base_width;
		ovi.output_height = ovi.base_height;
		o->view = obs_view_create();
		obs_view_set_source(o->view, 0, o->feed);
		video = obs_view_add2(o->view, &ovi);
		if (!video) {
			error_ = "the picture of the output (view) did not start";
			Release(*o);
			return false;
		}
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "ndi_name", c.name.c_str());
	obs_data_set_string(s, "groups", c.groups.c_str());
	obs_data_set_bool(s, "audio", c.audioBus >= 0);
	o->output = obs_output_create("myobs_ndi_output", ("MyOBS NDI " + c.name).c_str(), s, nullptr);
	obs_data_release(s);
	if (!o->output) {
		error_ = "the NDI output could not be created";
		Release(*o);
		return false;
	}
	obs_output_set_media(o->output, video, obs_get_audio());
	obs_output_set_mixer(o->output, (size_t)std::clamp(c.audioBus, 0, MAX_AUDIO_MIXES - 1));
	if (!obs_output_start(o->output)) {
		const char *e = obs_output_get_last_error(o->output);
		error_ = e && *e ? e : "the NDI output did not start";
		blog(LOG_WARNING, "[MyOBS] NDI «%s»: %s", c.name.c_str(), error_.c_str());
		Release(*o);
		return false;
	}
	blog(LOG_INFO, "[MyOBS] NDI «%s»: %s%s, sound %s", c.name.c_str(), NdiFeedKey(c.feed),
	     c.feed == NdiFeed::Bus || c.feed == NdiFeed::Input ? (" " + std::to_string(c.index + 1)).c_str() : "",
	     c.audioBus < 0 ? "off" : ("bus " + std::to_string(c.audioBus)).c_str());
	o->sampleMs = NowMs();
	outs_.push_back(std::move(o));
	return true;
}

void NdiOutputs::Release(Out &o)
{
	if (o.output) {
		if (obs_output_active(o.output))
			obs_output_stop(o.output);
		obs_output_release(o.output);
		o.output = nullptr;
	}
	if (o.view) {
		obs_view_remove(o.view);
		obs_view_set_source(o.view, 0, nullptr);
		obs_view_destroy(o.view);
		o.view = nullptr;
	}
	if (o.feed) {
		obs_source_release(o.feed);
		o.feed = nullptr;
	}
	if (o.link && o.link->fixed) {
		obs_source_dec_active(o.link->fixed);
		obs_source_release(o.link->fixed);
		o.link->fixed = nullptr;
	}
	o.link.reset();
}

void NdiOutputs::Stop(const std::string &id)
{
	std::unique_ptr<Out> gone;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		for (auto it = outs_.begin(); it != outs_.end(); ++it)
			if ((*it)->cfg.id == id) {
				gone = std::move(*it);
				outs_.erase(it);
				break;
			}
	}
	if (gone) {
		blog(LOG_INFO, "[MyOBS] NDI «%s»: stopped", gone->cfg.name.c_str());
		Release(*gone);
	}
}

void NdiOutputs::StopAll()
{
	std::vector<std::unique_ptr<Out>> gone;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		gone = std::move(outs_);
		outs_.clear();
	}
	for (auto &o : gone)
		Release(*o);
}

bool NdiOutputs::IsOn(const std::string &id) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (const auto &o : outs_)
		if (o->cfg.id == id)
			return true;
	return false;
}

bool NdiOutputs::AnyOn() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return !outs_.empty();
}

std::vector<std::string> NdiOutputs::Running() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<std::string> ids;
	for (const auto &o : outs_)
		ids.push_back(o->cfg.id);
	return ids;
}

std::vector<NdiOutputStatus> NdiOutputs::Status()
{
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<NdiOutputStatus> list;
	const int64_t now = NowMs();
	for (auto &op : outs_) {
		Out &o = *op;
		NdiOutputStatus s;
		s.id = o.cfg.id;
		s.name = o.cfg.name;
		s.running = o.output && obs_output_active(o.output);
		s.ownRender = o.view != nullptr;
		if (o.output) {
			calldata_t cd = {};
			if (proc_handler_call(obs_output_get_proc_handler(o.output), "get_ndi_stats", &cd)) {
				s.connections = (int)calldata_int(&cd, "connections");
				s.tallyProgram = calldata_bool(&cd, "program");
				s.tallyPreview = calldata_bool(&cd, "preview");
				s.costMs = calldata_int(&cd, "avg_us") / 1000.0;
				s.maxMs = calldata_int(&cd, "max_us") / 1000.0;
				s.width = (int)calldata_int(&cd, "width");
				s.height = (int)calldata_int(&cd, "height");
				s.avMeasured = calldata_bool(&cd, "av_measured");
				s.avOffsetMs = calldata_int(&cd, "av_offset_us") / 1000.0;
				s.avDriftMs = calldata_int(&cd, "av_drift_us") / 1000.0;
				s.avMaxDriftMs = calldata_int(&cd, "av_max_drift_us") / 1000.0;
				const char *f = calldata_string(&cd, "format");
				s.format = f ? f : "";
				const int64_t frames = calldata_int(&cd, "frames");
				if (now - o.sampleMs >= 500) {
					o.fps = (frames - o.lastFrames) * 1000.0 / (double)(now - o.sampleMs);
					o.lastFrames = frames;
					o.sampleMs = now;
				}
			}
			calldata_free(&cd);
			if (!s.running) {
				const char *e = obs_output_get_last_error(o.output);
				s.error = e ? e : "";
			}
		}
		s.fps = o.fps;
		list.push_back(s);
	}
	return list;
}

struct FeedView::Impl {
	std::shared_ptr<NdiOutputs::Resolver> resolver;
	FeedLink link;
	obs_source_t *feed = nullptr;
	obs_view_t *view = nullptr;
};

FeedView::FeedView() = default;

bool FeedView::Make(NdiOutputs::Resolver resolver, NdiFeed feed, int index, const std::string &name, std::string &error)
{
	impl_ = std::make_unique<Impl>();
	impl_->resolver = std::make_shared<NdiOutputs::Resolver>(std::move(resolver));
	impl_->link.resolver = impl_->resolver;
	impl_->link.feed = feed;
	impl_->link.index = index;
	RegisterFeedSource();
	if (feed == NdiFeed::Input) {
		obs_source_t *src = *impl_->resolver ? (*impl_->resolver)(feed, index) : nullptr;
		if (!src) {
			error = "no such input";
			return false;
		}
		impl_->link.fixed = obs_source_get_ref(src);
		obs_source_inc_active(impl_->link.fixed); /* the input runs (clips play, cameras open) like on a screen */
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "link", (long long)(uintptr_t)&impl_->link);
	impl_->feed = obs_source_create_private("myobs_ndi_feed", ("MyOBS feed " + name).c_str(), s);
	obs_data_release(s);
	obs_video_info ovi = {};
	if (!impl_->feed || !obs_get_video_info(&ovi)) {
		error = "the picture of the output could not be made";
		return false;
	}
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.output_width = ovi.base_width;
	ovi.output_height = ovi.base_height;
	impl_->view = obs_view_create();
	obs_view_set_source(impl_->view, 0, impl_->feed);
	video_ = obs_view_add2(impl_->view, &ovi);
	if (!video_) {
		error = "the picture of the output (view) did not start";
		return false;
	}
	return true;
}

FeedView::~FeedView()
{
	if (!impl_)
		return;
	if (impl_->view) {
		obs_view_remove(impl_->view);
		obs_view_set_source(impl_->view, 0, nullptr);
		obs_view_destroy(impl_->view);
	}
	if (impl_->feed)
		obs_source_release(impl_->feed);
	if (impl_->link.fixed) {
		obs_source_dec_active(impl_->link.fixed);
		obs_source_release(impl_->link.fixed);
	}
}

} // namespace myobs
