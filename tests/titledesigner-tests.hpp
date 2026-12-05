/* Title Designer on the engine (myobs-tests): a title document drawn on the GPU - its In frame by frame on
 * the curve (pixels), the frame clock of the phases, Out before the overlay goes and before a CUT,
 * «title appeared / gone» triggers, data fields and rows, the «.myobstitle» file with a picture inside,
 * titles made before, Kazakh letters (not boxes). Included inside myobs-tests.cpp's namespace. */
#include "textraster.hpp"
#include "titledoc.hpp"

namespace tdtest {

namespace td = myobs::title;

obs_source_t *MakeDocTitle(const td::Doc &d, const std::function<void(obs_data_t *)> &more = {})
{
	obs_data_t *s = obs_data_create();
	myobs::TitleWriteDocument(s, d);
	if (more)
		more(s);
	obs_source_t *src = obs_source_create_private(myobs::kTitleSourceId, "designer test", s);
	obs_data_release(s);
	return src;
}

/* a red box 600 x 300 in the middle of a 1920 x 1080 canvas; fade in `inDur` (linear), fade out 0.5 s */
td::Doc BoxDoc(double inDur = 0.5)
{
	td::Doc d;
	d.w = 1920;
	d.h = 1080;
	d.inEnd = inDur;
	d.outStart = inDur + 1.0;
	d.end = d.outStart + 0.5;
	d.loopHold = false;
	td::Layer r = td::NewLayer(d, td::LayerType::Rect);
	r.id = "box";
	r.fill = 0xFF0000FF; /* red, opaque */
	r.Set(td::Prop::W, 600);
	r.Set(td::Prop::H, 300);
	r.in.preset = (int)td::Preset::Fade;
	r.in.dur = inDur;
	r.in.ease = td::SimpleEase::Linear;
	r.out.preset = (int)td::Preset::Fade;
	r.out.dur = 0.5;
	r.out.ease = td::SimpleEase::Linear;
	d.layers.push_back(r);
	td::RegenerateAll(d);
	return d;
}

const uint8_t *Centre(const std::vector<uint8_t> &img)
{
	return Px(img, kW / 2, kH / 2);
}

/* the picture after the title has had a few ticks */
std::vector<uint8_t> Shot(obs_source_t *s, int waitMs = 120)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(waitMs));
	return RenderRGBA(s);
}

