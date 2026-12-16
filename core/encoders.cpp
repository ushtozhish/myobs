#include "encoders.hpp"

#include "recorder.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

namespace myobs {
namespace {

bool IsH264(const std::string &id)
{
	return id.find("h264") != std::string::npos || id == "obs_qsv11_v2" || id == "obs_x264";
}

std::mutex g_mutex;
std::vector<std::pair<std::string, obs_weak_encoder_t *>> g_pool;

/* under g_mutex: the living encoder with this key (new reference) */
obs_encoder_t *Find(const std::string &key)
{
	obs_encoder_t *found = nullptr;
	for (auto it = g_pool.begin(); it != g_pool.end();) {
		obs_encoder_t *e = obs_weak_encoder_get_encoder(it->second);
		if (!e) {
			obs_weak_encoder_release(it->second);
			it = g_pool.erase(it);
			continue;
		}
		if (!found && it->first == key)
			found = e;
		else
			obs_encoder_release(e);
		++it;
	}
	return found;
}

void Keep(const std::string &key, obs_encoder_t *e)
{
	g_pool.push_back({key, obs_encoder_get_weak_encoder(e)});
}

} // namespace

std::string ResolvedVideo::Key() const
{
	return "v|" + id + "|" + rateControl + "|" + std::to_string(kbps) + "|" +
	       /* the quality value matters for CQP only */
	       (rateControl == "CQP" ? std::to_string(quality) : std::string("-")) + "|" + preset +
	       "|" + std::to_string(keyintFrames) + "|" + (repeatHeaders ? "ts" : "flv");
}

ResolvedVideo ResolveVideo(const VideoEncoderParams &p)
{
	ResolvedVideo r;
	if (!p.encoder.empty() && FindEncoder(p.encoder) && EncoderRegistered(p.encoder.c_str()))
		r.id = p.encoder;
	if (r.id.empty())
		r.id = p.preferNvenc && EncoderRegistered("obs_nvenc_h264_tex") ? "obs_nvenc_h264_tex" : "obs_x264";
	r.family = FindEncoder(r.id)->family;
	r.rateControl = p.rateControl;
	if (r.rateControl != "CBR" && r.rateControl != "VBR" && r.rateControl != "CQP")
		r.rateControl = "CBR";
	const auto presets = EncoderPresets(r.family);
	r.preset = presets.front().first;
	for (const auto &pr : presets)
		if (pr.first == p.preset)
			r.preset = p.preset;
	r.kbps = std::max(100u, p.kbps);
	r.quality = p.quality;
	r.keyintFrames = std::max(1u, p.keyintFrames);
	r.repeatHeaders = p.repeatHeaders;
	return r;
}

obs_encoder_t *AcquireVideoEncoder(const VideoEncoderParams &p, const char *name, ResolvedVideo *used, bool *shared)
{
	if (!p.encoder.empty() && !(FindEncoder(p.encoder) && EncoderRegistered(p.encoder.c_str())))
		blog(LOG_WARNING, "[MyOBS] encoder %s not available, choosing automatically", p.encoder.c_str());
	const ResolvedVideo r = ResolveVideo(p);
	if (used)
		*used = r;
	/* another picture (an input of its own) never shares the program's encoder; an exclusive one shares with nobody */
	static std::atomic<uint64_t> own{0};
	const std::string key = r.Key() + (p.video ? "|video" + std::to_string((uintptr_t)p.video) : std::string()) +
				(p.exclusive ? "|own" + std::to_string(++own) : std::string());
	std::lock_guard<std::mutex> lock(g_mutex);
	if (obs_encoder_t *e = Find(key)) {
		if (shared)
			*shared = true;
		blog(LOG_INFO, "[MyOBS] video encoder shared: %s", key.c_str());
		return e;
	}
	if (shared)
		*shared = false;

	const std::string &family = r.family;
	const std::string &rc = r.rateControl;
	obs_data_t *vs = obs_data_create();
	obs_data_set_int(vs, "bitrate", r.kbps);
	obs_data_set_int(vs, "max_bitrate", r.kbps * 3 / 2);
	if (IsH264(r.id))
		obs_data_set_string(vs, "profile", "high");
	if (r.repeatHeaders)
		obs_data_set_bool(vs, "repeat_headers", true);
	const std::string keyint = std::to_string(r.keyintFrames);
	if (family == "nvenc") {
		obs_data_set_string(vs, "rate_control", rc.c_str());
		obs_data_set_int(vs, "cqp", r.quality);
		obs_data_set_int(vs, "bf", 0);
		obs_data_set_string(vs, "preset", r.preset.c_str());
		obs_data_set_string(vs, "opts", ("keyint=" + keyint).c_str());
	} else if (family == "amf") {
		obs_data_set_string(vs, "rate_control", rc.c_str());
		obs_data_set_int(vs, "cqp", r.quality);
		obs_data_set_int(vs, "bf", 0);
		obs_data_set_string(vs, "preset", r.preset.c_str());
		obs_data_set_string(vs, "ffmpeg_opts", ("keyint=" + keyint).c_str());
	} else if (family == "qsv") {
		/* QSV takes the key frame interval in whole seconds only */
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		const double fps = ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 50.0;
		obs_data_set_string(vs, "rate_control", rc.c_str());
		obs_data_set_int(vs, "cqp", r.quality);
		obs_data_set_int(vs, "qpi", r.quality);
		obs_data_set_int(vs, "qpp", r.quality);
		obs_data_set_int(vs, "qpb", r.quality);
		obs_data_set_int(vs, "bframes", 0);
		obs_data_set_string(vs, "target_usage", r.preset.c_str());
		obs_data_set_int(vs, "keyint_sec", std::max<int64_t>(1, (int64_t)(r.keyintFrames / fps + 0.5)));
	} else {
		obs_data_set_string(vs, "rate_control", rc == "CQP" ? "CRF" : rc.c_str());
		obs_data_set_int(vs, "crf", r.quality);
		obs_data_set_int(vs, "bf", 0);
		obs_data_set_string(vs, "preset", r.preset.c_str());
		obs_data_set_string(vs, "x264opts",
				    ("keyint=" + keyint + " min-keyint=" + keyint + " bframes=0 scenecut=0").c_str());
	}
	obs_encoder_t *e = obs_video_encoder_create(r.id.c_str(), name, vs, nullptr);
	obs_data_release(vs);
	if (!e)
		return nullptr;
	obs_encoder_set_video(e, p.video ? p.video : obs_get_video());
	Keep(key, e);
	return e;
}

obs_encoder_t *AcquireAudioEncoder(size_t mix, uint32_t kbps, bool adts, const char *name, bool *shared)
{
	if (!kbps)
		kbps = 160;
	const std::string key = "a|" + std::to_string(mix) + "|" + std::to_string(kbps) + "|" + (adts ? "adts" : "raw");
	std::lock_guard<std::mutex> lock(g_mutex);
	if (obs_encoder_t *e = Find(key)) {
		if (shared)
			*shared = true;
		return e;
	}
	if (shared)
		*shared = false;
	obs_data_t *as = obs_data_create();
	obs_data_set_int(as, "bitrate", kbps);
	if (adts)
		obs_data_set_bool(as, "set_to_ADTS", true);
	obs_encoder_t *e = obs_audio_encoder_create("ffmpeg_aac", name, as, mix, nullptr);
	obs_data_release(as);
	if (!e)
		return nullptr;
	obs_encoder_set_audio(e, obs_get_audio());
	Keep(key, e);
	return e;
}

} // namespace myobs
