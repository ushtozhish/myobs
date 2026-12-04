/* Title Designer without the engine (control-test): the document, its JSON, curves, the simple presets
 * (key frames they make), the player's phases frame by frame, data rows from CSV, the 8 templates of before
 * in the new format. Included inside control-test.cpp's namespace (Check). */
#include "titledoc.hpp"
#include "titles.hpp"

namespace tdunit {

namespace td = myobs::title;

bool Near(double a, double b, double eps = 1e-6)
{
	return std::fabs(a - b) <= eps;
}

void Curves()
{
	bool ends = true, mono = true;
	for (int e = 0; e < td::kEases; e++) {
		const td::Ease ease = (td::Ease)e;
		ends = ends && Near(td::EaseValue(ease, 0.0), 0.0, 1e-9) && Near(td::EaseValue(ease, 1.0), 1.0, 1e-9);
	}
	for (td::Ease ease : {td::Ease::Linear, td::Ease::In, td::Ease::Out, td::Ease::InOut})
		for (int i = 1; i <= 100; i++)
			mono = mono && td::EaseValue(ease, i / 100.0) >= td::EaseValue(ease, (i - 1) / 100.0);
	Check(ends, "title curves: every curve goes from 0 to 1");
	Check(mono, "title curves: linear / ease in / out / in-out never go back");
	Check(td::EaseValue(td::Ease::BackOut, 0.8) > 1.0, "title curves: «back» overshoots before the end");
	Check(td::EaseValue(td::Ease::Out, 0.5) > 0.5 && td::EaseValue(td::Ease::In, 0.5) < 0.5, "title curves: ease out is ahead, ease in behind");
	Check(Near(td::EaseValue(td::Ease::Hold, 0.99), 0.0) && Near(td::EaseValue(td::Ease::Hold, 1.0), 1.0), "title curves: «hold» jumps at the next key");
}

/* a document: one text layer, fade in 0.5 s (ease out), out: slide to the left 0.4 s */
td::Doc Sample()
{
	td::Doc d;
	d.w = 1920;
	d.h = 1080;
	d.inEnd = 0.5;
	d.outStart = 2.5;
	d.end = 2.9;
	td::Layer l = td::NewLayer(d, td::LayerType::Text);
	l.id = "name";
	l.field = "Имя";
	l.text = "Анна";
	l.in.preset = (int)td::Preset::Fade;
	l.in.dur = 0.5;
	l.in.ease = td::SimpleEase::EaseOut;
	l.out.preset = (int)td::Preset::SlideLeft;
	l.out.dur = 0.4;
	l.out.ease = td::SimpleEase::EaseIn;
	l.loop.preset = 0;
	d.layers.push_back(l);
	td::RegenerateAll(d);
	return d;
}

void Presets()
{
	td::Doc d = Sample();
	const td::Layer &l = d.layers[0];
	/* frame by frame at 50 fps: the opacity on the curve */
	bool fade = true;
	for (int k = 0; k <= 25; k++) {
		const double t = k / 50.0;
		const double want = 100.0 * td::EaseValue(td::Ease::Out, t / 0.5);
		fade = fade && Near(td::Value(l, td::Prop::Opacity, t), want, 1e-6);
	}
	Check(fade, "title presets: fade in over 25 frames - every frame's opacity on the ease-out curve");
	Check(Near(td::Value(l, td::Prop::Opacity, 1.5), 100.0), "title presets: Hold at full opacity");
	const double x = l.Get(td::Prop::X);
	Check(Near(td::Value(l, td::Prop::X, 2.5), x) && td::Value(l, td::Prop::X, 2.9) < -20.0 &&
		      td::Value(l, td::Prop::X, 2.7) < x && td::Value(l, td::Prop::X, 2.7) > td::Value(l, td::Prop::X, 2.9),
	      "title presets: slide out to the left - from its place to off the canvas");
	/* the layer moved: the generated keys follow */
	td::Layer &m = d.layers[0];
	td::EditValue(d, m, td::Prop::X, 1.0, x + 100.0);
	Check(Near(td::Value(m, td::Prop::X, 1.0), x + 100.0) && Near(td::Value(m, td::Prop::X, 2.5), x + 100.0),
	      "title presets: moving the layer moves its generated keys");
	/* an own key: the property is keyed from then on */
	td::SetKey(m, td::Prop::Rotation, 1.0, 0.0);
	td::SetKey(m, td::Prop::Rotation, 2.0, 90.0, td::Ease::Linear);
	Check(Near(td::Value(m, td::Prop::Rotation, 1.5), 45.0, 1e-9), "title keys: linear between two own keys");
	Check(td::EditValue(d, m, td::Prop::Rotation, 2.0, 180.0) && Near(td::Value(m, td::Prop::Rotation, 2.0), 180.0),
	      "title keys: a change at a key's time changes that key");
	/* typewriter: reveal 0 -> 100 */
	td::Layer t = td::NewLayer(d, td::LayerType::Text);
	t.in.preset = (int)td::Preset::TypeWords;
	t.in.dur = 1.0;
	td::Regenerate(d, t);
	Check(t.revealWords && Near(td::Value(t, td::Prop::Reveal, 0.0), 0.0) && Near(td::Value(t, td::Prop::Reveal, 0.25), 25.0, 1e-6) &&
		      Near(td::Value(t, td::Prop::Reveal, 1.0), 100.0),
	      "title presets: typewriter by words - letters shown 0 -> 100 % (linear)");
	/* loop: pulse in Hold, whole cycles */
	td::Layer p = td::NewLayer(d, td::LayerType::Ellipse);
	p.in.preset = p.out.preset = 0;
	p.loop.preset = (int)td::LoopPreset::Pulse;
	p.loop.dur = 0.5;
	td::Regenerate(d, p);
	Check(Near(td::Value(p, td::Prop::ScaleX, d.inEnd), 100.0) && Near(td::Value(p, td::Prop::ScaleX, d.outStart), 100.0) &&
		      td::Value(p, td::Prop::ScaleX, d.inEnd + 0.25) > 105.0,
	      "title presets: pulse in Hold - starts and ends at the layer's size (a seamless loop)");
}

void PlayerFrames()
{
	td::Doc d = Sample();
	d.loopHold = false;
	const double dt = 1.0 / 50.0;
	td::Player pl;
	pl.Start(d);
	bool inOk = pl.phase == td::Player::Phase::In && Near(pl.t, 0.0);
	int frames = 0;
	while (pl.phase == td::Player::Phase::In && frames < 1000) {
		pl.Advance(d, dt);
		frames++;
		if (pl.phase == td::Player::Phase::In)
			inOk = inOk && Near(pl.t, frames * dt, 1e-9);
	}
	Check(inOk && frames == 25, "title player: In of 0.5 s at 50 fps is 25 frames, each at frame x 20 ms (" + std::to_string(frames) + ")");
	Check(pl.TakeEvents() == td::Player::Appeared && Near(pl.t, d.inEnd), "title player: «appeared» when the In has played");
	for (int i = 0; i < 100; i++)
		pl.Advance(d, dt);
	Check(pl.phase == td::Player::Phase::Hold && Near(pl.t, d.inEnd), "title player: Hold stays at the end of the In (no loop keys)");
	pl.Leave(d);
	Check(pl.phase == td::Player::Phase::Out && Near(pl.t, d.outStart), "title player: leaving starts the Out at its marker");
	int out = 0;
	while (pl.phase == td::Player::Phase::Out && out < 1000) {
		pl.Advance(d, dt);
		out++;
	}
	Check(out == 20 && pl.phase == td::Player::Phase::Hidden, "title player: Out of 0.4 s = 20 frames, then gone (" + std::to_string(out) + ")");
	Check(pl.TakeEvents() == td::Player::Gone, "title player: «gone» when the Out has played");
	/* the loop of Hold */
	td::Doc l = d;
	l.loopHold = true;
	pl.Start(l);
	for (int i = 0; i < 25 + 150; i++) /* In, then 3 s of Hold (2 s long): 1 s into its second round */
		pl.Advance(l, dt);
	Check(pl.phase == td::Player::Phase::Hold && Near(pl.t, l.inEnd + 1.0, 1e-6), "title player: Hold loops its part of the time line");
	/* a 0 s In: appears at once */
	td::Doc z = d;
	z.inEnd = 0.0;
	pl = td::Player();
	pl.Start(z);
	Check(pl.phase == td::Player::Phase::Hold && pl.TakeEvents() == td::Player::Appeared, "title player: no In - stands at once");
}

void JsonRoundTrip()
{
	td::Doc d = Sample();
	d.assets.push_back({"img1", "logo.png", td::Base64Encode({1, 2, 3, 250, 251})});
	d.layers[0].grad.on = true;
	d.layers[0].grad.stops = {{0.0, 0xFF0000FF}, {1.0, 0xFFFF0000}};
	d.data.columns = {"Имя", "Должность"};
	d.data.rows = {{"Анна", "Режиссёр"}, {"Ерлан", "Оператор"}};
	const std::string j = td::ToJson(d);
	td::Doc back;
	Check(td::FromJson(j, back) && td::ToJson(back) == j, "title file: JSON -> document -> JSON is the same");
	Check(back.assets.size() == 1 && td::Base64Decode(back.assets[0].data) == std::vector<uint8_t>({1, 2, 3, 250, 251}),
	      "title file: a picture inside (base64) comes back byte for byte");
	td::Doc bad;
	Check(!td::FromJson("{\"format\":\"something\"}", bad) && !td::FromJson("not json", bad), "title file: other files refused");
	const std::vector<uint8_t> bytes = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 254, 255};
	bool b64 = true;
	for (size_t n = 0; n <= bytes.size(); n++) {
		std::vector<uint8_t> part(bytes.begin(), bytes.begin() + n);
		b64 = b64 && td::Base64Decode(td::Base64Encode(part)) == part;
	}
	Check(b64, "title file: base64 of every length");
}

