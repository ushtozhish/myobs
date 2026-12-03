/* Network inputs and outputs: SRT output (MPEG-TS over SRT to a local libsrt listener: picture and
 * sound PIDs, sequence headers at every key frame, one encoder with the recording), SRT loopback (our
 * SRT output -> our «+ SRT» input in the same engine, both directions: frames and sound arrive and keep
 * coming, the input reconnects by itself), NDI frame path (CPU) and NDI loopback through our NDI input
 * when the NDI runtime is installed (skipped with a clear line otherwise). Included by myobs-tests.cpp. */

/* (its includes are at the top of myobs-tests.cpp: this file is read inside its namespace) */

/* ---- NDI frame path (no NDI needed) ---- */
void TestNdiFramePath()
{
	/* NV12 640x4 with padded lines (stride 704, UV plane not right after Y) -> one buffer, stride 704 */
	const uint32_t w = 640, h = 4, stride = 704;
	std::vector<uint8_t> y(stride * h), uv(stride * h / 2);
	for (uint32_t r = 0; r < h; r++)
		for (uint32_t x = 0; x < w; x++)
			y[r * stride + x] = (uint8_t)(r * 10 + x % 7);
	for (uint32_t r = 0; r < h / 2; r++)
		for (uint32_t x = 0; x < w; x++)
			uv[r * stride + x] = (uint8_t)(200 + r + x % 3);
	std::vector<uint8_t> out;
	const uint32_t s = myobs::ndiframe::PackNv12(y.data(), stride, uv.data(), stride, w, h, out);
	bool ok = s == stride && out.size() == (size_t)stride * (h + h / 2);
	for (uint32_t r = 0; ok && r < h; r++)
		ok = std::memcmp(out.data() + r * s, y.data() + r * stride, w) == 0;
	for (uint32_t r = 0; ok && r < h / 2; r++)
		ok = std::memcmp(out.data() + (h + r) * s, uv.data() + r * stride, w) == 0;
	Check(ok, "NDI frame path: NV12 planes packed one after the other with one line stride");
	/* tight lines (stride = width) */
	std::vector<uint8_t> y2(w * h, 16), uv2(w * h / 2, 128);
	const uint32_t s2 = myobs::ndiframe::PackNv12(y2.data(), w, uv2.data(), w, w, h, out);
	Check(s2 == w && out.size() == (size_t)w * h * 3 / 2 && out[0] == 16 && out[(size_t)w * h] == 128,
	      "NDI frame path: tight NV12 kept as it is");
	/* I420: U and V at half stride */
	std::vector<uint8_t> u(stride / 2 * h / 2, 90), v(stride / 2 * h / 2, 160);
	const uint32_t s3 = myobs::ndiframe::PackI420(y.data(), stride, u.data(), stride / 2, v.data(), stride / 2, w, h, out);
	Check(s3 == stride && out[(size_t)stride * h] == 90 && out[(size_t)stride * h + stride / 2 * h / 2] == 160,
	      "NDI frame path: I420 planes Y, U, V");
	/* sound: two float planes -> channel after channel, stride = frames * 4 bytes */
	std::vector<float> l(480, 0.25f), rr(480, -0.5f);
	const uint8_t *planes[2] = {(const uint8_t *)l.data(), (const uint8_t *)rr.data()};
	std::vector<float> packed;
	const int cs = myobs::ndiframe::PackPlanarFloat(planes, 2, 480, packed);
	Check(cs == 480 * 4 && packed.size() == 960 && packed[0] == 0.25f && packed[480] == -0.5f,
	      "NDI frame path: sound planes packed with one channel stride");
	/* time code: 100 ns units, the same for picture and sound of one moment */
	Check(myobs::ndiframe::Timecode(1'000'000'000ULL, 5) == 10'000'005, "NDI frame path: time code in 100 ns units with the time-of-day offset");
}

/* ---- NDI: sound and picture by one clock (10 minutes of engine time, simulated, no NDI needed) ----
 * The engine as libobs runs it: frames every frame_time (1e9 * den / num, truncated) with a frame now and
 * then rendered late (its time stamp skips one frame), sound packets of 1024 samples whose time stamps advance
 * by audio_frames_to_ns (truncated), both handed to the output with a jitter of their own (0–15 ms) in time
 * order. The NDI output turns both into time codes with Timecode(): the meter must see sound and picture
 * within one frame of each other after 10 minutes, without any build-up. The control: picture time codes
 * synthesized from when frames were sent and sound counted in samples of a sound card 0.02 % slow - the
 * meter must see that drift (it would show in «Аналитика»). */
inline void SimulateNdiAv(bool oneClock, myobs::ndiframe::AvSyncMeter &meter)
{
	const uint64_t num = 30000, den = 1001, rate = 48000, chunk = 1024;
	const uint64_t frameNs = 1'000'000'000ULL * den / num;
	const uint64_t chunkNs = chunk * 1'000'000'000ULL / rate;
	const uint64_t t0 = 5'000'000'000ULL, minutes = 10;
	const uint64_t endNs = t0 + minutes * 60ULL * 1'000'000'000ULL;
	const int64_t offset = 17'000'000'000'000'000LL; /* the time of day, 100 ns */
	uint32_t rnd = 12345;
	auto jitter = [&rnd]() {
		rnd = rnd * 1664525u + 1013904223u;
		return (uint64_t)((rnd >> 8) % 15'000'000u); /* 0–15 ms */
	};
	uint64_t vts = t0, ats = t0 - 40'000'000ULL; /* sound 40 ms behind (the engine's sound buffering) */
	uint64_t frameNo = 0, samples = 0;
	const double cardRate = 48000.0 * 0.9998; /* the control: a sound card 0.02 % slow */
	while (vts < endNs || ats < endNs) {
		const uint64_t vSend = vts + jitter(), aSend = ats + jitter();
		if (vSend <= aSend && vts < endNs) {
			const int64_t tc = oneClock ? myobs::ndiframe::Timecode(vts, offset) : (int64_t)(vSend / 100) + offset;
			meter.Video(tc, (int64_t)(10'000'000ULL * den / num));
			frameNo++;
			vts += frameNs * ((frameNo % 997) == 0 ? 2 : 1); /* now and then a frame rendered late: skipped */
		} else {
			int64_t tc;
			if (oneClock) {
				tc = myobs::ndiframe::Timecode(ats, offset);
			} else { /* sound counted in samples from the start (the card's own clock) */
				tc = (int64_t)(t0 / 100) - 400'000 + (int64_t)((double)samples * 10'000'000.0 / rate) + offset;
			}
			meter.Audio(tc, (uint32_t)chunk, (uint32_t)rate);
			samples += chunk;
			ats = oneClock ? ats + chunkNs : t0 - 40'000'000ULL + (uint64_t)((double)samples * 1e9 / cardRate);
		}
	}
}

void TestNdiAvSync()
{
	myobs::ndiframe::AvSyncMeter good, bad;
	SimulateNdiAv(true, good);
	SimulateNdiAv(false, bad);
	const double frameMs = 1000.0 * 1001.0 / 30000.0;
	std::printf("   NDI A/V over 10 min: one clock - offset %.2f ms, drift %.3f ms (max %.3f ms); synthesized picture + counted "
		    "sound - drift %.1f ms\n",
		    good.OffsetMs(), good.DriftMs(), good.MaxDriftMs(), bad.MaxDriftMs());
	Check(good.Measured() && std::fabs(good.MaxDriftMs()) < frameMs && std::fabs(good.DriftMs()) < 2.0,
	      "NDI sound and picture: 10 minutes, time codes of one clock - apart by less than one frame, nothing builds up");
	Check(std::fabs(good.OffsetMs()) < frameMs, "NDI sound and picture: what is sent together carries time codes within one frame");
	Check(bad.Measured() && std::fabs(bad.MaxDriftMs()) > frameMs,
	      "NDI sound and picture: the meter sees the drift of a synthesized picture time code against counted sound");
}

/* ---- «Decode video on»: the graphics cards, Auto, the processor, the choice kept in the settings ---- */
void TestHwAdapters()
{
	namespace hw = myobs::hw;
	const std::vector<hw::Adapter> all = hw::Adapters(true), real = hw::Adapters();
	std::string names;
	for (const hw::Adapter &a : all)
		names += (names.empty() ? "" : "; ") + std::to_string(a.index) + " " + a.name;
	std::printf("   graphics cards (DXGI): %s; draws on #%d\n", names.empty() ? "none" : names.c_str(), hw::RenderAdapter());
#ifdef _WIN32
	Check(!all.empty(), "decode on: DXGI lists the graphics cards (" + names + ")");
#endif
	/* Auto = the card that draws (libobs' adapter), the processor = none, a card = its number */
	Check(hw::Resolve(hw::kAuto) == hw::RenderAdapter() && hw::Resolve(hw::kCpu) == -1 && hw::Resolve(1) == 1 &&
		      hw::DeviceString(hw::kAuto) == std::to_string(hw::RenderAdapter()) && hw::DeviceString(hw::kCpu).empty() &&
		      !hw::CrossesCards(hw::kAuto) && !hw::CrossesCards(hw::kCpu),
	      "decode on: Auto decodes on the card that draws (no copy between cards), the processor needs no card");
	/* the choice in a source's settings (the project keeps them), and the older check box */
	obs_data_t *s = obs_data_create();
	Check(hw::Choice(s) == hw::kAuto, "decode on: nothing set = Auto");
	obs_data_set_bool(s, "hw_decode", false);
	Check(hw::Choice(s) == hw::kCpu, "decode on: an older «decode on the graphics card» switched off = the processor");
	obs_data_set_int(s, hw::kSetting, 1);
	obs_data_t *back = obs_data_create_from_json(obs_data_get_json(s));
	Check(back && hw::Choice(back) == 1, "decode on: the chosen card is kept through the project's JSON");
	obs_data_release(back);
	obs_data_release(s);
	/* the inputs offer the choice: SRT / URL and clips */
	for (const char *id : {"myobs_net", "myobs_clip"}) {
		if (!obs_source_get_display_name(id))
			continue;
		obs_properties_t *props = obs_get_source_properties(id);
		obs_property_t *p = props ? obs_properties_get(props, hw::kSetting) : nullptr;
		const size_t n = p ? obs_property_list_item_count(p) : 0;
		Check(p && n == 2 + real.size() && obs_property_list_item_int(p, 0) == hw::kAuto && obs_property_list_item_int(p, 1) == hw::kCpu,
		      std::string("decode on: ") + id + " offers Auto, the processor and every graphics card (" + std::to_string(n) + " items)");
		Check(!props || !obs_properties_get(props, "hw_decode"), std::string("decode on: ") + id + " has no technical «D3D11VA» check box any more");
		obs_properties_destroy(props);
	}
}

/* ---- MPEG-TS parsing (what an SRT receiver gets) ---- */
struct TsReport {
	int packets = 0, syncLost = 0;
	int pmtPid = -1, videoPid = -1, audioPid = -1, videoType = 0, audioType = 0;
	int videoPes = 0, audioPes = 0, keyPes = 0, keyWithHeaders = 0;
};

inline void TsVideoPes(const std::vector<uint8_t> &pes, bool hevc, TsReport &r)
{
	if (pes.size() < 9 || pes[0] != 0 || pes[1] != 0 || pes[2] != 1)
		return;
	r.videoPes++;
	size_t i = 9 + pes[8];
	bool key = false, headers = false;
	for (; i + 4 < pes.size(); i++) {
		if (pes[i] == 0 && pes[i + 1] == 0 && pes[i + 2] == 1) {
			const uint8_t b = pes[i + 3];
			const int type = hevc ? (b >> 1) & 0x3f : b & 0x1f;
			if (hevc ? (type == 19 || type == 20 || type == 21) : type == 5)
				key = true;
			if (hevc ? type == 33 : type == 7)
				headers = true;
			i += 2;
		}
	}
	if (key) {
		r.keyPes++;
		if (headers)
			r.keyWithHeaders++;
	}
}

inline TsReport ParseTs(const std::vector<uint8_t> &ts)
{
	TsReport r;
	std::vector<uint8_t> pes;
	bool inPes = false;
	size_t p = 0;
	while (p + 188 <= ts.size()) {
		if (ts[p] != 0x47) {
			r.syncLost++;
			p++;
			continue;
		}
		const uint8_t *k = &ts[p];
		p += 188;
		r.packets++;
		const bool pusi = (k[1] & 0x40) != 0;
		const int pid = ((k[1] & 0x1f) << 8) | k[2];
		const int afc = (k[3] >> 4) & 3;
		size_t off = 4;
		if (afc == 2)
			continue;
		if (afc == 3)
			off += 1 + k[4];
		if (off >= 188)
			continue;
		const uint8_t *pl = k + off;
		const size_t len = 188 - off;
		if (pid == 0 && pusi && r.pmtPid < 0) { /* PAT: first program */
			const uint8_t *sec = pl + 1 + pl[0];
			if (sec + 12 <= k + 188 && sec[0] == 0x00)
				r.pmtPid = ((sec[10] & 0x1f) << 8) | sec[11];
		} else if (pid == r.pmtPid && pusi && r.videoPid < 0) { /* PMT */
			const uint8_t *sec = pl + 1 + pl[0];
			if (sec + 12 > k + 188 || sec[0] != 0x02)
				continue;
			const int secLen = ((sec[1] & 0x0f) << 8) | sec[2];
			const int infoLen = ((sec[10] & 0x0f) << 8) | sec[11];
			const uint8_t *es = sec + 12 + infoLen;
			const uint8_t *end = std::min(sec + 3 + secLen - 4, k + 188);
			while (es + 5 <= end) {
				const int type = es[0];
				const int epid = ((es[1] & 0x1f) << 8) | es[2];
				const int esInfo = ((es[3] & 0x0f) << 8) | es[4];
				if ((type == 0x1b || type == 0x24) && r.videoPid < 0) {
					r.videoPid = epid;
					r.videoType = type;
				} else if ((type == 0x0f || type == 0x11 || type == 0x03 || type == 0x04 || type == 0x06) && r.audioPid < 0) {
					r.audioPid = epid;
					r.audioType = type;
				}
				es += 5 + esInfo;
			}
		} else if (pid == r.videoPid && r.videoPid >= 0) {
			if (pusi) {
				if (inPes)
					TsVideoPes(pes, r.videoType == 0x24, r);
				pes.assign(pl, pl + len);
				inPes = true;
			} else if (inPes) {
				pes.insert(pes.end(), pl, pl + len);
			}
		} else if (pid == r.audioPid && r.audioPid >= 0 && pusi) {
			r.audioPes++;
		}
	}
	return r;
}

#ifdef MYOBS_TEST_SRT
/* a local SRT listener (libsrt) that keeps what it receives */
struct SrtListener {
	std::atomic<bool> stop{false};
	std::atomic<int> accepted{0};
	std::mutex m;
	std::vector<uint8_t> data;
	std::string streamid;
	std::thread thread;

	bool Start(int port, const std::string &passphrase)
	{
		SRTSOCKET l = srt_create_socket();
		const int latency = 120, yes = 1;
		srt_setsockflag(l, SRTO_LATENCY, &latency, sizeof(latency));
		srt_setsockflag(l, SRTO_RCVSYN, &yes, sizeof(yes));
		if (!passphrase.empty())
			srt_setsockflag(l, SRTO_PASSPHRASE, passphrase.c_str(), (int)passphrase.size());
		sockaddr_in sa = {};
		sa.sin_family = AF_INET;
		sa.sin_port = htons((uint16_t)port);
		sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (srt_bind(l, (sockaddr *)&sa, sizeof(sa)) == SRT_ERROR || srt_listen(l, 1) == SRT_ERROR) {
			std::printf("  SRT listener: %s\n", srt_getlasterror_str());
			srt_close(l);
			return false;
		}
		thread = std::thread([this, l]() {
			const int eid = srt_epoll_create();
			int ev = SRT_EPOLL_IN | SRT_EPOLL_ERR;
			srt_epoll_add_usock(eid, l, &ev);
			SRTSOCKET s = SRT_INVALID_SOCK;
			while (!stop && s == SRT_INVALID_SOCK) {
				SRTSOCKET rd[2];
				int n = 2;
				if (srt_epoll_wait(eid, rd, &n, nullptr, nullptr, 200, nullptr, nullptr, nullptr, nullptr) > 0)
					s = srt_accept(l, nullptr, nullptr);
			}
			srt_epoll_release(eid);
			if (s != SRT_INVALID_SOCK) {
				accepted++;
				char sid[520] = {};
				int sl = sizeof(sid) - 1;
				if (srt_getsockflag(s, SRTO_STREAMID, sid, &sl) == 0)
					streamid.assign(sid, (size_t)std::max(0, sl));
				const int timeout = 200;
				srt_setsockflag(s, SRTO_RCVTIMEO, &timeout, sizeof(timeout));
				char buf[1500];
				while (!stop) {
					const int got = srt_recvmsg(s, buf, sizeof(buf));
					if (got > 0) {
						std::lock_guard<std::mutex> lock(m);
						data.insert(data.end(), buf, buf + got);
					} else if (srt_getsockstate(s) != SRTS_CONNECTED) {
						break;
					}
				}
				srt_close(s);
			}
			srt_close(l);
		});
		return true;
	}

	void Stop()
	{
		stop = true;
		if (thread.joinable())
			thread.join();
	}
	size_t Bytes()
	{
		std::lock_guard<std::mutex> lock(m);
		return data.size();
	}
};
#endif

/* the JSON of the «+ SRT» input's statistics: one number or word */
inline double NetNumber(const std::string &json, const std::string &key)
{
	const size_t p = json.find("\"" + key + "\":");
	return p == std::string::npos ? -1.0 : std::atof(json.c_str() + p + key.size() + 3);
}

inline std::string NetWord(const std::string &json, const std::string &key)
{
	const size_t p = json.find("\"" + key + "\":\"");
	if (p == std::string::npos)
		return {};
	const size_t s = p + key.size() + 4;
	return json.substr(s, json.find('"', s) - s);
}

inline std::string NetStats(obs_source_t *src)
{
	calldata_t cd = {};
	std::string j;
	if (proc_handler_call(obs_source_get_proc_handler(src), "get_net_stats", &cd)) {
		const char *t = calldata_string(&cd, "json");
		j = t ? t : "";
	}
	calldata_free(&cd);
	return j;
}

/* SRT output to a local libsrt listener: TS with picture + sound, headers at key frames, encoder shared */
void TestSrtOutput()
{
	{
		void *opaque = nullptr;
		bool ffsrt = false;
		while (const char *name = avio_enum_protocols(&opaque, 0))
			if (std::strcmp(name, "libsrt") == 0)
				ffsrt = true;
		std::printf("  FFmpeg SRT protocol (libsrt): %s\n", ffsrt ? "built in" : "not in this FFmpeg build");
	}
#ifndef MYOBS_TEST_SRT
	std::printf("  SKIP SRT output test: libsrt not found at build time (MYOBS_SRT_LIBRARY)\n");
#else
	srt_startup();
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + "srt-record-test.mkv";
	bfree(dir);
	os_unlink(path.c_str());
	obs_source_t *src = MakeSoundInput(1, 0.1);
	SrtListener rx;
	const bool listening = rx.Start(19410, "myobs-test-pass");
	Check(listening, "SRT output: local libsrt listener on 127.0.0.1:19410");
	{
		myobs::Switcher sw;
		sw.AddInput(src, "SRT program");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		myobs::RecordSettings rs;
		rs.path = path;
		rs.videoKbps = 3000;
		myobs::Recorder rec;
		const bool recOn = rec.Start(rs);
		myobs::Streamer st;
		st.SetRetryPolicy(300, 1.5, 1000);
		myobs::StreamSettings ss;
		ss.video.encoder = rs.videoEncoder;
		ss.video.preferNvenc = rs.preferNvenc;
		ss.video.rateControl = rs.rateControl;
		ss.video.kbps = rs.videoKbps;
		ss.video.quality = rs.quality;
		ss.video.preset = rs.preset;
		ss.video.keyintFrames = rs.keyframeEvery;
		st.SetSettings(ss);
		/* as the program sends it: stream id as the key, the passphrase in its own field (not in the address) */
		const bool on = st.Start({"srt", "SRT", "srt://127.0.0.1:19410?mode=caller&latency=120000", "myobs/test", 0, "myobs-test-pass"});
		const bool rtmpOn = st.Start({"dead", "Dead", "rtmp://127.0.0.1:1/live", "k", 0});
		Check(on && rtmpOn, "SRT output: the SRT platform starts next to an RTMP one (" + st.Error() + ")");
		Check(recOn && st.VideoEncoder("srt") == rec.VideoEncoder() && st.VideoEncoder("dead") == rec.VideoEncoder(),
		      "SRT output: one video encoder for the recording, RTMP and SRT (no extra encoder for MPEG-TS)");
		bool live = false;
		double kbps = 0;
		std::string proto;
		for (int i = 0; i < 60; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			for (const myobs::StreamStatus &s : st.Status())
				if (s.id == "srt" && s.state == myobs::StreamState::Live) {
					live = true;
					kbps = std::max(kbps, s.kbps);
					proto = s.protocol;
				}
		}
		Check(proto == "SRT", "SRT output: the platform reports its protocol (SRT)");
		std::printf("  SRT output: %s, %.0f kbit/s, listener got %zu bytes, streamid «%s»\n", live ? "live" : "NOT LIVE", kbps,
			    rx.Bytes(), rx.streamid.c_str());
		Check(live && kbps > 100, "SRT output: live with a measured bitrate");
		Check(rx.accepted == 1 && rx.streamid == "myobs/test", "SRT output: the listener accepted one caller with the stream id (passphrase matched)");
		st.StopAll();
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		rec.Stop();
	}
	rx.Stop();
	std::vector<uint8_t> ts;
	{
		std::lock_guard<std::mutex> lock(rx.m);
		ts = rx.data;
	}
	const TsReport r = ParseTs(ts);
	std::printf("  TS: %d packets (sync lost %d), PMT %d, video PID %d (type 0x%02x, %d PES, %d key, %d key with headers), audio PID %d (type 0x%02x, %d PES)\n",
		    r.packets, r.syncLost, r.pmtPid, r.videoPid, r.videoType, r.videoPes, r.keyPes, r.keyWithHeaders, r.audioPid,
		    r.audioType, r.audioPes);
	Check(r.packets > 1000 && r.syncLost == 0, "SRT output: the receiver gets whole MPEG-TS packets");
	Check(r.videoPid >= 0 && (r.videoType == 0x1b || r.videoType == 0x24) && r.videoPes >= 100,
	      "SRT output: a video PID (H.264 / HEVC) with the picture (about 5 s)");
	Check(r.audioPid >= 0 && r.audioType == 0x0f && r.audioPes >= 50, "SRT output: an audio PID (AAC) with the sound");
	Check(r.keyPes >= 3 && r.keyWithHeaders == r.keyPes, "SRT output: sequence headers at every key frame (a receiver can join at any time)");
	obs_source_release(src);
#endif
}

/* our SRT output -> our «+ SRT» input, both directions, with reconnects */
void TestSrtLoopback()
{
	if (!obs_source_get_display_name("myobs_net")) {
		Check(false, "SRT loopback: the network input (myobs_net) is registered");
		return;
	}
	obs_source_t *pattern = MakeSoundInput(2, 0.2);
	auto run = [&](bool outputListens) {
		const int port = outputListens ? 19420 : 19421;
		const std::string tag = outputListens ? "SRT loopback (output listens, input calls): " : "SRT loopback (input listens, output calls): ";
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "proto", "srt");
		obs_data_set_string(s, "mode", outputListens ? "caller" : "listener");
		obs_data_set_string(s, "host", "127.0.0.1");
		obs_data_set_int(s, "port", port);
		obs_data_set_int(s, "latency", 120);
		obs_data_set_string(s, "passphrase", "loopback-secret");
		obs_data_set_string(s, "streamid", outputListens ? "" : "studio");
		obs_source_t *in = obs_source_create("myobs_net", "SRT in", s, nullptr);
		obs_data_release(s);
		{
			myobs::Switcher sw;
			sw.AddInput(pattern, "Pattern");
			sw.AddInput(in, "SRT in");
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			myobs::Streamer st;
			st.SetRetryPolicy(300, 1.5, 1000);
			myobs::StreamSettings ss;
			ss.video.keyintFrames = 15; /* the input starts at a key frame: half a second */
			ss.video.kbps = 2500;
			st.SetSettings(ss);
			const std::string url = outputListens
							? "srt://127.0.0.1:" + std::to_string(port) + "?mode=listener&latency=120000&passphrase=loopback-secret"
							: "srt://127.0.0.1:" + std::to_string(port) + "?mode=caller&latency=120000&passphrase=loopback-secret&streamid=studio";
			Check(st.Start({"loop", "Loop", url, "", 0}), tag + "the SRT output starts (" + st.Error() + ")");
			std::string j;
			double frames0 = -1, audio0 = -1;
			for (int i = 0; i < 80; i++) { /* up to 8 s to connect and decode */
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				j = NetStats(in);
				if (NetWord(j, "state") == "live" && NetNumber(j, "frames") > 30) {
					frames0 = NetNumber(j, "frames");
					audio0 = NetNumber(j, "audio_frames");
					break;
				}
			}
			std::printf("  %s%s\n", tag.c_str(), j.c_str());
			Check(frames0 > 30, tag + "the input receives and decodes the picture");
			std::this_thread::sleep_for(std::chrono::seconds(3));
			j = NetStats(in);
			const double fps = (NetNumber(j, "frames") - frames0) / 3.0;
			const double aps = (NetNumber(j, "audio_frames") - audio0) / 3.0;
			std::printf("  %s%.1f fps, %.1f sound frames/s, %s\n", tag.c_str(), fps, aps, j.c_str());
			Check(fps > 25 && fps < 35, tag + "pictures keep coming at the project rate (30 fps)");
			Check(aps > 40 && aps < 54, tag + "sound keeps coming without gaps (AAC 48 kHz: ~47 frames/s)");
			Check((int)NetNumber(j, "width") == (int)kW && (int)NetNumber(j, "height") == (int)kH,
			      tag + "the picture has the program size");
			Check(NetNumber(j, "rtt_ms") >= 0 && NetNumber(j, "kbps") > 100 && NetNumber(j, "latency_ms") >= 100,
			      tag + "SRT statistics: bitrate, RTT, latency");
			const uint32_t w = obs_source_get_width(in);
			Check(w == kW, tag + "the input shows the picture (" + std::to_string(w) + " px wide)");
			/* the sender goes away and comes back: the input connects again by itself */
			st.StopAll();
			std::this_thread::sleep_for(std::chrono::milliseconds(2500));
			const double before = NetNumber(NetStats(in), "frames");
			Check(st.Start({"loop", "Loop", url, "", 0}), tag + "the SRT output starts again");
			bool back = false;
			for (int i = 0; i < 120 && !back; i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				j = NetStats(in);
				back = NetWord(j, "state") == "live" && NetNumber(j, "frames") > before + 30;
			}
			std::printf("  %safter the sender came back: %s\n", tag.c_str(), j.c_str());
			Check(back && NetNumber(j, "reconnects") >= 1, tag + "the input reconnects by itself when the sender comes back");
			/* «input/reconnect»: the input drops the connection and makes it again */
			proc_handler_call(obs_source_get_proc_handler(in), "reconnect", nullptr);
			const double r0 = NetNumber(NetStats(in), "frames");
			bool again = false;
			for (int i = 0; i < 120 && !again; i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				j = NetStats(in);
				again = NetWord(j, "state") == "live" && NetNumber(j, "frames") > r0 + 30;
			}
			Check(again, tag + "«reconnect» connects again and the picture goes on");
			st.StopAll();
		}
		obs_source_release(in);
	};
	run(true);
	run(false);
	/* a wrong passphrase is refused (no picture from a stranger) */
	{
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "proto", "srt");
		obs_data_set_string(s, "mode", "listener");
		obs_data_set_int(s, "port", 19422);
		obs_data_set_string(s, "passphrase", "the-right-secret");
		obs_source_t *in = obs_source_create("myobs_net", "SRT locked", s, nullptr);
		obs_data_release(s);
#ifdef MYOBS_TEST_SRT
		/* a plain libsrt caller with the wrong passphrase, three times: refused every time */
		int refused = 0;
		for (int k = 0; k < 3; k++) {
			SRTSOCKET c = srt_create_socket();
			const char *wrong = "a-wrong-secret";
			srt_setsockflag(c, SRTO_PASSPHRASE, wrong, (int)std::strlen(wrong));
			sockaddr_in sa = {};
			sa.sin_family = AF_INET;
			sa.sin_port = htons(19422);
			sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			if (srt_connect(c, (sockaddr *)&sa, sizeof(sa)) == SRT_ERROR)
				refused++;
			srt_close(c);
		}
		const std::string j = NetStats(in);
		Check(refused == 3 && NetNumber(j, "frames") <= 0, "SRT input: a caller with a wrong passphrase is refused, no picture gets in");
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		Check(NetWord(NetStats(in), "state") == "listening", "SRT input: after refused callers it still listens");
#endif
		obs_source_release(in);
	}
	obs_source_release(pattern);
}

