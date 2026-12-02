// MyOBS Zoom inputs and return feed (see zoombridge.hpp).
#include "zoombridge.hpp"

#include "audiobus.hpp"
#include "myobs_zoom_ipc.h"

#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace myobs {

using myobs_zoom::AudioCopy;
using myobs_zoom::FrameCopy;
using myobs_zoom::MediaBlock;
namespace z = myobs::zoom;

namespace {

struct ZoomSource {
	obs_source_t *source = nullptr;
	int slot = -1;
	std::thread reader;
	std::atomic<bool> run{true};
	std::atomic<long long> frames{0};
	std::atomic<bool> blank{true};
	uint64_t nextAudioNs = 0; /* continuous sound timestamps */
	uint32_t audioRate = 0;
	std::vector<float> left, right;

	void Read()
	{
		MediaBlock *block = z::Client::Get().Block(slot);
		if (!block)
			return;
		uint64_t vCursor = block->VideoEnd(), aCursor = block->AudioEnd();
		FrameCopy f;
		AudioCopy a;
		uint32_t shownUser = 0;
		uint64_t lastFrameNs = 0;
		while (run) {
			block->Wait(40);
			const z::SlotInfo info = z::Client::Get().Slot(slot);
			while (block->ReadVideo(vCursor, f)) {
				if (f.user != info.user || !info.user)
					continue; /* a frame of the participant shown before */
				Output(f);
				shownUser = f.user;
				lastFrameNs = os_gettime_ns();
			}
			while (block->ReadAudio(aCursor, a)) {
				if (info.audio == z::AudioMode::None)
					continue;
				if (info.audio == z::AudioMode::Isolated && a.user != info.user)
					continue;
				Output(a);
			}
			/* nobody to show (left, video off, another participant chosen): black, not a frozen face */
			const bool stale = lastFrameNs && os_gettime_ns() - lastFrameNs > 1500000000ULL;
			if (!blank && (!info.user || info.user != shownUser || info.state == "no_video" || stale)) {
				obs_source_output_video(source, nullptr);
				blank = true;
				lastFrameNs = 0;
			}
		}
	}

	void Output(const FrameCopy &f)
	{
		obs_source_frame frame = {};
		const bool nv12 = f.format == myobs_zoom::kNV12;
		for (int p = 0; p < (nv12 ? 2 : 3); p++) {
			frame.data[p] = const_cast<uint8_t *>(f.Plane(p));
			frame.linesize[p] = f.linesize[p];
		}
		frame.width = f.width;
		frame.height = f.height;
		frame.format = nv12 ? VIDEO_FORMAT_NV12 : VIDEO_FORMAT_I420;
		frame.timestamp = f.timestampNs ? f.timestampNs : os_gettime_ns();
		frame.full_range = f.fullRange;
		video_format_get_parameters_for_format(VIDEO_CS_709, f.fullRange ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL, frame.format,
						       frame.color_matrix, frame.color_range_min, frame.color_range_max);
		obs_source_output_video(source, &frame);
		frames++;
		blank = false;
	}

	void Output(const AudioCopy &a)
	{
		if (!a.frames || !a.sampleRate)
			return;
		/* continuous timestamps: the chunks follow each other; a jump (pause, new participant) re-anchors */
		const uint64_t step = (uint64_t)a.frames * 1000000000ULL / a.sampleRate;
		const uint64_t ts = a.timestampNs ? a.timestampNs : os_gettime_ns();
		const int64_t diff = (int64_t)ts - (int64_t)nextAudioNs;
		if (!nextAudioNs || a.sampleRate != audioRate || diff > 120000000LL || diff < -120000000LL)
			nextAudioNs = ts;
		audioRate = a.sampleRate;
		left.assign(a.data.begin(), a.data.begin() + a.frames);
		if (a.channels > 1)
			right.assign(a.data.begin() + a.frames, a.data.begin() + 2 * a.frames);
		else
			right = left;
		obs_source_audio out = {};
		out.data[0] = reinterpret_cast<const uint8_t *>(left.data());
		out.data[1] = reinterpret_cast<const uint8_t *>(right.data());
		out.frames = a.frames;
		out.speakers = SPEAKERS_STEREO;
		out.format = AUDIO_FORMAT_FLOAT_PLANAR;
		out.samples_per_sec = a.sampleRate;
		out.timestamp = nextAudioNs;
		obs_source_output_audio(source, &out);
		nextAudioNs += step;
	}