void Data()
{
	td::DataRows rows;
	Check(td::ParseCsv("\xEF\xBB\xBFИмя;Должность\r\n\"Әсел Қанатқызы\";\"Режиссёр; монтаж\"\r\nЕрлан;\"Оператор \"\"А\"\"\"\r\n", rows) &&
		      rows.columns.size() == 2 && rows.rows.size() == 2 && rows.rows[0][0] == "Әсел Қанатқызы" &&
		      rows.rows[0][1] == "Режиссёр; монтаж" && rows.rows[1][1] == "Оператор \"А\"",
	      "title data: CSV with a BOM, «;», quotes and Kazakh letters");
	td::DataRows tabs;
	Check(td::ParseCsv("Name\tTitle\nA\tB\n", tabs) && tabs.columns[1] == "Title" && tabs.rows[0][1] == "B", "title data: CSV with tabs");
	const auto v = td::RowValues(rows, 1);
	Check(v.count("имя") && v.at("имя") == "Ерлан", "title data: a row's values by field name (any case)");
	Check(td::Lower("ӘҒҚҢӨҰҮҺІ Имя ABC") == "әғқңөұүһі имя abc", "title data: Kazakh and Russian capitals to small letters");
}

void Templates()
{
	bool all = true;
	for (const myobs::TitleTemplate &t : myobs::TitleTemplates()) {
		const td::Doc d = td::BuiltinTemplate(t.id, 1920, 1080);
		const bool hasText = std::any_of(d.layers.begin(), d.layers.end(), [](const td::Layer &l) { return td::IsTextLayer(l.type); });
		td::Doc back;
		const bool ok = !d.layers.empty() && hasText && d.tpl == t.id && td::FromJson(td::ToJson(d), back);
		if (!ok)
			std::printf("   template %s: %zu layers\n", t.id, d.layers.size());
		all = all && ok;
	}
	Check(all, "title templates: the 8 templates of before in the new format (layers, texts, saved and read back)");
	const td::Doc lower = td::BuiltinTemplate("lower_modern", 1920, 1080);
	const std::vector<std::string> fields = lower.Fields();
	Check(fields.size() == 2 && fields[0] == "Имя" && fields[1] == "Должность", "title templates: a lower third has the fields «Имя», «Должность»");
	/* the legacy slide: the whole title (its group) slides in from the left over 0.5 s */
	const int g = lower.Find("title");
	Check(g >= 0 && lower.layers[g].type == td::LayerType::Group && td::Value(lower.layers[g], td::Prop::X, 0.0) < 0.0 &&
		      Near(td::Value(lower.layers[g], td::Prop::X, 0.5), lower.layers[g].Get(td::Prop::X)) && Near(lower.inEnd, 0.5),
	      "title templates: the old slide animation becomes the group's In (from off the canvas to its place in 0.5 s)");
	const td::Doc clock = td::BuiltinTemplate("clock", 1920, 1080);
	Check(std::any_of(clock.layers.begin(), clock.layers.end(), [](const td::Layer &l) { return l.type == td::LayerType::Timer && l.text == "{clock}"; }),
	      "title templates: the clock is a timer / clock layer with {clock}");
}