void KazakhText()
{
	const std::string kk = "әғқңөұүһі ӘҒҚҢӨҰҮҺІ";
	if (!myobs::textraster::Available()) {
		Check(false, "title text: DirectWrite is available");
		return;
	}
	Check(myobs::textraster::MissingGlyphs("Segoe UI", kk) == 0, "title text: Segoe UI has every Kazakh letter (ә ғ қ ң ө ұ ү һ і)");
	/* every letter alone: drawn (not empty) and unlike the others and unlike the «no glyph» box */
	myobs::textraster::Style st;
	st.size = 64;
	st.wrap = false;
	st.shrink = false;
	std::vector<std::vector<uint8_t>> alphas;
	auto alpha = [&](const std::string &ch, std::vector<uint8_t> &out) {
		myobs::textraster::Result r;
		if (!myobs::textraster::Rasterize(ch, st, 120, 100, r))
			return false;
		out.clear();
		for (size_t i = 3; i < r.bgra.size(); i += 4)
			out.push_back(r.bgra[i]);
		return true;
	};
	bool drawn = true;
	const char *letters[] = {"ә", "ғ", "қ", "ң", "ө", "ұ", "ү", "һ", "і", "Ә", "Ғ", "Қ", "Ң", "Ө", "Ұ", "Ү", "Һ", "І"};
	for (const char *l : letters) {
		std::vector<uint8_t> a;
		const bool ok = alpha(l, a);
		int ink = 0;
		for (uint8_t v : a)
			ink += v > 128;
		drawn = drawn && ok && ink > 40;
		alphas.push_back(a);
	}
	bool distinct = true;
	for (size_t i = 0; i < alphas.size(); i++)
		for (size_t j = i + 1; j < alphas.size(); j++)
			distinct = distinct && alphas[i] != alphas[j];
	std::vector<uint8_t> tofu;
	alpha("\xEE\x80\x80", tofu); /* U+E000: no letter in any font: a box or nothing */
	bool notTofu = true;
	for (const auto &a : alphas)
		notTofu = notTofu && a != tofu;
	Check(drawn, "title text: every Kazakh letter is drawn (ink)");
	Check(distinct && notTofu, "title text: the Kazakh letters are all different and none is the «no glyph» box");
	/* anti-aliasing: grey steps on the edges, not only 0 / 255 */
	myobs::textraster::Result r;
	myobs::textraster::Rasterize("Әсел Қанатқызы", st, 900, 100, r);
	int mid = 0;
	for (size_t i = 3; i < r.bgra.size(); i += 4)
		mid += r.bgra[i] > 20 && r.bgra[i] < 235;
	Check(mid > 50, "title text: smooth edges (anti-aliased)");
	/* kerning: «AV» narrower than «A» + «V» */
	myobs::textraster::Result a, v, av;
	myobs::textraster::Rasterize("A", st, 400, 100, a);
	myobs::textraster::Rasterize("V", st, 400, 100, v);
	myobs::textraster::Rasterize("AV", st, 400, 100, av);
	std::printf("  text widths: A %.1f, V %.1f, AV %.1f\n", a.textW, v.textW, av.textW);
	Check(av.textW < a.textW + v.textW - 1.0f, "title text: kerning (AV closer than A and V apart)");
	/* shrink: a long text gets smaller until it fits the box */
	myobs::textraster::Style sh = st;
	sh.shrink = true;
	myobs::textraster::Rasterize("Очень длинное имя и фамилия гостя", sh, 300, 80, r);
	Check(r.usedSize < 64 && r.textW <= 301 && r.textH <= 81, "title text: smaller until it fits the box");
	/* a Kazakh title on the engine */
	td::Doc d;
	td::Layer t = td::NewLayer(d, td::LayerType::Text);
	t.text = "Әсел Қанатқызы";
	t.size = 120;
	t.bold = true;
	t.in.preset = t.out.preset = 0;
	d.layers.push_back(t);
	td::RegenerateAll(d);
	obs_source_t *src = MakeDocTitle(d);
	const std::vector<uint8_t> img = Shot(src, 400);
	int white = 0;
	for (uint32_t y = 0; y < kH; y++)
		for (uint32_t x = 0; x < kW; x++) {
			const uint8_t *p = Px(img, x, y);
			white += p[3] > 200 && p[0] > 200 && p[1] > 200 && p[2] > 200;
		}
	std::printf("  Kazakh title: %d white pixels\n", white);
	Check(white > 300, "title text: a Kazakh title is drawn on the engine (white letters)");
	obs_source_release(src);
}

void CurveByPixels()
{
	/* the time line at frame k of 30 fps: the box's alpha = 255 * k / 15 (linear 0.5 s) */
	obs_source_t *src = MakeDocTitle(BoxDoc(0.5));
	bool ok = true;
	for (int k : {0, 3, 6, 9, 12, 15}) {
		myobs::TitleScrub(src, k / 30.0);
		const std::vector<uint8_t> img = Shot(src);
		const int a = Centre(img)[3], r = Centre(img)[0];
		const int want = (int)std::lround(255.0 * k / 15.0);
		std::printf("  frame %2d: alpha %3d (want %3d), red %3d\n", k, a, want, r);
		ok = ok && std::abs(a - want) <= 3 && std::abs(r - want) <= 3;
	}
	Check(ok, "title designer: fade in frame by frame - the alpha on the curve at every frame (±3 of 255)");
	myobs::TitleScrub(src, 1.2);
	Check(Centre(Shot(src))[3] >= 252, "title designer: Hold - fully shown");
	myobs::TitleScrub(src, 1.75); /* half of the fade out */
	const int half = Centre(Shot(src))[3];
	Check(std::abs(half - 128) <= 4, "title designer: Out half way - half the alpha (" + std::to_string(half) + ")");
	myobs::TitleScrub(src, 2.5);
	Check(Centre(Shot(src))[3] == 0, "title designer: after the Out nothing");
	const uint8_t *corner = Px(Shot(src), 5, 5);
	Check(corner[3] == 0, "title designer: outside the layers transparent");
	obs_source_release(src);
}

