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

/* 0.17: 3D layers and groups (GPU = the CPU map), timer bars, the style library, motion presets */
bool IsRed(const uint8_t *p)
{
	return p[3] > 200 && p[0] > 180 && p[1] < 60 && p[2] < 60;
}
int RedRows(const std::vector<uint8_t> &img, int x)
{
	int n = 0;
	for (int y = 0; y < (int)kH; y++)
		n += IsRed(Px(img, x, y)) ? 1 : 0;
	return n;
}
td::Doc Box3D(double rotY, bool inGroup)
{
	td::Doc d = BoxDoc(0.5);
	td::Layer &r = d.layers[0];
	r.in = r.out = td::SimpleAnim();
	if (!inGroup) {
		r.Set(td::Prop::RotY, rotY);
	} else { /* the same box inside a group that turns */
		td::Layer g = td::NewLayer(d, td::LayerType::Group);
		g.id = "grp";
		g.Set(td::Prop::W, 600);
		g.Set(td::Prop::H, 300);
		g.Set(td::Prop::RotY, rotY);
		g.in = g.out = td::SimpleAnim();
		r.parent = "grp";
		r.Set(td::Prop::AnchorX, 0);
		r.Set(td::Prop::AnchorY, 0);
		r.Set(td::Prop::X, 0);
		r.Set(td::Prop::Y, 0);
		d.layers.insert(d.layers.begin(), g);
	}
	td::RegenerateAll(d);
	return d;
}

void ThreeD()
{
	for (bool group : {false, true}) {
		const std::string what = group ? "a group" : "a layer";
		const td::Doc d = Box3D(60.0, group);
		obs_source_t *src = MakeDocTitle(d);
		myobs::TitleScrub(src, 1.0);
		const std::vector<uint8_t> img = Shot(src);
		/* where the CPU puts the right and left edges (doc px; the test canvas is a third of it) */
		const int bi = d.Find("box");
		const td::Homography H = td::CanvasHomography(d, bi, 1.0);
		double rx = 0, ry = 0, lx = 0, ly = 0;
		H.Map(600, 150, rx, ry);
		H.Map(0, 150, lx, ly);
		const int xr = (int)std::lround(rx / 3.0), xl = (int)std::lround(lx / 3.0), yc = (int)kH / 2;
		const bool edges = IsRed(Px(img, xr - 3, yc)) && !IsRed(Px(img, xr + 3, yc)) && IsRed(Px(img, xl + 3, yc)) && !IsRed(Px(img, xl - 3, yc));
		const int hl = RedRows(img, xl + 4), hr = RedRows(img, xr - 4);
		std::printf("  3D %s turned 60°: edges at x %d / %d (CPU), heights %d / %d rows\n", what.c_str(), xl, xr, hl, hr);
		Check(edges, "title 3D: " + what + " turned 60° - its edges on the GPU where the CPU map puts them");
		Check(hr > hl + 6, "title 3D: " + what + " in perspective - the near edge taller than the far one (" + std::to_string(hr) + " / " +
					     std::to_string(hl) + ")");
		obs_source_release(src);
	}
	{ /* edge on: almost nothing; behind the viewer: nothing */
		obs_source_t *src = MakeDocTitle(Box3D(90.0, false));
		myobs::TitleScrub(src, 1.0);
		const std::vector<uint8_t> img = Shot(src);
		int red = 0;
		for (int y = 0; y < (int)kH; y++)
			for (int x = 0; x < (int)kW; x++)
				red += IsRed(Px(img, x, y)) ? 1 : 0;
		Check(red < 400, "title 3D: turned 90° it is a thin line (" + std::to_string(red) + " px)");
		obs_source_release(src);
	}
	{ /* a 3D preset: «come from the distance» - small at the start, full size at the end of the In */
		td::Doc d = BoxDoc(0.5);
		td::ApplyMotionPreset(d, "fly3d", {}, 0.0);
		obs_source_t *src = MakeDocTitle(d);
		myobs::TitleScrub(src, d.inEnd * 0.5);
		const int mid = RedRows(Shot(src), (int)kW / 2);
		myobs::TitleScrub(src, d.inEnd);
		const std::vector<uint8_t> end = Shot(src);
		const int full = RedRows(end, (int)kW / 2);
		std::printf("  3D fly in: %d rows half way, %d rows at the end of the In (in %.2f s)\n", mid, full, d.inEnd);
		Check(mid < full && full >= 95 && full <= 105, "title 3D: «from the distance» grows to its own size");
		obs_source_release(src);
	}
}