void Geometry()
{
	td::Doc d;
	td::Layer g = td::NewLayer(d, td::LayerType::Group);
	g.id = "g";
	g.Set(td::Prop::AnchorX, 0);
	g.Set(td::Prop::AnchorY, 0);
	g.Set(td::Prop::X, 100);
	g.Set(td::Prop::Y, 50);
	g.Set(td::Prop::Rotation, 90);
	d.layers.push_back(g);
	td::Layer r = td::NewLayer(d, td::LayerType::Rect);
	r.parent = "g";
	r.Set(td::Prop::AnchorX, 0);
	r.Set(td::Prop::AnchorY, 0);
	r.Set(td::Prop::X, 10);
	r.Set(td::Prop::Y, 0);
	d.layers.push_back(r);
	double x, y;
	td::CanvasMatrix(d, 1, 0.0, nullptr).Map(0, 0, x, y);
	Check(Near(x, 100.0, 1e-6) && Near(y, 60.0, 1e-6), "title geometry: a layer in a turned group (90°) - its corner turned with the group");
	const td::Affine m = td::CanvasMatrix(d, 1, 0.0, nullptr), inv = m.Inverse();
	double bx, by;
	inv.Map(x, y, bx, by);
	Check(Near(bx, 0.0, 1e-9) && Near(by, 0.0, 1e-9), "title geometry: the inverse maps back");
	const std::vector<int> order = td::DrawOrder(d);
	Check(order.size() == 2 && order[0] == 0 && order[1] == 1, "title geometry: a group, then its layers");
}

void Run()
{
	Curves();
	Presets();
	PlayerFrames();
	JsonRoundTrip();
	Data();
	Templates();
	Geometry();
}

} // namespace tdunit