void FrameClock()
{
	/* played as on air: the time line moves by whole frames of the engine */
	const double interval = (double)obs_get_frame_interval_ns() / 1e9;
	obs_source_t *src = MakeDocTitle(BoxDoc(1.0));
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	myobs::TitleTakeEvents(src);
	myobs::TitlePreviewPlay(src, true);
	bool exact = true, sawIn = false;
	int samples = 0;
	const auto start = std::chrono::steady_clock::now();
	myobs::TitlePlayState ps;
	while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1400)) {
		if (myobs::TitlePlayStateGet(src, ps) && ps.phase == (int)td::Player::Phase::In) {
			sawIn = true;
			samples++;
			exact = exact && std::fabs(ps.t - ps.frames * interval) < 1e-6;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(4));
	}
	myobs::TitlePlayStateGet(src, ps);
	std::printf("  frame clock: %d samples in the In, now phase %d t %.4f after %llu frames\n", samples, ps.phase, ps.t,
		    (unsigned long long)ps.frames);
	Check(sawIn && exact, "title designer: the In moves exactly one frame interval per engine frame");
	Check(ps.phase == (int)td::Player::Phase::Hold && std::fabs(ps.t - 1.0) < 1e-9, "title designer: after the In it holds at its end");
	Check(myobs::TitleTakeEvents(src) == td::Player::Appeared, "title designer: «title appeared» after the In");
	myobs::TitleShow(src, false);
	std::this_thread::sleep_for(std::chrono::milliseconds(800));
	myobs::TitlePlayStateGet(src, ps);
	Check(ps.phase == (int)td::Player::Phase::Hidden && !ps.visible, "title designer: the Out played, the title is gone");
	Check(myobs::TitleTakeEvents(src) == td::Player::Gone, "title designer: «title gone» after the Out");
	myobs::TitlePreviewPlay(src, false);
	obs_source_release(src);
}

void OnAir()
{
	obs_source_t *cam = MakeInput(7);
	obs_source_t *title = MakeDocTitle(BoxDoc(0.5));
	obs_source_t *quick = MakeDocTitle(BoxDoc(0.5), [](obs_data_t *s) {
		td::Doc d = BoxDoc(0.5);
		d.waitOut = false; /* «cut it off at once» */
		myobs::TitleWriteDocument(s, d);
	});
	{
		myobs::Switcher sw;
		const int ci = sw.AddInput(cam, "camera");
		const int ti = sw.AddInput(title, "title");
		const int qi = sw.AddInput(quick, "quick title");
		/* triggers «appeared» / «gone» of the title: command lines */
		std::mutex m;
		std::vector<std::string> lines;
		sw.SetCommandHandler([&](const std::string &l, uint64_t) {
			std::lock_guard<std::mutex> lock(m);
			lines.push_back(l);
		});
		auto cmd = [](myobs::TriggerEvent ev, const char *word) {
			myobs::TriggerAction a;
			a.kind = myobs::TriggerAction::Kind::Command;
			a.command = "osc/send";
			a.values = {"127.0.0.1:9", word};
			myobs::Trigger t;
			t.event = ev;
			t.actions = {a};
			return t;
		};
		sw.SetTriggers(ti, {cmd(myobs::TriggerEvent::TitleIn, "/appeared"), cmd(myobs::TriggerEvent::TitleOut, "/gone")});
		auto has = [&](const char *w) {
			std::lock_guard<std::mutex> lock(m);
			return std::any_of(lines.begin(), lines.end(), [&](const std::string &l) { return l.find(w) != std::string::npos; });
		};
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		/* an overlay: In, Hold; off: the Out plays first, then the channel is empty */
		sw.OverlayShow(0, ti);
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		Check(has("/appeared"), "title on air: trigger «title appeared» fired after its In");
		sw.OverlayHide(0);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		Check(sw.OverlayDrawn(0), "title on air: overlay off - the title plays its Out first");
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		Check(!sw.OverlayDrawn(0), "title on air: after its Out the overlay channel is empty");
		Check(has("/gone"), "title on air: trigger «title gone» fired after its Out");
		/* the program: a CUT away waits for the Out («wait until its Out has played») */
		sw.SetPreview(ti);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(1000));
		Check(sw.Program() == ti, "title on air: the title on the program");
		sw.SetPreview(ci);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		const int during = sw.Program();
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		const int after = sw.Program();
		Check(during == ti && after == ci, "title on air: CUT away waits for the title's Out, then cuts");
		/* «cut it off at once» */
		sw.SetPreview(qi);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		sw.SetPreview(ci);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		Check(sw.Program() == ci, "title on air: «cut it off at once» - CUT at once");
		sw.SetCommandHandler(nullptr);
	}
	obs_source_release(quick);
	obs_source_release(title);
	obs_source_release(cam);
}