	void Apply(obs_data_t *settings)
	{
		z::Client::Get().SetSlotTarget(slot, obs_data_get_string(settings, "participant"),
					       z::AudioModeFrom(obs_data_get_string(settings, "audio")),
					       (int)obs_data_get_int(settings, "resolution"));
	}
};

/* every Zoom input: slot -> source (the «pinned» event writes the name into the right input) */
std::mutex g_sourcesMutex;
std::vector<ZoomSource *> g_sources;
int g_listener = 0;

void OnClientEvent(const z::Event &e)
{
	if (e.kind != z::Event::Kind::SlotPinned)
		return;
	std::lock_guard<std::mutex> lock(g_sourcesMutex);
	for (ZoomSource *s : g_sources)
		if (s->slot == e.slot) {
			obs_data_t *settings = obs_source_get_settings(s->source);
			obs_data_set_string(settings, "participant", e.name.c_str());
			obs_data_release(settings);
		}
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	auto *z = new ZoomSource();
	z->source = source;
	z->slot = z::Client::Get().AcquireSlot();
	if (z->slot < 0)
		blog(LOG_WARNING, "zoom: no free slot for «%s» (at most %d Zoom inputs)", obs_source_get_name(source),
		     myobs_zoom::kMaxSlots);
	obs_source_set_async_unbuffered(source, true);
	{
		std::lock_guard<std::mutex> lock(g_sourcesMutex);
		g_sources.push_back(z);
		if (!g_listener)
			g_listener = z::Client::Get().AddListener(OnClientEvent);
	}
	if (z->slot >= 0) {
		z->Apply(settings);
		z->reader = std::thread([z]() { z->Read(); });
	}
	return z;
}

void Destroy(void *data)
{
	auto *z = static_cast<ZoomSource *>(data);
	{
		std::lock_guard<std::mutex> lock(g_sourcesMutex);
		g_sources.erase(std::remove(g_sources.begin(), g_sources.end(), z), g_sources.end());
	}
	z->run = false;
	if (z->reader.joinable())
		z->reader.join();
	if (z->slot >= 0)
		z::Client::Get().ReleaseSlot(z->slot);
	delete z;
}

ZoomSource *Data(obs_source_t *source)
{
	if (!IsZoom(source))
		return nullptr;
	return static_cast<ZoomSource *>(obs_obj_get_data(source));
}

/* ---- return feed ---- */

/* the return picture: what the return shows now, drawn at the canvas size by the return's view */
struct FeedState {
	std::mutex m;
	ZoomReturnSpec spec;
	obs_weak_source_t *input = nullptr;
};
FeedState g_feed;

uint32_t CanvasW(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_width : 0;
}

uint32_t CanvasH(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_height : 0;
}

void RegisterFeed()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_zoom_return_picture";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS Zoom return picture"; };
	info.create = [](obs_data_t *, obs_source_t *) -> void * { return &g_feed; };
	info.destroy = [](void *) {};
	info.get_width = CanvasW;
	info.get_height = CanvasH;
	info.video_render = [](void *, gs_effect_t *) {
		ReturnVideo kind;
		obs_source_t *input = nullptr;
		{
			std::lock_guard<std::mutex> lock(g_feed.m);
			kind = g_feed.spec.source;
			input = g_feed.input ? obs_weak_source_get_source(g_feed.input) : nullptr;
		}
		if (kind != ReturnVideo::None)
			if (obs_source_t *s = Calls::Get().ResolveFeed(kind, input)) {
				obs_source_video_render(s);
				obs_source_release(s);
			}
		obs_source_release(input);
	};
	obs_register_source(&info);
}