void TimerBar()
{
	td::Doc d = BoxDoc(0.5);
	td::Layer &r = d.layers[0];
	r.in = r.out = td::SimpleAnim();
	r.timerBar = 1;
	td::RegenerateAll(d);
	obs_source_t *src = MakeDocTitle(d, [](obs_data_t *s) {
		obs_data_set_int(s, "timer_mode", 0);
		obs_data_set_double(s, "timer_duration", 10.0);
	});
	myobs::TitleScrub(src, 1.0);
	const std::vector<uint8_t> full = Shot(src);
	myobs::TitleTimerControl(src, myobs::TimerOp::Add, -7.5); /* 2.5 s of 10 left */
	const std::vector<uint8_t> quarter = Shot(src);
	const int y = (int)kH / 2;
	/* the box: doc x 660..1260 -> test 220..420; a quarter left = 220..270 */
	Check(IsRed(Px(full, 410, y)), "title timer bar: full at the start of the countdown");
	Check(IsRed(Px(quarter, 240, y)) && !IsRed(Px(quarter, 300, y)) && !IsRed(Px(quarter, 410, y)),
	      "title timer bar: a quarter of the time left - a quarter of the bar");
	obs_source_release(src);
}

void StylesAndPresets()
{
	int bad = 0;
	std::string which;
	for (const td::StyleInfo &st : td::Styles()) {
		td::Doc d;
		if (!td::StyleDoc(st.id, 1920, 1080, d)) {
			bad++;
			which += std::string(" ") + st.id + "(no doc)";
			continue;
		}
		obs_source_t *src = MakeDocTitle(d);
		myobs::TitleScrub(src, (d.inEnd + d.outStart) * 0.5); /* the middle of the Hold: a ticker / roll on the canvas */
		const std::vector<uint8_t> img = Shot(src, 200);
		int shown = 0;
		for (int y = 0; y < (int)kH; y++)
			for (int x = 0; x < (int)kW; x++)
				shown += Px(img, x, y)[3] > 40 ? 1 : 0;
		myobs::TitleScrub(src, d.end + 0.2);
		const std::vector<uint8_t> gone = Shot(src, 120);
		int left = 0;
		for (int y = 0; y < (int)kH; y++)
			for (int x = 0; x < (int)kW; x++)
				left += Px(gone, x, y)[3] > 40 ? 1 : 0;
		std::printf("  style %-14s %-36s %6d px shown, %d after the Out\n", st.id, st.name, shown, left);
		if (shown < 150 || left > 0) {
			bad++;
			which += std::string(" ") + st.id;
		}
		obs_source_release(src);
	}
	Check(bad == 0 && td::Styles().size() >= 20, "title styles: every ready style is drawn in its Hold and gone after its Out" + which);
	/* motion presets: on every layer, In before the hold, the Out after it, staggered */
	td::Doc d;
	td::StyleDoc("lt_accent", 1920, 1080, d);
	bool ok = true;
	for (const td::MotionPreset &m : td::MotionPresets()) {
		td::Doc x = d;
		td::ApplyMotionPreset(x, m.id, {"accent", "box", "name", "role"}, 0.1);
		ok = ok && x.inEnd <= x.outStart && x.outStart <= x.end;
		const td::Layer &n = x.layers[(size_t)x.Find("name")];
		const td::Layer &a = x.layers[(size_t)x.Find("accent")];
		if (std::string(m.id) != "none")
			ok = ok && n.in.delay > a.in.delay && n.out.delay < a.out.delay;
	}
	Check(ok, "title motion presets: every preset sets the In / Out of the layers in order (stagger), the phases fit");
	/* the ticker runs: two times of its Hold, the text in two places */
	td::Doc tk;
	td::StyleDoc("news_ticker", 1920, 1080, tk);
	const td::Layer &t = tk.layers[(size_t)tk.Find("ticker")];
	const double x1 = td::Value(t, td::Prop::X, tk.inEnd + 2.0), x2 = td::Value(t, td::Prop::X, tk.inEnd + 6.0);
	Check(x2 < x1 - 300, "title ticker: the running line moves right to left in the Hold");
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
	ThreeD();
	TimerBar();
	StylesAndPresets();
}

/* not a test: the title styles animated, frame by frame (1280 x 720, 30 fps, PNG with alpha) into
 * <dir>/<style>/0000.png ... - for the program's presentation video (MYOBS_TITLE_REEL=<dir>) */