void Fields()
{
	td::Doc d = td::BuiltinTemplate("lower_modern", 1920, 1080);
	d.data.columns = {"Имя", "Должность"};
	d.data.rows = {{"Анна Иванова", "Режиссёр"}, {"Ерлан Сапаров", "Оператор"}, {"Әсел Қанатқызы", "Продюсер"}};
	obs_source_t *src = MakeDocTitle(d);
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	Check(myobs::TitleIsDoc(src), "title data: a designer title");
	auto value = [&](const std::string &field) {
		for (const myobs::TitleFieldValue &f : myobs::TitleFields(src))
			if (f.name == field)
				return f.value;
		return std::string("?");
	};
	Check(myobs::TitleSetField(src, "имя", "Мария Петрова") && value("Имя") == "Мария Петрова", "title data: a field by its name (any case)");
	Check(myobs::TitleSetField(src, "2", "Ведущая") && value("Должность") == "Ведущая", "title data: a field by its number");
	Check(!myobs::TitleSetField(src, "Город", "x"), "title data: an unknown field refused");
	Check(myobs::TitleSelectRow(src, "next") && myobs::TitleCurrentRow(src) == 0 && value("Имя") == "Анна Иванова" &&
		      value("Должность") == "Режиссёр",
	      "title data: next row - the first row's values in all fields");
	myobs::TitleSelectRow(src, "next");
	myobs::TitleSelectRow(src, "next");
	Check(value("Имя") == "Әсел Қанатқызы", "title data: next, next - the third row");
	Check(myobs::TitleSelectRow(src, "next") && myobs::TitleCurrentRow(src) == 0, "title data: after the last row the first again");
	Check(myobs::TitleSelectRow(src, "prev") && myobs::TitleCurrentRow(src) == 2, "title data: previous from the first - the last");
	Check(myobs::TitleSelectRow(src, "2") && value("Имя") == "Ерлан Сапаров", "title data: row by number");
	/* the old command «title <input> text»: the first two fields */
	const std::string sub = "Гость";
	Check(myobs::TitleSetText(src, "Иван Иванов", &sub) && value("Имя") == "Иван Иванов" && value("Должность") == "Гость",
	      "title data: «title text» sets the first two fields");
	/* CSV into rows, then by command */
	td::DataRows rows;
	td::ParseCsv("Имя,Должность\nA,B\nC,D\n", rows);
	td::Doc d2 = myobs::TitleDocument(src);
	d2.data = rows;
	myobs::TitleSetDocument(src, d2);
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	Check(myobs::TitleSelectRow(src, "last") && value("Имя") == "C", "title data: rows from a CSV file switch");
	/* the change is seen on the engine: the fitted box follows the longer name */
	myobs::TitleSetField(src, "Имя", "A");
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	const double shortW = myobs::TitleLayerSizes(src)["box"].first;
	myobs::TitleSetField(src, "Имя", "Очень длинное имя ведущего программы");
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	const double longW = myobs::TitleLayerSizes(src)["box"].first;
	std::printf("  fitted box: %.0f -> %.0f\n", shortW, longW);
	Check(longW > shortW + 200, "title data: the box follows the text's width");
	obs_source_release(src);
}