class ZoomSink final : public AudioSink {
public:
	std::atomic<bool> active{false};
	uint64_t samples = 0;
	void Push(const float *l, const float *r, size_t frames) override
	{
		if (!active || !frames)
			return;
		MediaBlock *block = z::Client::Get().ReturnBlock();
		if (!block)
			return;
		obs_audio_info oai = {};
		obs_get_audio_info(&oai);
		const uint32_t rate = oai.samples_per_sec ? oai.samples_per_sec : 48000;
		size_t done = 0;
		while (done < frames) {
			const uint32_t n = (uint32_t)std::min<size_t>(frames - done, myobs_zoom::kAudioMaxFrames);
			const float *planes[2] = {l + done, r + done};
			block->WriteAudio(planes, 2, n, rate, os_gettime_ns(), samples);
			samples += n;
			done += n;
		}
	}
};

struct ReturnState {
	std::mutex m;
	AudioBus *bus = nullptr;
	std::shared_ptr<ZoomSink> sink = std::make_shared<ZoomSink>();
	obs_source_t *feed = nullptr;
	obs_view_t *view = nullptr;
	video_t *video = nullptr;
	obs_output_t *output = nullptr; /* a raw output on the view: libobs makes raw frames of a mix only for outputs */
	int width = 0, height = 0;
	std::atomic<uint32_t> code{0};
	obs_source_t *activeInput = nullptr; /* ReturnVideo::Input: kept active while shown */
};
ReturnState g_ret;

void OnReturnFrame(void *, video_data *frame)
{
	MediaBlock *block = z::Client::Get().ReturnBlock();
	if (!block || !frame)
		return;
	const uint8_t *planes[3] = {frame->data[0], frame->data[1], frame->data[2]};
	const uint32_t ls[3] = {frame->linesize[0], frame->linesize[1], frame->linesize[2]};
	block->WriteVideo(myobs_zoom::kI420, (uint32_t)g_ret.width, (uint32_t)g_ret.height, planes, ls, frame->timestamp, ++g_ret.code);
}

void RegisterReturnOutput()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_output_info info = {};
	info.id = "myobs_zoom_return_output";
	info.flags = OBS_OUTPUT_VIDEO;
	info.get_name = [](void *) { return "MyOBS Zoom return"; };
	info.create = [](obs_data_t *, obs_output_t *output) -> void * { return output; };
	info.destroy = [](void *) {};
	info.start = [](void *data) { return obs_output_begin_data_capture(static_cast<obs_output_t *>(data), 0); };
	info.stop = [](void *data, uint64_t) { obs_output_end_data_capture(static_cast<obs_output_t *>(data)); };
	info.raw_video = [](void *, struct video_data *frame) { OnReturnFrame(nullptr, frame); };
	obs_register_output(&info);
}

void StopView()
{
	if (g_ret.output) {
		obs_output_stop(g_ret.output);
		obs_output_release(g_ret.output);
		g_ret.output = nullptr;
	}
	if (g_ret.view) {
		obs_view_remove(g_ret.view);
		obs_view_set_source(g_ret.view, 0, nullptr);
		obs_view_destroy(g_ret.view);
	}
	g_ret.view = nullptr;
	g_ret.video = nullptr;
	if (g_ret.activeInput) {
		obs_source_dec_active(g_ret.activeInput);
		obs_source_release(g_ret.activeInput);
		g_ret.activeInput = nullptr;
	}
}

bool StartView(int width, int height)
{
	RegisterFeed();
	if (!g_ret.feed)
		g_ret.feed = obs_source_create_private("myobs_zoom_return_picture", "MyOBS Zoom return picture", nullptr);
	if (!g_ret.feed)
		return false;
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi))
		return false;
	ovi.output_width = (uint32_t)std::clamp(width, 160, (int)myobs_zoom::kMaxWidth) & ~1u;
	ovi.output_height = (uint32_t)std::clamp(height, 90, (int)myobs_zoom::kMaxHeight) & ~1u;
	ovi.output_format = VIDEO_FORMAT_I420;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	g_ret.view = obs_view_create();
	obs_view_set_source(g_ret.view, 0, g_ret.feed);
	g_ret.video = obs_view_add2(g_ret.view, &ovi);
	if (!g_ret.video) {
		StopView();
		return false;
	}
	g_ret.width = (int)ovi.output_width;
	g_ret.height = (int)ovi.output_height;
	RegisterReturnOutput();
	g_ret.output = obs_output_create("myobs_zoom_return_output", "MyOBS Zoom return", nullptr, nullptr);
	if (!g_ret.output) {
		StopView();
		return false;
	}
	obs_output_set_media(g_ret.output, g_ret.video, nullptr);
	if (!obs_output_start(g_ret.output)) {
		blog(LOG_WARNING, "zoom: the return output did not start: %s", obs_output_get_last_error(g_ret.output));
		StopView();
		return false;
	}
	return true;
}

} // namespace

void RegisterZoomSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kZoomSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.icon_type = OBS_ICON_TYPE_CAMERA;
	info.get_name = [](void *) { return "Zoom"; };
	info.create = Create;
	info.destroy = Destroy;
	info.update = [](void *data, obs_data_t *settings) {
		auto *z = static_cast<ZoomSource *>(data);
		if (z->slot >= 0)
			z->Apply(settings);
	};
	info.get_defaults = [](obs_data_t *settings) {
		obs_data_set_default_string(settings, "participant", "");
		obs_data_set_default_string(settings, "audio", "isolated");
		obs_data_set_default_int(settings, "resolution", 1080);
	};
	obs_register_source(&info);
}

bool IsZoom(obs_source_t *source)
{
	const char *id = source ? obs_source_get_unversioned_id(source) : nullptr;
	return id && std::strcmp(id, kZoomSourceId) == 0;
}

int ZoomSlot(obs_source_t *source)
{
	ZoomSource *z = Data(source);
	return z ? z->slot : -1;
}

ZoomInputStatus ZoomStatus(obs_source_t *source)
{
	ZoomInputStatus st;
	ZoomSource *zs = Data(source);
	if (!zs)
		return st;
	st.zoom = true;
	const z::Status cs = z::Client::Get().GetStatus();
	st.linked = cs.link == z::Link::Connected;
	st.inMeeting = cs.meeting == z::Meeting::InMeeting;
	const z::SlotInfo si = z::Client::Get().Slot(zs->slot);
	obs_data_t *settings = obs_source_get_settings(source);
	st.target = settings ? obs_data_get_string(settings, "participant") : "";
	st.audio = z::AudioModeFrom(settings ? obs_data_get_string(settings, "audio") : "");
	st.resolution = settings ? (int)obs_data_get_int(settings, "resolution") : 1080;
	obs_data_release(settings);
	st.participant = si.resolved;
	st.user = si.user;
	st.state = si.state;
	st.width = si.width;
	st.height = si.height;
	st.frames = zs->frames;
	for (const z::Participant &p : z::Client::Get().Participants())
		if (p.user == si.user && si.user) {
			st.talking = p.talking || cs.speaker == p.user;
			st.hand = p.hand;
			st.video = p.video;
			st.muted = p.muted;
		}
	return st;
}

static void UpdateSetting(obs_source_t *source, const std::function<void(obs_data_t *)> &f)
{
	if (!IsZoom(source))
		return;
	obs_data_t *s = obs_data_create();
	f(s);
	obs_source_update(source, s);
	obs_data_release(s);
}

void ZoomSetTarget(obs_source_t *source, const std::string &participant)
{
	UpdateSetting(source, [&](obs_data_t *s) { obs_data_set_string(s, "participant", participant.c_str()); });
}

void ZoomSetAudio(obs_source_t *source, zoom::AudioMode audio)
{
	UpdateSetting(source, [&](obs_data_t *s) { obs_data_set_string(s, "audio", zoom::AudioModeName(audio)); });
}

void ZoomSetResolution(obs_source_t *source, int lines)
{
	UpdateSetting(source, [&](obs_data_t *s) { obs_data_set_int(s, "resolution", lines); });
}