/* NDI: Program and Preview out, back in through our NDI input; recording + SRT at the same time */
void TestNdiLoopback()
{
	if (!myobs::NdiOutputs::Available()) {
		Check(false, "NDI output: the output type (myobs_ndi_output) is registered");
		return;
	}
	obs_source_t *a = MakeSoundInput(3, 0.2), *b = MakeSoundInput(4, 0.2);
	myobs::Switcher sw;
	sw.AddInput(a, "NDI A");
	sw.AddInput(b, "NDI B");
	sw.SetPreview(1);
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	myobs::NdiOutputs ndi;
	ndi.SetResolver([&sw](myobs::NdiFeed f, int index) -> obs_source_t * {
		switch (f) {
		case myobs::NdiFeed::Preview:
			return sw.InputScene(sw.Preview());
		case myobs::NdiFeed::Clean:
			return sw.CleanProgram();
		case myobs::NdiFeed::Input:
			return sw.InputScene(index);
		default:
			return nullptr;
		}
	});
	myobs::NdiOutputConfig prog{"p", "MyOBS Test Program", myobs::NdiFeed::Program, 0, 0, ""};
	const bool started = ndi.Start(prog);
	if (!started) {
		std::printf("  SKIP NDI loopback: %s (no NDI runtime on this machine); the frame path is unit-tested above\n", ndi.Error().c_str());
		Check(ndi.Error().find("NDI Runtime") != std::string::npos, "NDI output: without the runtime it says so (no crash, clear error)");
		obs_source_release(a);
		obs_source_release(b);
		return;
	}
	myobs::NdiOutputConfig prev{"v", "MyOBS Test Preview", myobs::NdiFeed::Preview, 0, -1, ""};
	myobs::NdiOutputConfig in2{"i", "MyOBS Test Input", myobs::NdiFeed::Input, 1, 1, ""};
	Check(ndi.Start(prev) && ndi.Start(in2), "NDI output: Preview (picture only) and an input (bus A) start next to Program");
	Check(!ndi.Start({"x", "MyOBS Test Program", myobs::NdiFeed::Clean, 0, 0, ""}), "NDI output: a second output with the same name is refused");
	/* our NDI input finds the program among the sources */
	obs_source_t *probe = obs_source_create("myobs_ndi", "NDI probe", nullptr, nullptr);
	std::string found;
	for (int i = 0; i < 5 && found.empty(); i++) {
		obs_properties_t *props = obs_source_properties(probe);
		obs_property_t *list = obs_properties_get(props, "ndi_name");
		for (size_t k = 0; list && k < obs_property_list_item_count(list); k++) {
			const std::string n = obs_property_list_item_string(list, k);
			if (n.find("(MyOBS Test Program)") != std::string::npos)
				found = n;
		}
		obs_properties_destroy(props);
	}
	std::printf("  NDI: program source on the network: «%s»\n", found.c_str());
	Check(!found.empty(), "NDI loopback: the program is seen as an NDI source");
	if (!found.empty()) {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "ndi_name", found.c_str());
		obs_source_update(probe, s);
		obs_data_release(s);
		const int idx = sw.AddInput(probe, "NDI back");
		(void)idx;
		uint32_t w = 0;
		for (int i = 0; i < 100 && !w; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			w = obs_source_get_width(probe);
		}
		std::this_thread::sleep_for(std::chrono::seconds(2));
		bool connected = false, tally = false;
		double fps = 0, cost = 0;
		for (const myobs::NdiOutputStatus &st : ndi.Status()) {
			std::printf("  NDI «%s»: %s, %d receiver(s), tally %s/%s, %.1f fps, %.2f ms per frame (max %.2f), %dx%d %s %s\n",
				    st.name.c_str(), st.running ? "running" : "stopped", st.connections, st.tallyProgram ? "PGM" : "-",
				    st.tallyPreview ? "PVW" : "-", st.fps, st.costMs, st.maxMs, st.width, st.height, st.format.c_str(),
				    st.error.c_str());
			if (st.id == "p") {
				connected = st.connections >= 1;
				fps = st.fps;
				cost = st.costMs;
			}
			tally = tally || st.tallyProgram || st.tallyPreview;
		}
		Check(w == kW, "NDI loopback: our NDI input shows the program picture (" + std::to_string(w) + " px wide)");
		Check(connected, "NDI loopback: the program output sees its receiver");
		Check(fps > 25 && fps < 35, "NDI output: frames at the project rate");
		Check(cost < 10.0, "NDI output: our cost per frame stays small (no render stall)");
		std::printf("  NDI tally from the receiver: %s\n", tally ? "yes" : "not reported (the input asks no tally)");
	}
	ndi.StopAll();
	Check(!ndi.AnyOn(), "NDI output: all stopped");
	obs_source_release(probe);
	obs_source_release(a);
	obs_source_release(b);
}