void Files()
{
	/* a 2 x 2 green picture (BMP) inside the title */
	std::vector<uint8_t> bmp = {'B', 'M', 70, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 1, 0, 24, 0,
				    0, 0, 0, 0, 16, 0, 0, 0, 0x13, 0x0B, 0, 0, 0x13, 0x0B, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	for (int row = 0; row < 2; row++) {
		for (int px = 0; px < 2; px++) {
			bmp.push_back(0);   /* B */
			bmp.push_back(255); /* G */
			bmp.push_back(0);   /* R */
		}
		bmp.push_back(0);
		bmp.push_back(0); /* rows padded to 4 bytes */
	}
	td::Doc d;
	d.assets.push_back({"img1", "green.bmp", td::Base64Encode(bmp)});
	td::Layer p = td::NewLayer(d, td::LayerType::Logo);
	p.asset = "img1";
	p.fit = 0;
	p.Set(td::Prop::X, 960);
	p.Set(td::Prop::Y, 540);
	p.Set(td::Prop::W, 600);
	p.Set(td::Prop::H, 600);
	p.in.preset = p.out.preset = 0;
	d.layers.push_back(p);
	td::RegenerateAll(d);
	const std::filesystem::path file = std::filesystem::temp_directory_path() / "myobs-test-title.myobstitle";
	{
		std::ofstream f(file, std::ios::binary);
		f << td::ToJson(d, true);
	}
	std::string text;
	{
		std::ifstream f(file, std::ios::binary);
		text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
	}
	td::Doc back;
	Check(td::FromJson(text, back) && td::ToJson(back) == td::ToJson(d), "title file: saved as «.myobstitle» and opened again - the same title");
	obs_source_t *src = MakeDocTitle(back);
	const std::vector<uint8_t> img = Shot(src, 500);
	const uint8_t *c = Centre(img);
	std::printf("  picture layer: RGBA %d %d %d %d\n", c[0], c[1], c[2], c[3]);
	Check(c[3] > 240 && c[1] > 200 && c[0] < 60, "title file: the picture inside the file is drawn (green)");
	obs_source_release(src);
	std::filesystem::remove(file);
}

void OldTitles()
{
	/* a title made before the designer: drawn as before (no document), and converted it looks the same */
	obs_source_t *old = MakeTitle("lower_modern", "MyOBS Title", "Lower third", [](obs_data_t *s) {
		obs_data_set_int(s, "anim_in", 0);
		obs_data_set_int(s, "anim_out", 0);
	});
	const std::vector<uint8_t> a = Shot(old, 600);
	Check(!myobs::TitleIsDoc(old), "old titles: a title of before opens as it was (no document)");
	const int left = (int)(kW * 0.05), bottom = (int)(kH * 0.95);
	const uint8_t *oa = Px(a, left + 1, bottom - 3);
	Check(oa[3] > 240 && oa[0] > 180 && oa[1] < 90, "old titles: its accent bar where it always was");
	const td::Doc d = myobs::TitleDocument(old);
	Check(d.Fields().size() == 2 && d.layers.size() >= 4, "old titles: converted - a group, box, accent, two fields");
	obs_source_t *conv = MakeDocTitle(d);
	const std::vector<uint8_t> b = Shot(conv, 600);
	const uint8_t *ob = Px(b, left + 1, bottom - 3);
	std::printf("  accent before %d %d %d %d, converted %d %d %d %d\n", oa[0], oa[1], oa[2], oa[3], ob[0], ob[1], ob[2], ob[3]);
	Check(ob[3] > 240 && ob[0] > 180 && ob[1] < 90, "old titles: converted, the accent bar is in the same place");
	/* the box's dark pixels in the same rows */
	int boxA = 0, boxB = 0;
	int bbA[4] = {9999, 9999, -1, -1}, bbB[4] = {9999, 9999, -1, -1};
	for (int y = (int)(kH * 0.4); y < (int)kH; y++)
		for (int x = 0; x < (int)kW; x++) {
			const uint8_t *pa = Px(a, x, y), *pb = Px(b, x, y);
			const bool da = pa[3] >= 250 && pa[0] < 60 && pa[1] < 60, db = pb[3] >= 250 && pb[0] < 60 && pb[1] < 60;
			boxA += da;
			boxB += db;
			if (da)
				bbA[0] = std::min(bbA[0], x), bbA[1] = std::min(bbA[1], y), bbA[2] = std::max(bbA[2], x), bbA[3] = std::max(bbA[3], y);
			if (db)
				bbB[0] = std::min(bbB[0], x), bbB[1] = std::min(bbB[1], y), bbB[2] = std::max(bbB[2], x), bbB[3] = std::max(bbB[3], y);
		}
	std::printf("  box pixels before %d (%d,%d - %d,%d), converted %d (%d,%d - %d,%d)\n", boxA, bbA[0], bbA[1], bbA[2], bbA[3], boxB,
		    bbB[0], bbB[1], bbB[2], bbB[3]);
	Check(boxB > boxA * 0.7 && boxB < boxA * 1.3, "old titles: converted, the box about the same size (±30 %)");
	obs_source_release(conv);
	obs_source_release(old);
}

void Run()
{
	myobs::LoadPlugins({"obs-text", "text-freetype2"});
	myobs::RegisterTitleSource();
	KazakhText();
	CurveByPixels();
	FrameClock();
	OnAir();
	Fields();
	Files();
	OldTitles();
}

} // namespace tdtest