bool SavePng(const std::vector<uint8_t> &rgba, int w, int h, const std::string &path)
{
	const AVCodec *c = avcodec_find_encoder(AV_CODEC_ID_PNG);
	if (!c)
		return false;
	AVCodecContext *ctx = avcodec_alloc_context3(c);
	ctx->width = w;
	ctx->height = h;
	ctx->pix_fmt = AV_PIX_FMT_RGBA;
	ctx->time_base = {1, 30};
	bool ok = false;
	if (avcodec_open2(ctx, c, nullptr) >= 0) {
		AVFrame *f = av_frame_alloc();
		f->format = AV_PIX_FMT_RGBA;
		f->width = w;
		f->height = h;
		av_frame_get_buffer(f, 0);
		for (int y = 0; y < h; y++)
			std::memcpy(f->data[0] + (size_t)y * f->linesize[0], &rgba[(size_t)y * w * 4], (size_t)w * 4);
		AVPacket *p = av_packet_alloc();
		if (avcodec_send_frame(ctx, f) >= 0 && avcodec_send_frame(ctx, nullptr) >= 0 && avcodec_receive_packet(ctx, p) >= 0) {
			if (FILE *o = std::fopen(path.c_str(), "wb")) {
				ok = std::fwrite(p->data, 1, (size_t)p->size, o) == (size_t)p->size;
				std::fclose(o);
			}
		}
		av_packet_free(&p);
		av_frame_free(&f);
	}
	avcodec_free_context(&ctx);
	return ok;
}

std::vector<uint8_t> RenderAt(obs_source_t *src, uint32_t w, uint32_t h)
{
	std::vector<uint8_t> out;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *stage = gs_stagesurface_create(w, h, GS_RGBA);
	if (tr && stage && gs_texrender_begin(tr, w, h)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(src);
		gs_blend_state_pop();
		gs_texrender_end(tr);
		gs_stage_texture(stage, gs_texrender_get_texture(tr));
		uint8_t *data = nullptr;
		uint32_t ls = 0;
		if (gs_stagesurface_map(stage, &data, &ls)) {
			out.resize((size_t)w * h * 4);
			for (uint32_t y = 0; y < h; y++)
				std::memcpy(&out[(size_t)y * w * 4], data + (size_t)y * ls, (size_t)w * 4);
			gs_stagesurface_unmap(stage);
		}
	}
	if (stage)
		gs_stagesurface_destroy(stage);
	if (tr)
		gs_texrender_destroy(tr);
	obs_leave_graphics();
	return out;
}

int Reel(const std::string &dir)
{
	myobs::LoadPlugins({"obs-text", "text-freetype2"});
	myobs::RegisterTitleSource(); /* the tests register it in «Titles»: here nothing ran before */
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	const uint32_t W = 1280, H = 720;
	ovi.base_width = ovi.output_width = W;
	ovi.base_height = ovi.output_height = H;
	if (obs_reset_video(&ovi) != OBS_VIDEO_SUCCESS) {
		std::printf("reel: the canvas 1280 x 720 did not start\n");
		return 1;
	}
	/* the style and how many seconds of it (a ticker / credits: a part of their long hold) */
	const std::vector<std::pair<std::string, double>> list = {
		{"lt_accent", 0}, {"lt_two_bars", 0}, {"lt_glass", 0}, {"lt_neon", 0}, {"lt_flip3d", 0}, {"lt_door3d", 0},
		{"lt_sport", 0}, {"news_breaking", 6.0}, {"news_ticker", 9.0}, {"news_headline", 5.0}, {"fs_title_3d", 0},
		{"fs_chapter", 0}, {"fs_quote", 6.0}, {"fs_credits", 9.0}, {"fs_tumble", 0}, {"tm_big", 0}, {"tm_corner", 0},
		{"tm_flip3d", 0}, {"so_live", 0}, {"so_subscribe", 0}, {"so_location", 0}};
	int frames = 0;
	for (const auto &[id, cap] : list) {
		td::Doc d;
		if (!td::StyleDoc(id, W, H, d))
			continue;
		obs_source_t *src = MakeDocTitle(d, [](obs_data_t *s) {
			obs_data_set_int(s, "timer_mode", 0);
			obs_data_set_double(s, "timer_duration", 300.0);
		});
		if (!src) {
			std::printf("reel: %s - no title source\n", id.c_str());
			continue;
		}
		const std::string out = dir + "/" + id;
		os_mkdirs(out.c_str());
		/* the first ticks make the text sources: wait for them */
		myobs::TitleScrub(src, d.inEnd);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		const double end = cap > 0 ? cap : d.end + 0.3;
		const int n = (int)std::ceil(end * 30.0);
		for (int i = 0; i < n; i++) {
			myobs::TitleScrub(src, i / 30.0);
			std::this_thread::sleep_for(std::chrono::milliseconds(40)); /* a tick: the frame's layers */
			const std::vector<uint8_t> img = RenderAt(src, W, H);
			char name[32];
			std::snprintf(name, sizeof(name), "/%04d.png", i);
			bool any = false;
			for (size_t k = 3; k < img.size() && !any; k += 4 * 97)
				any = img[k] != 0;
			if (!img.empty() && SavePng(img, (int)W, (int)H, out + name))
				frames += any ? 1 : 0; /* counted only when something is drawn */
		}
		std::printf("reel: %s %d frames\n", id.c_str(), n);
		obs_source_release(src);
	}
	std::printf("reel: %d frames written to %s\n", frames, dir.c_str());
	return frames > 0 ? 0 : 1;
}

} // namespace tdtest
