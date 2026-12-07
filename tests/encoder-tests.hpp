/* MyOBS Encoder in the engine: its files in the «Клип» input, and the clip source swap.
 * Included by myobs-tests.cpp inside its anonymous namespace (uses Check, OnFrame, g_codes, g_mutex, kW, kH,
 * ReadClipCodes, MakeSoundInput).
 *
 *   1. a camera-like source (long GOP 60 with B-frames, not the working codec) encoded with in..out by the
 *      Encoder's engine: every frame of the range, in order, nothing else; the clip reports a key frame
 *      every 10 frames;
 *   2. the result plays in myobs-clip with an instant jump to a frame (frames from the seek to the
 *      wanted frame on the program, against the source file);
 *   3. the source swap: never while the clip is on air or in an overlay (waits, the clip plays on untouched),
 *      done by itself when it leaves the air; in / out recomputed, every other setting kept. */
#pragma once
/* needs (included at the top of myobs-tests.cpp): clipswap.hpp, media.hpp, synth.hpp, transcode.hpp */

namespace enctest {

std::string Path(const char *name)
{
	char *dir = os_get_executable_path_ptr("");
	const std::string p = std::string(dir ? dir : "") + name;
	bfree(dir);
	return p;
}

void Wait(int ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/* program frames from the call of `act` until the clip shows frame code `want` (-1: never within 1.5 s) */
int FramesUntil(const std::function<void()> &act, int want)
{
	size_t mark;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		mark = g_codes.size();
	}
	act();
	for (int i = 0; i < 75; i++) {
		Wait(20);
		std::lock_guard<std::mutex> lock(g_mutex);
		for (size_t k = mark; k < g_codes.size(); k++)
			if (g_codes[k] == want)
				return (int)(k - mark);
	}
	return -1;
}

void Run()
{
	if (!obs_source_get_display_name("myobs_clip"))
		return;
	/* 1. a source as cameras write it: long GOP with B-frames, its frame numbers in the picture */
	const std::string src = Path("encoder-camera.mp4");
	const std::string out = Path("encoder-camera_work.mp4"); /* the working file by default: AAC in MP4 (0.13) */
	myobs::enc::SynthOptions o;
	o.width = (int)kW;
	o.height = (int)kH;
	o.fpsNum = 30;
	o.fpsDen = 1;
	o.seconds = 6.0;
	o.interlaced = false;
	o.dropEvery = 0;
	o.audioRate = 48000;
	o.container = "mp4";
	o.gop = 60;
	o.bframes = 2;
	std::string err;
	Check(myobs::enc::MakeSynthetic(src, o, &err), "encoder: camera-like source written " + err);
	const myobs::enc::MediaInfo sm = myobs::enc::Probe(src);
	std::printf("  [encoder] source: %s, gop %d, B %d\n", myobs::enc::VideoSummary(sm).c_str(), sm.gop, sm.bframes);
	Check(!myobs::enc::IsWorkingCodec(sm), "encoder: the source is not in the working codec (GOP 60, B-frames)");
	const long long in = 30, last = 149; /* 120 frames */
	myobs::enc::Job job;
	job.input = src;
	job.output = out;
	job.inFrame = in;
	job.outFrame = last;
	const myobs::enc::Result r = myobs::enc::Transcode(job, myobs::enc::Settings());
	std::printf("  [encoder] %s: %lld frames, %s %s\n", r.ok ? "done" : "failed", (long long)r.frames, r.encoder.c_str(), r.error.c_str());
	Check(r.ok, "encoder: the range encoded");
	const std::vector<int> codes = ReadClipCodes(out);
	bool exact = codes.size() == (size_t)(last - in + 1);
	for (size_t i = 0; exact && i < codes.size(); i++)
		exact = codes[i] == (int)(in + (long long)i);
	Check(exact, "encoder: the file holds frames " + std::to_string(in) + ".." + std::to_string(last) + " exactly (" +
			     std::to_string(codes.size()) + " frames, first " + std::to_string(codes.empty() ? -1 : codes.front()) + ", last " +
			     std::to_string(codes.empty() ? -1 : codes.back()) + ")");
	Check(myobs::enc::IsWorkingCodec(myobs::enc::Probe(out)), "encoder: the result is in the working codec");

	/* 2. instant seeking in the «Клип» input: the result against the source */
	video_scale_info conv = {};
	conv.format = VIDEO_FORMAT_I420;
	conv.width = kW;
	conv.height = kH;
	conv.range = VIDEO_RANGE_PARTIAL;
	conv.colorspace = VIDEO_CS_709;
	obs_add_raw_video_callback(&conv, OnFrame, nullptr);
	auto makeClip = [](const std::string &file, const char *name) {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "file", file.c_str());
		obs_data_set_int(s, "offair", 0);
		obs_data_set_bool(s, "loop", true);
		obs_source_t *c = obs_source_create_private("myobs_clip", name, s);
		obs_data_release(s);
		return c;
	};
	obs_source_t *work = makeClip(out, "Encoded clip");
	obs_source_t *camera = makeClip(src, "Camera clip");
	obs_source_t *other = MakeSoundInput(12, 0.0);
	{
		myobs::Switcher sw;
		const int a = sw.AddInput(other, "other");
		const int b = sw.AddInput(work, "encoded");
		const int c = sw.AddInput(camera, "camera");
		for (int i = 0; i < 100 && !(myobs::clip::Get(work).ok && myobs::clip::Get(camera).ok); i++)
			Wait(20);
		const myobs::clip::Info wi = myobs::clip::Get(work);
		std::printf("  [encoder] the clip: %lld frames, %.3f fps, key frame every %d\n", wi.count, wi.fps, wi.gop);
		Check(wi.ok && wi.count == last - in + 1 && wi.gop == 10, "encoder: the clip reads the file: " + std::to_string(wi.count) +
										     " frames, key frame every " + std::to_string(wi.gop));
		auto toAir = [&](int input) {
			sw.SetPreview(input);
			sw.Cut();
			for (int i = 0; i < 100 && (sw.PendingRequests() || sw.Transitioning()); i++)
				Wait(10);
			Wait(300);
		};
		/* paused on air: every seek shows its frame and stays */
		auto seekLatency = [&](obs_source_t *clip, int input, long long base) {
			toAir(input);
			obs_source_media_play_pause(clip, true);
			Wait(200);
			int worst = 0;
			std::string list;
			for (long long target : {77LL, 12LL, 101LL, 55LL, 3LL, 118LL}) {
				const int n = FramesUntil([&]() { myobs::clip::SeekFrame(clip, target); }, (int)(base + target));
				list += std::to_string(target) + ":" + std::to_string(n) + " ";
				worst = n < 0 ? 1000 : std::max(worst, n);
				Wait(150);
			}
			obs_source_media_play_pause(clip, false);
			std::printf("  [encoder] seek -> frame on the program (frames): %s\n", list.c_str());
			return worst;
		};
		const int encoded = seekLatency(work, b, in);
		const int original = seekLatency(camera, c, 0);
		std::printf("  [encoder] the slowest jump: encoded %d frames, camera source %d frames\n", encoded, original);
		/* the floor of this measurement is 3 program frames (the seek is asked for and the frame is looked for
		 * on the next ticks), so 3 is «at once» and a loaded CI machine may add one. What the test really says
		 * is that the working codec jumps while the long-GOP source does not: the source must be slower. */
		Check(encoded <= 4 && original > encoded,
		      "encoder: the encoded clip jumps to any frame at once (at most " + std::to_string(encoded) +
			      " program frames; the source: " + std::to_string(original) + ")");

		/* 3. the swap: the camera clip (in 40, out 99, loop, «keep playing» off air) gets the encoded file */
		obs_data_t *cs = obs_data_create();
		obs_data_set_int(cs, "in_frame", 40);
		obs_data_set_int(cs, "out_frame", 99);
		obs_data_set_int(cs, "offair", 0);
		obs_source_update(camera, cs);
		obs_data_release(cs);
		toAir(c);
		const myobs::clipswap::Range rr = myobs::clipswap::Remap(40, 99, 30.0, r.segStart, r.segEnd, 30.0, r.frames);
		Check(rr.in == 10 && rr.out == 69, "swap: in / out recomputed for the new file (40..99 -> " + std::to_string(rr.in) + ".." +
							      std::to_string(rr.out) + ")");
		const myobs::clipswap::Range r60 = myobs::clipswap::Remap(40, 99, 30.0, 1.0, 5.0, 60.0, 240);
		Check(r60.in == 20 && r60.out == 139, "swap: in / out recomputed at another rate (" + std::to_string(r60.in) + ".." +
							      std::to_string(r60.out) + ")");
		const myobs::clipswap::Range rAll = myobs::clipswap::Remap(30, 149, 30.0, 1.0, 5.0, 30.0, 120);
		Check(rAll.in == 0 && rAll.out == -1, "swap: the whole encoded range = the whole new file");
		myobs::clipswap::Pending pending;
		const bool now = pending.Request(camera, out, rr, &sw, c, "camera");
		auto file = [](obs_source_t *s) {
			obs_data_t *d = obs_source_get_settings(s);
			const std::string f = obs_data_get_string(d, "file");
			obs_data_release(d);
			return f;
		};
		Check(!now && pending.Count() == 1 && file(camera) == src, "swap: the clip on air is not touched (the swap waits)");
		auto index = [&](obs_source_t *s) { return s == camera ? c : s == work ? b : -1; };
		Wait(500);
		Check(pending.Poll(&sw, index).empty() && file(camera) == src, "swap: still on air - still waiting");
		const myobs::clip::Info ci = myobs::clip::Get(camera);
		Check(ci.playing && ci.onAir && ci.gop > 10, "swap: the clip on air plays on with its own file (key frame every " +
								     std::to_string(ci.gop) + ")");
		/* in an overlay: busy too */
		toAir(a);
		sw.OverlaySetInput(0, c);
		sw.OverlayShow(0);
		Wait(400);
		Check(pending.Poll(&sw, index).empty() && file(camera) == src, "swap: the clip in an overlay is not touched");
		sw.OverlayHide(0);
		Wait(800);
		const auto done = pending.Poll(&sw, index);
		obs_data_t *d = obs_source_get_settings(camera);
		const long long newIn = obs_data_get_int(d, "in_frame"), newOut = obs_data_get_int(d, "out_frame");
		const bool loop = obs_data_get_bool(d, "loop");
		obs_data_release(d);
		Check(done.size() == 1 && file(camera) == out && newIn == 10 && newOut == 69 && loop,
		      "swap: done by itself once the clip left the air (file swapped, in " + std::to_string(newIn) + ", out " +
			      std::to_string(newOut) + ", loop kept)");
		for (int i = 0; i < 100 && myobs::clip::Get(camera).gop != 10; i++)
			Wait(20);
		Check(myobs::clip::Get(camera).gop == 10, "swap: the clip plays the new file (key frame every 10)");
		Check(os_file_exists(src.c_str()), "swap: the old file is not deleted");
		/* a free clip: at once */
		toAir(a);
		Check(pending.Request(work, out, myobs::clipswap::Range{5, 50}, &sw, b, "encoded") && pending.Count() == 0,
		      "swap: a clip off air is swapped at once");
	}
	obs_remove_raw_video_callback(OnFrame, nullptr);
	obs_source_release(work);
	obs_source_release(camera);
	obs_source_release(other);
}

} // namespace enctest