void ZoomAttachAudio(AudioBus *bus)
{
	std::lock_guard<std::mutex> lock(g_ret.m);
	if (g_ret.bus == bus || !bus)
		return;
	if (g_ret.bus)
		g_ret.bus->RemoveSink(kZoomSinkId);
	g_ret.bus = bus;
	bus->AddSink(kZoomSinkId, g_ret.sink);
}

void ZoomDetachAudio()
{
	std::lock_guard<std::mutex> lock(g_ret.m);
	if (g_ret.bus)
		g_ret.bus->RemoveSink(kZoomSinkId);
	g_ret.bus = nullptr;
	g_ret.sink->active = false;
}

void ZoomSetReturnSpec(const ZoomReturnSpec &spec)
{
	std::lock_guard<std::mutex> lock(g_feed.m);
	g_feed.spec = spec;
	g_feed.spec.input = nullptr;
	obs_weak_source_release(g_feed.input);
	g_feed.input = spec.source == ReturnVideo::Input && spec.input ? obs_source_get_weak_source(spec.input) : nullptr;
}

ZoomReturnSpec ZoomGetReturnSpec()
{
	std::lock_guard<std::mutex> lock(g_feed.m);
	ZoomReturnSpec s = g_feed.spec;
	obs_source_t *in = g_feed.input ? obs_weak_source_get_source(g_feed.input) : nullptr;
	s.input = in; /* weak: valid while the input exists */
	obs_source_release(in);
	return s;
}

bool ZoomReturnAudioWanted()
{
	std::lock_guard<std::mutex> lock(g_ret.m);
	if (!g_ret.bus)
		return false;
	for (int b = 0; b < kMaxBuses; b++)
		if (g_ret.bus->BusToSink(b, kZoomSinkId) || g_ret.bus->BusToAllCalls(b))
			return true;
	return false;
}

bool ZoomReturnVideoRunning()
{
	std::lock_guard<std::mutex> lock(g_ret.m);
	return g_ret.video != nullptr;
}

void ZoomUpdate()
{
	const z::Status st = z::Client::Get().GetStatus();
	const bool live = st.link == z::Link::Connected && st.meeting == z::Meeting::InMeeting;
	const bool audio = ZoomReturnAudioWanted();
	ZoomReturnSpec spec;
	obs_source_t *input = nullptr;
	{
		std::lock_guard<std::mutex> lock(g_feed.m);
		spec = g_feed.spec;
		input = g_feed.input ? obs_weak_source_get_source(g_feed.input) : nullptr;
	}
	const bool video = spec.video && spec.source != ReturnVideo::None;
	{
		std::lock_guard<std::mutex> lock(g_ret.m);
		g_ret.sink->active = live && audio;
		const bool sizeChanged = g_ret.video && (g_ret.width != (st.returnWidth & ~1) || g_ret.height != (st.returnHeight & ~1));
		if (g_ret.video && (!live || !video || sizeChanged))
			StopView();
		if (!g_ret.video && live && video && !StartView(st.returnWidth, st.returnHeight))
			blog(LOG_WARNING, "zoom: the return picture did not start");
		/* an input shown to the meeting plays (a clip runs) while it is shown */
		obs_source_t *wantActive = g_ret.video && spec.source == ReturnVideo::Input ? input : nullptr;
		if (wantActive != g_ret.activeInput) {
			if (g_ret.activeInput) {
				obs_source_dec_active(g_ret.activeInput);
				obs_source_release(g_ret.activeInput);
			}
			g_ret.activeInput = wantActive ? obs_source_get_ref(wantActive) : nullptr;
			if (g_ret.activeInput)
				obs_source_inc_active(g_ret.activeInput);
		}
	}
	obs_source_release(input);
	z::Client::Get().SetReturn(video, audio);
}

void ZoomShutdown()
{
	{
		std::lock_guard<std::mutex> lock(g_ret.m);
		g_ret.sink->active = false;
		StopView();
		obs_source_release(g_ret.feed);
		g_ret.feed = nullptr;
	}
	{
		std::lock_guard<std::mutex> lock(g_feed.m);
		obs_weak_source_release(g_feed.input);
		g_feed.input = nullptr;
	}
	z::Client::Get().Stop();
}

} // namespace myobs
