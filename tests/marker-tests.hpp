/* The crash test's marker input (core/marker.hpp): the code bar read back at any size, after noise and a
 * colour change; a mix of two markers never reads as a third; the tone and its gaps found; the input itself
 * gives moving frame numbers through the engine and the switcher, and a FADE between two markers shows only
 * those two (or nothing readable), never a wrong id.
 *
 * Included by myobs-tests.cpp inside its anonymous namespace (uses Check, ReadSource, kW, kH). */
namespace markertest {

namespace mk = myobs::marker;

std::vector<uint8_t> Picture(int w, int h, uint32_t id, uint32_t frame)
{
	std::vector<uint8_t> p((size_t)w * h * 4);
	mk::Draw(p.data(), w, h, w * 4, id, frame);
	return p;
}

/* nearest-neighbour + box downscale to w2 x h2 (a multiview tile) */
std::vector<uint8_t> Scale(const std::vector<uint8_t> &src, int w, int h, int w2, int h2)
{
	std::vector<uint8_t> d((size_t)w2 * h2 * 4);
	for (int y = 0; y < h2; y++)
		for (int x = 0; x < w2; x++) {
			const int x0 = x * w / w2, x1 = std::max(x0 + 1, (x + 1) * w / w2);
			const int y0 = y * h / h2, y1 = std::max(y0 + 1, (y + 1) * h / h2);
			for (int c = 0; c < 4; c++) {
				int sum = 0, n = 0;
				for (int yy = y0; yy < y1; yy++)
					for (int xx = x0; xx < x1; xx++, n++)
						sum += src[((size_t)yy * w + xx) * 4 + c];
				d[((size_t)y * w2 + x) * 4 + c] = (uint8_t)(sum / n);
			}
		}
	return d;
}

void Cpu()
{
	std::printf("\n== test marker (CPU) ==\n");
	bool allSizes = true;
	const int sizes[][2] = {{1920, 1080}, {1280, 720}, {3840, 2160}, {1080, 1920}, {640, 360}};
	for (auto &s : sizes)
		for (uint32_t frame : {0u, 1u, 29u, 123456u, 0xFFFFFFu}) {
			const auto p = Picture(s[0], s[1], 7, frame);
			mk::Code c;
			if (!mk::Decode(p.data(), s[0], s[1], s[0] * 4, false, c) || c.id != 7 || c.frame != frame)
				allSizes = false;
		}
	Check(allSizes, "marker: id and frame read back at 1080p, 720p, 4K, vertical, 360p");

	const auto big = Picture(1920, 1080, 200, 4242);
	const auto tile = Scale(big, 1920, 1080, 240, 135);
	mk::Code c;
	Check(mk::Decode(tile.data(), 240, 135, 240 * 4, false, c) && c.id == 200 && c.frame == 4242,
	      "marker: read in a 240x135 multiview tile");

	/* noise ±20 and a darker, lower-contrast picture (a colour correction): still read */
	std::vector<uint8_t> noisy = big;
	std::mt19937 rng(5);
	std::uniform_int_distribution<int> nd(-20, 20);
	for (size_t i = 0; i < noisy.size(); i++)
		if (i % 4 != 3)
			noisy[i] = (uint8_t)std::clamp((int)(noisy[i] * 0.55 + 30) + nd(rng), 0, 255);
	Check(mk::Decode(noisy.data(), 1920, 1080, 1920 * 4, false, c) && c.id == 200 && c.frame == 4242,
	      "marker: read through noise and a darker, flatter grade");

	/* RGBA order */
	std::vector<uint8_t> rgba = big;
	for (size_t i = 0; i < rgba.size(); i += 4)
		std::swap(rgba[i], rgba[i + 2]);
	Check(mk::Decode(rgba.data(), 1920, 1080, 1920 * 4, true, c) && c.id == 200, "marker: read from RGBA pictures");

	/* every 50/50 .. 90/10 mix of two markers: either fails or reads one of the two, never a third */
	int wrong = 0, read = 0;
	for (uint32_t a = 0; a < 12; a++)
		for (int pct : {10, 30, 50, 70, 90}) {
			const auto pa = Picture(640, 360, a, 1000 + a * 77);
			const auto pb = Picture(640, 360, a + 13, 9000 + a * 31);
			std::vector<uint8_t> m(pa.size());
			for (size_t i = 0; i < m.size(); i++)
				m[i] = (uint8_t)((pa[i] * pct + pb[i] * (100 - pct)) / 100);
			if (mk::Decode(m.data(), 640, 360, 640 * 4, false, c)) {
				read++;
				const bool isA = c.id == a && c.frame == 1000 + a * 77, isB = c.id == a + 13 && c.frame == 9000 + a * 31;
				if (!isA && !isB)
					wrong++;
			}
		}
	Check(wrong == 0, "marker: a fade between two markers never reads as a wrong id or frame (" + std::to_string(read) +
				  " of 60 mixes read, " + std::to_string(wrong) + " wrong)");
	{ /* a picture mixed of two frames in time (40 % of 100, 60 % of 101) is told as such */
		const auto pa = Picture(640, 360, 4, 100), pb = Picture(640, 360, 4, 101);
		std::vector<uint8_t> m(pa.size());
		for (size_t i = 0; i < m.size(); i++)
			m[i] = (uint8_t)((pa[i] * 40 + pb[i] * 60) / 100);
		float w = 0;
		const bool blend = mk::BlendOf(m.data(), 640, 360, 640 * 4, false, 4, 100, 101, &w);
		const bool notOther = !mk::BlendOf(m.data(), 640, 360, 640 * 4, false, 4, 200, 201, nullptr);
		Check(blend && std::fabs(w - 0.4f) < 0.08f && notOther, "marker: a mix of frames 100 and 101 found (weight " + std::to_string(w) + ")");
	}
	std::vector<uint8_t> flat((size_t)640 * 360 * 4, 128);
	Check(!mk::Decode(flat.data(), 640, 360, 640 * 4, false, c), "marker: a plain picture is no marker");

	/* the tone: each of the 32 pitches found; a gap every second found to 2 ms */
	bool tones = true;
	for (uint32_t id = 0; id < 32; id++) {
		std::vector<float> s(4800);
		for (size_t i = 0; i < s.size(); i++)
			s[i] = 0.25f * (float)std::sin(2.0 * 3.141592653589793 * mk::ToneHz(id) * (double)i / 48000.0);
		if (mk::DetectTone(s.data(), s.size(), 48000) != (int)id)
			tones = false;
	}
	Check(tones, "marker: all 32 tones told apart");
	std::vector<float> silence(4800, 0.0f);
	Check(mk::DetectTone(silence.data(), silence.size(), 48000) == -1, "marker: silence is no tone");
	{
		std::vector<float> s(48000 * 3);
		double ph = 0;
		for (size_t i = 0; i < s.size(); i++) {
			const bool gap = ((i + 12000) % 48000) < (size_t)mk::kGapSamples;
			s[i] = gap ? 0.0f : 0.25f * (float)std::sin(ph);
			ph += 2.0 * 3.141592653589793 * 700.0 / 48000.0;
		}
		size_t g[8];
		const size_t n = mk::FindGaps(s.data(), s.size(), 48000, g, 8);
		bool exact = n == 3;
		for (size_t i = 0; i < n; i++) {
			const long long want = 36000 + 48000 * (long long)i;
			if (std::llabs((long long)g[i] - want) > 96)
				exact = false;
		}
		Check(exact, "marker: the sound's sync gaps found to 2 ms (" + std::to_string(n) + " of 3)");
	}
}

struct SoundTap {
	std::mutex m;
	std::vector<float> s;
	static void Cb(void *p, obs_source_t *, const audio_data *a, bool muted)
	{
		SoundTap *t = (SoundTap *)p;
		if (muted || !a->data[0])
			return;
		std::lock_guard<std::mutex> l(t->m);
		const float *f = (const float *)a->data[0];
		t->s.insert(t->s.end(), f, f + a->frames);
	}
};

/* frames read from `s` for `ms`: decoded codes (id, frame) in order */
std::vector<mk::Code> Watch(obs_source_t *s, int ms, int &unread)
{
	std::vector<mk::Code> out;
	unread = 0;
	const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	while (std::chrono::steady_clock::now() < end) {
		uint32_t stride = 0, w = obs_source_get_width(s), h = obs_source_get_height(s);
		if (!w || !h) {
			w = kW;
			h = kH;
		}
		const std::vector<uint8_t> img = ReadSource(s, w, h, stride);
		mk::Code c;
		if (!img.empty() && mk::Decode(img.data(), (int)w, (int)h, (int)stride, true, c))
			out.push_back(c);
		else
			unread++;
		std::this_thread::sleep_for(std::chrono::milliseconds(15));
	}
	return out;
}

void Run()
{
	mk::RegisterSource();
	if (!obs_source_get_display_name(mk::kSourceId)) {
		Check(false, "marker input registered (myobs_marker)");
		return;
	}
	auto make = [](int id) {
		obs_data_t *st = obs_data_create();
		obs_data_set_int(st, "id", id);
		obs_data_set_int(st, "width", 1280);
		obs_data_set_int(st, "height", 720);
		obs_source_t *s = obs_source_create_private(mk::kSourceId, ("marker " + std::to_string(id)).c_str(), st);
		obs_data_release(st);
		return s;
	};
	obs_source_t *a = make(3), *b = make(9);
	obs_source_inc_showing(a);
	SoundTap tap;
	obs_source_add_audio_capture_callback(a, SoundTap::Cb, &tap);
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	int unread = 0;
	std::vector<mk::Code> got = Watch(a, 2500, unread);
	bool rightId = !got.empty(), forward = true;
	for (size_t i = 0; i < got.size(); i++) {
		rightId = rightId && got[i].id == 3;
		if (i && got[i].frame < got[i - 1].frame)
			forward = false;
	}
	const uint32_t span = got.size() > 1 ? got.back().frame - got.front().frame : 0;
	Check(rightId && got.size() > 20, "marker input: its id read from the engine's picture (" + std::to_string(got.size()) +
						   " read, " + std::to_string(unread) + " not)");
	Check(forward && span > 30, "marker input: frame numbers move forward (" + std::to_string(span) + " frames in 2.5 s)");
	obs_source_remove_audio_capture_callback(a, SoundTap::Cb, &tap);
	{
		std::lock_guard<std::mutex> l(tap.m);
		double level = 0;
		const size_t n = std::min<size_t>(tap.s.size(), 4800);
		const int tone = n ? mk::DetectTone(tap.s.data() + (tap.s.size() - n), n, 48000, &level) : -1;
		Check(tone == 3, "marker input: its tone in the sound (" + std::to_string(tone) + ", RMS " + std::to_string(level) + ")");
		size_t g[8];
		const size_t gaps = mk::FindGaps(tap.s.data(), tap.s.size(), 48000, g, 8);
		Check(gaps >= 1, "marker input: the sync gap every second (" + std::to_string(gaps) + " in " +
					 std::to_string(tap.s.size() / 48) + " ms)");
	}
	obs_source_dec_showing(a);

	/* through the switcher: FADEs between the two markers - only ids 3 and 9 ever read on the program */
	{
		myobs::Switcher sw;
		sw.AddInput(a, "Marker 3");
		sw.AddInput(b, "Marker 9");
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		int bad = 0, reads = 0, unreadAll = 0;
		std::set<uint32_t> seen;
		for (int t = 0; t < 6; t++) {
			sw.SetPreview(t % 2 ? 0 : 1);
			sw.Fade(400);
			const std::vector<mk::Code> codes = Watch(sw.CleanProgram(), 700, unread);
			unreadAll += unread;
			for (const mk::Code &c : codes) {
				reads++;
				seen.insert(c.id);
				if (c.id != 3 && c.id != 9)
					bad++;
			}
		}
		Check(bad == 0 && seen.count(3) && seen.count(9), "marker through 6 FADEs on the program: only the two markers (" +
				   std::to_string(reads) + " read, " + std::to_string(unreadAll) + " mid-fade, " +
				   std::to_string(bad) + " wrong)");
	}
	obs_source_release(a);
	obs_source_release(b);
}

} // namespace markertest
