// MyOBS Title Designer: the style library (ready titles drawn in the document format) and the animation
// presets for a whole title. See titledoc.hpp (Styles, StyleDoc, MotionPresets, ApplyMotionPreset).
//
// Every style is laid out on a 1920 x 1080 canvas and scaled to the project's canvas: places by the
// canvas' width and height, sizes (boxes, fonts, outlines, shadows) by the smaller of the two factors.
// Texts of names and positions are data fields («Имя», «Должность», «Заголовок»...), so the tile «Текст»,
// data rows and hot keys fill them as in every other title.
#include "titledoc.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

namespace myobs {
namespace title {

namespace {

/* 0xAABBGGRR from r, g, b, a */
constexpr uint32_t C(uint32_t r, uint32_t g, uint32_t b, uint32_t a = 255)
{
	return (a << 24) | (b << 16) | (g << 8) | r;
}
constexpr uint32_t kWhite = C(255, 255, 255), kBlack = C(0, 0, 0), kRed = C(226, 35, 45), kDark = C(18, 20, 24, 235),
		   kGrey = C(205, 210, 218), kCyan = C(40, 220, 255), kGold = C(244, 190, 70), kBlue = C(28, 96, 220);

struct Builder {
	Doc d;
	Builder()
	{
		d.w = 1920;
		d.h = 1080;
		d.projectSize = true;
	}
	void Times(double inEnd, double outStart, double end)
	{
		d.inEnd = inEnd;
		d.outStart = outStart;
		d.end = end;
	}
	Layer &Add(LayerType type, const std::string &id, const std::string &name, const std::string &parent, double x, double y, double w,
		   double h, double ax, double ay)
	{
		Layer l = NewLayer(d, type);
		l.id = id;
		l.name = name;
		l.parent = parent;
		l.Set(Prop::X, x);
		l.Set(Prop::Y, y);
		l.Set(Prop::W, w);
		l.Set(Prop::H, h);
		l.Set(Prop::AnchorX, ax);
		l.Set(Prop::AnchorY, ay);
		l.in = SimpleAnim();
		l.out = SimpleAnim();
		l.loop = SimpleAnim();
		l.loop.dur = 1.0;
		d.layers.push_back(l);
		return d.layers.back();
	}
	Layer &Group(const std::string &id, const std::string &name, double x, double y, double w, double h, double ax = 0, double ay = 0)
	{
		return Add(LayerType::Group, id, name, "", x, y, w, h, ax, ay);
	}
	Layer &Rect(const std::string &id, const std::string &name, const std::string &parent, double x, double y, double w, double h,
		    uint32_t fill, double ax = 0, double ay = 0)
	{
		Layer &l = Add(LayerType::Rect, id, name, parent, x, y, w, h, ax, ay);
		l.fill = fill;
		return l;
	}
	Layer &Text(const std::string &id, const std::string &name, const std::string &parent, const std::string &text,
		    const std::string &field, double x, double y, double w, double h, double size, bool bold, uint32_t color, int align = 0,
		    double ax = 0, double ay = 0, const char *font = "Segoe UI")
	{
		Layer &l = Add(field.empty() && (text.find("{timer}") != std::string::npos || text.find("{clock}") != std::string::npos)
				       ? LayerType::Timer
				       : LayerType::Text,
			       id, name, parent, x, y, w, h, ax, ay);
		l.text = text;
		l.field = field;
		l.size = size;
		l.bold = bold;
		l.fill = color;
		l.align = align;
		l.valign = 1;
		l.wrap = false;
		l.shrink = true;
		l.font = font;
		return l;
	}
};

void In(Layer &l, Preset p, double dur, double delay = 0.0, SimpleEase e = SimpleEase::EaseOut)
{
	l.in.preset = (int)p;
	l.in.dur = dur;
	l.in.delay = delay;
	l.in.ease = e;
}
void Out(Layer &l, Preset p, double dur, double delay = 0.0, SimpleEase e = SimpleEase::EaseIn)
{
	l.out.preset = (int)p;
	l.out.dur = dur;
	l.out.delay = delay;
	l.out.ease = e;
}
void Loop(Layer &l, LoopPreset p, double dur, double amount = 0.0, SimpleEase e = SimpleEase::EaseInOut)
{
	l.loop.preset = (int)p;
	l.loop.dur = dur;
	l.loop.amount = amount;
	l.loop.ease = e;
}
void Shadow(Layer &l, uint32_t color, double dist, double blur, double angle = 45.0)
{
	l.shadow = true;
	l.shadowColor = color;
	l.shadowDist = dist;
	l.shadowBlur = blur;
	l.shadowAngle = angle;
}
void Outline(Layer &l, uint32_t color, double w)
{
	l.outline = true;
	l.outlineColor = color;
	l.outlineW = w;
}
void Gradient2(Layer &l, uint32_t a, uint32_t b, double angle)
{
	l.grad.on = true;
	l.grad.type = 0;
	l.grad.angle = angle;
	l.grad.stops = {{0.0, a}, {1.0, b}};
}
void FitTo(Layer &l, std::vector<std::string> ids, double pad, double extra = 0.0)
{
	l.fitIds = std::move(ids);
	l.fitPad = pad;
	l.fitExtra = extra;
}

/* ---- the styles ---- */

using Make = std::function<void(Builder &)>;
struct Style {
	StyleInfo info;
	Make make;
};

const std::vector<Style> &All()
{
	static const std::vector<Style> list = {
		/* ======== lower thirds ======== */
		{{"lt_accent", "Lower thirds", "Accent bar and plate"},
		 [](Builder &b) {
			 b.Times(1.0, 5.0, 6.0);
			 Layer &g = b.Group("plate", "Plate", 140, 840, 1200, 140);
			 In(g, Preset::None, 0.0);
			 Layer &bar = b.Rect("accent", "Accent", "plate", 0, 0, 12, 140, kRed);
			 In(bar, Preset::Unfold, 0.35, 0.0, SimpleEase::EaseOut);
			 Out(bar, Preset::Unfold, 0.3, 0.25);
			 Layer &box = b.Rect("box", "Box", "plate", 12, 0, 700, 140, kDark);
			 FitTo(box, {"name", "role"}, 34);
			 In(box, Preset::WipeLeft, 0.45, 0.15);
			 Out(box, Preset::WipeRight, 0.35);
			 Layer &n = b.Text("name", "Name", "plate", "Имя Фамилия", "Имя", 46, 16, 1100, 66, 50, true, kWhite);
			 In(n, Preset::Fade, 0.4, 0.4);
			 Out(n, Preset::Fade, 0.2);
			 Layer &r = b.Text("role", "Position", "plate", "Должность", "Должность", 46, 82, 1100, 44, 30, false, kGrey);
			 In(r, Preset::Fade, 0.4, 0.55);
			 Out(r, Preset::Fade, 0.2);
		 }},
		{{"lt_two_bars", "Lower thirds", "Two bars (name and position)"},
		 [](Builder &b) {
			 b.Times(1.0, 5.0, 6.0);
			 b.Group("plate", "Plate", 140, 830, 1200, 150);
			 Layer &nb = b.Rect("name_bar", "Name bar", "plate", 0, 0, 600, 84, kWhite);
			 FitTo(nb, {"name"}, 28);
			 In(nb, Preset::Stretch, 0.4, 0.0, SimpleEase::EaseOut);
			 Out(nb, Preset::Stretch, 0.35, 0.15);
			 Layer &rb = b.Rect("role_bar", "Position bar", "plate", 0, 84, 500, 56, kBlue);
			 FitTo(rb, {"role"}, 28);
			 In(rb, Preset::Stretch, 0.4, 0.15, SimpleEase::EaseOut);
			 Out(rb, Preset::Stretch, 0.35);
			 Layer &n = b.Text("name", "Name", "plate", "Имя Фамилия", "Имя", 28, 4, 1100, 76, 48, true, C(20, 22, 26));
			 In(n, Preset::Fade, 0.35, 0.3);
			 Out(n, Preset::Fade, 0.2);
			 Layer &r = b.Text("role", "Position", "plate", "Должность", "Должность", 28, 88, 1100, 48, 28, false, kWhite);
			 In(r, Preset::Fade, 0.35, 0.45);
			 Out(r, Preset::Fade, 0.2);
		 }},
		{{"lt_minimal", "Lower thirds", "Minimal: text and a line"},
		 [](Builder &b) {
			 b.Times(1.0, 5.0, 6.0);
			 b.Group("plate", "Plate", 150, 850, 1100, 130);
			 Layer &n = b.Text("name", "Name", "plate", "Имя Фамилия", "Имя", 0, 0, 1100, 70, 54, true, kWhite);
			 Shadow(n, C(0, 0, 0, 170), 3, 6);
			 In(n, Preset::WipeTop, 0.5, 0.2);
			 Out(n, Preset::WipeBottom, 0.35);
			 Layer &line = b.Rect("line", "Line", "plate", 0, 76, 420, 4, kGold);
			 In(line, Preset::Stretch, 0.45, 0.0, SimpleEase::EaseInOut);
			 Out(line, Preset::Stretch, 0.35, 0.2);
			 Layer &r = b.Text("role", "Position", "plate", "Должность", "Должность", 0, 88, 1100, 42, 30, false, kGrey);
			 Shadow(r, C(0, 0, 0, 170), 2, 5);
			 In(r, Preset::WipeBottom, 0.5, 0.35);
			 Out(r, Preset::WipeTop, 0.35);
		 }},
		{{"lt_glass", "Lower thirds", "Glass plate"},
		 [](Builder &b) {
			 b.Times(1.0, 5.0, 6.0);
			 Layer &g = b.Group("plate", "Plate", 140, 836, 900, 150);
			 In(g, Preset::SlideBlurLeft, 0.55, 0.0, SimpleEase::EaseOut);
			 Out(g, Preset::SlideBlurLeft, 0.45, 0.0, SimpleEase::EaseIn);
			 Layer &box = b.Rect("box", "Glass", "plate", 0, 0, 700, 150, C(255, 255, 255, 46));
			 Gradient2(box, C(255, 255, 255, 70), C(255, 255, 255, 20), 90);
			 box.radius = 22;
			 box.stroke = C(255, 255, 255, 120);
			 box.strokeW = 1.5;
			 FitTo(box, {"name", "role"}, 36);
			 Layer &n = b.Text("name", "Name", "plate", "Имя Фамилия", "Имя", 36, 20, 1100, 66, 50, true, kWhite);
			 Shadow(n, C(0, 0, 0, 120), 2, 6);
			 Layer &r = b.Text("role", "Position", "plate", "Должность", "Должность", 36, 88, 1100, 42, 30, false, C(235, 240, 248));
			 Shadow(r, C(0, 0, 0, 120), 2, 6);
		 }},
		{{"lt_neon", "Lower thirds", "Neon"},
		 [](Builder &b) {
			 b.Times(1.2, 5.0, 6.0);
			 Layer &g = b.Group("plate", "Plate", 140, 836, 900, 150);
			 In(g, Preset::Fade, 0.15);
			 Out(g, Preset::Fade, 0.4);
			 Layer &box = b.Rect("box", "Box", "plate", 0, 0, 700, 150, C(8, 10, 20, 225));
			 box.radius = 14;
			 box.stroke = kCyan;
			 box.strokeW = 3;
			 Shadow(box, kCyan, 0, 14);
			 FitTo(box, {"name", "role"}, 36);
			 In(box, Preset::WipeLeft, 0.5, 0.1);
			 Layer &n = b.Text("name", "Name", "plate", "Имя Фамилия", "Имя", 36, 18, 1100, 66, 50, true, kWhite);
			 Shadow(n, kCyan, 0, 10);
			 In(n, Preset::Blur, 0.5, 0.45);
			 Loop(n, LoopPreset::Breathe, 2.0);
			 Layer &r = b.Text("role", "Position", "plate", "Должность", "Должность", 36, 88, 1100, 42, 30, false, kCyan);
			 In(r, Preset::Fade, 0.4, 0.65);
		 }},
		{{"lt_flip3d", "Lower thirds", "3D: plate flips in"},
		 [](Builder &b) {
			 b.Times(1.0, 5.0, 6.0);
			 Layer &g = b.Group("plate", "Plate", 140 + 450, 836 + 75, 900, 150, 50, 50);
			 In(g, Preset::FlipX, 0.7, 0.0, SimpleEase::Back);
			 Out(g, Preset::FlipX, 0.5, 0.0, SimpleEase::EaseIn);
			 Layer &box = b.Rect("box", "Box", "plate", 0, 0, 900, 150, kBlue);
			 Gradient2(box, C(36, 120, 240), C(16, 50, 140), 90);
			 box.radius = 10;
			 Layer &n = b.Text("name", "Name", "plate", "Имя Фамилия", "Имя", 40, 18, 820, 66, 50, true, kWhite);
			 (void)n;
			 b.Text("role", "Position", "plate", "Должность", "Должность", 40, 88, 820, 42, 30, false, C(210, 225, 255));
		 }},
		{{"lt_door3d", "Lower thirds", "3D: plate opens like a door"},
		 [](Builder &b) {
			 b.Times(1.0, 5.0, 6.0);
			 Layer &g = b.Group("plate", "Plate", 140, 836, 900, 150, 0, 0);
			 In(g, Preset::Door, 0.8, 0.0, SimpleEase::EaseOut);
			 Out(g, Preset::Door, 0.6, 0.0, SimpleEase::EaseIn);
			 Layer &bar = b.Rect("accent", "Accent", "plate", 0, 0, 14, 150, kGold);
			 (void)bar;
			 b.Rect("box", "Box", "plate", 14, 0, 886, 150, kDark);
			 b.Text("name", "Name", "plate", "Имя Фамилия", "Имя", 50, 18, 820, 66, 50, true, kWhite);
			 b.Text("role", "Position", "plate", "Должность", "Должность", 50, 88, 820, 42, 30, false, kGold);
		 }},
		{{"lt_sport", "Lower thirds", "Sport: number and player"},
		 [](Builder &b) {
			 b.Times(1.0, 5.0, 6.0);
			 b.Group("plate", "Plate", 140, 830, 1000, 150);
			 Layer &sq = b.Rect("num_box", "Number box", "plate", 0, 0, 150, 150, kRed);
			 In(sq, Preset::Pop, 0.45, 0.0, SimpleEase::Back);
			 Out(sq, Preset::Pop, 0.35, 0.2, SimpleEase::Back);
			 Layer &num = b.Text("number", "Number", "plate", "10", "Номер", 75, 75, 140, 120, 92, true, kWhite, 1, 50, 50, "Bahnschrift");
			 In(num, Preset::Fade, 0.3, 0.3);
			 Out(num, Preset::Fade, 0.15);
			 Layer &box = b.Rect("box", "Box", "plate", 150, 0, 600, 150, C(250, 250, 250));
			 FitTo(box, {"name", "team"}, 30);
			 In(box, Preset::WipeLeft, 0.45, 0.2);
			 Out(box, Preset::WipeRight, 0.35);
			 Layer &n = b.Text("name", "Name", "plate", "ИМЯ ФАМИЛИЯ", "Имя", 180, 14, 900, 74, 58, true, C(20, 22, 26), 0, 0, 0, "Bahnschrift");
			 n.caps = true;
			 In(n, Preset::Fade, 0.3, 0.45);
			 Out(n, Preset::Fade, 0.15);
			 Layer &t = b.Text("team", "Team", "plate", "Команда", "Команда", 180, 92, 900, 44, 30, false, kRed, 0, 0, 0, "Bahnschrift");
			 In(t, Preset::Fade, 0.3, 0.6);
			 Out(t, Preset::Fade, 0.15);
		 }},

		/* ======== news ======== */
		{{"news_breaking", "News", "Breaking news"},
		 [](Builder &b) {
			 b.Times(1.0, 8.0, 9.0);
			 b.Group("bar", "Bar", 0, 830, 1920, 150);
			 Layer &strip = b.Rect("strip", "Strip", "bar", 0, 20, 1920, 110, C(180, 16, 26));
			 Gradient2(strip, C(205, 24, 34), C(140, 10, 18), 90);
			 In(strip, Preset::WipeLeft, 0.45);
			 Out(strip, Preset::WipeRight, 0.4, 0.2);
			 Layer &tag = b.Rect("tag", "Tag", "bar", 120, 0, 300, 60, kWhite);
			 In(tag, Preset::Pop, 0.4, 0.3, SimpleEase::Back);
			 Out(tag, Preset::Pop, 0.3, 0.0, SimpleEase::Back);
			 Layer &tt = b.Text("tag_text", "Tag text", "bar", "СРОЧНО", "Метка", 120, 0, 300, 60, 38, true, C(200, 16, 26), 1, 0, 0,
					    "Bahnschrift");
			 In(tt, Preset::Fade, 0.2, 0.55);
			 Out(tt, Preset::Fade, 0.1);
			 Loop(tt, LoopPreset::Blink, 1.0, 40);
			 Layer &h = b.Text("headline", "Headline", "bar", "Главная новость часа", "Заголовок", 120, 66, 1680, 64, 48, true, kWhite);
			 In(h, Preset::SlideBlurRight, 0.5, 0.35, SimpleEase::EaseOut);
			 Out(h, Preset::Fade, 0.25);
		 }},
		{{"news_ticker", "News", "Ticker (running line)"},
		 [](Builder &b) {
			 b.Times(0.6, 40.6, 41.2);
			 Layer &bar = b.Rect("bar", "Bar", "", 0, 990, 1920, 70, kDark);
			 In(bar, Preset::SlideBottom, 0.4);
			 Out(bar, Preset::SlideBottom, 0.4, 0.1);
			 Layer &t = b.Text("ticker", "Running text", "", "Новости дня  •  Курс валют  •  Погода в Алматы  •  Анонс вечернего эфира  •",
					   "Бегущая строка", 1920, 1025, 2400, 66, 36, false, kWhite, 0, 0, 50);
			 t.shrink = false;
			 Loop(t, LoopPreset::Crawl, 20.0, 0.0, SimpleEase::Linear);
			 In(t, Preset::Fade, 0.3, 0.3);
			 Out(t, Preset::Fade, 0.3);
			 Layer &lab = b.Rect("label", "Label", "", 0, 990, 260, 70, kRed);
			 In(lab, Preset::SlideLeft, 0.4, 0.1);
			 Out(lab, Preset::SlideLeft, 0.35);
			 Layer &lt = b.Text("label_text", "Label text", "", "НОВОСТИ", "Метка", 130, 1025, 240, 60, 34, true, kWhite, 1, 50, 50,
					    "Bahnschrift");
			 In(lt, Preset::SlideLeft, 0.4, 0.1);
			 Out(lt, Preset::SlideLeft, 0.35);
		 }},
		{{"news_headline", "News", "Headline with clock"},
		 [](Builder &b) {
			 b.Times(1.0, 8.0, 9.0);
			 Layer &g = b.Group("bar", "Bar", 0, 860, 1920, 120);
			 In(g, Preset::Unfold, 0.4);
			 Out(g, Preset::Unfold, 0.35);
			 b.Rect("strip", "Strip", "bar", 100, 0, 1720, 110, C(248, 248, 250));
			 b.Rect("live", "LIVE box", "bar", 100, 0, 170, 110, kRed);
			 Layer &lv = b.Text("live_text", "LIVE text", "bar", "LIVE", "", 100, 0, 170, 110, 40, true, kWhite, 1, 0, 0, "Bahnschrift");
			 Loop(lv, LoopPreset::Blink, 1.2, 50);
			 Layer &h = b.Text("headline", "Headline", "bar", "Заголовок новости", "Заголовок", 300, 0, 1300, 110, 50, true, C(16, 18, 22));
			 In(h, Preset::TypeWords, 0.8, 0.35, SimpleEase::Linear);
			 b.Rect("clock_box", "Clock box", "bar", 1640, 0, 180, 110, C(16, 18, 22));
			 b.Text("clock", "Clock", "bar", "{clock}", "", 1640, 0, 180, 110, 42, true, kWhite, 1, 0, 0, "Bahnschrift");
		 }},

		/* ======== full screen ======== */
		{{"fs_title_3d", "Full screen", "3D title: from the distance, away at the viewer"},
		 [](Builder &b) {
			 b.Times(1.2, 5.0, 6.0);
			 Layer &g = b.Group("title", "Title", 960, 540, 1600, 360, 50, 50);
			 In(g, Preset::FlyFar, 1.1, 0.0, SimpleEase::EaseOut);
			 Out(g, Preset::FlyCamera, 0.9, 0.0, SimpleEase::EaseIn);
			 Loop(g, LoopPreset::Float3D, 4.0, 6);
			 Layer &t = b.Text("headline", "Title", "title", "ЗАГОЛОВОК", "Заголовок", 800, 140, 1600, 200, 150, true, kGold, 1, 50, 50,
					   "Bahnschrift");
			 t.caps = true;
			 Outline(t, C(60, 30, 0), 4);
			 Shadow(t, C(0, 0, 0, 200), 10, 16);
			 Layer &s = b.Text("sub", "Subtitle", "title", "подзаголовок", "Подзаголовок", 800, 300, 1600, 70, 52, false, kWhite, 1, 50, 50);
			 Shadow(s, C(0, 0, 0, 200), 4, 10);
		 }},
		{{"fs_chapter", "Full screen", "Chapter"},
		 [](Builder &b) {
			 b.Times(1.2, 5.0, 6.0);
			 Layer &k = b.Text("kicker", "Chapter number", "", "ГЛАВА 1", "Глава", 960, 420, 800, 60, 36, true, kGold, 1, 50, 50, "Bahnschrift");
			 k.letter = 10;
			 In(k, Preset::Fade, 0.5);
			 Out(k, Preset::Fade, 0.4);
			 Layer &l1 = b.Rect("line_l", "Line left", "", 700, 420, 120, 3, kGold, 100, 50);
			 In(l1, Preset::Stretch, 0.5, 0.1);
			 Out(l1, Preset::Stretch, 0.4);
			 Layer &l2 = b.Rect("line_r", "Line right", "", 1220, 420, 120, 3, kGold, 0, 50);
			 In(l2, Preset::Stretch, 0.5, 0.1);
			 Out(l2, Preset::Stretch, 0.4);
			 Layer &t = b.Text("headline", "Title", "", "Название главы", "Заголовок", 960, 530, 1700, 150, 110, true, kWhite, 1, 50, 50, "Georgia");
			 Shadow(t, C(0, 0, 0, 200), 6, 14);
			 In(t, Preset::Zoom, 0.8, 0.2, SimpleEase::EaseOut);
			 Out(t, Preset::Zoom, 0.6);
		 }},
		{{"fs_quote", "Full screen", "Quote card"},
		 [](Builder &b) {
			 b.Times(1.0, 8.0, 9.0);
			 Layer &bg = b.Rect("panel", "Panel", "", 960, 540, 1500, 640, C(10, 12, 16, 220), 50, 50);
			 bg.radius = 24;
			 In(bg, Preset::Fade, 0.5);
			 Out(bg, Preset::Fade, 0.5, 0.2);
			 Layer &q = b.Text("mark", "Quote mark", "", "«", "", 300, 330, 200, 200, 220, true, kGold, 0, 0, 50, "Georgia");
			 In(q, Preset::Pop, 0.5, 0.2, SimpleEase::Back);
			 Out(q, Preset::Fade, 0.3);
			 Layer &t = b.Text("quote", "Quote", "", "Текст цитаты в две-три строки, крупно и спокойно.", "Цитата", 960, 520, 1200, 330, 64, false,
					   kWhite, 1, 50, 50, "Georgia");
			 t.italic = true;
			 t.wrap = true;
			 In(t, Preset::TypeWords, 1.6, 0.4, SimpleEase::Linear);
			 Out(t, Preset::Fade, 0.4);
			 Layer &a = b.Text("author", "Author", "", "— Автор", "Автор", 1580, 760, 1000, 60, 40, true, kGold, 2, 100, 50);
			 In(a, Preset::SlideBlurRight, 0.5, 1.8);
			 Out(a, Preset::Fade, 0.3);
		 }},
		{{"fs_credits", "Full screen", "Credits (roll up)"},
		 [](Builder &b) {
			 b.Times(0.5, 30.5, 31.0);
			 Layer &t = b.Text("credits", "Credits", "",
					   "РЕЖИССЁР\nИмя Фамилия\n\nОПЕРАТОРЫ\nИмя Фамилия\nИмя Фамилия\n\nЗВУК\nИмя Фамилия\n\nМОНТАЖ\nИмя Фамилия\n\n"
					   "Спасибо за внимание",
					   "Титры", 960, 540, 1400, 1200, 46, false, kWhite, 1, 50, 50);
			 t.wrap = true;
			 t.shrink = false;
			 t.valign = 0;
			 t.line = 1.25;
			 Shadow(t, C(0, 0, 0, 200), 3, 6);
			 Loop(t, LoopPreset::Roll, 30.0, 0.0, SimpleEase::Linear);
			 In(t, Preset::Fade, 0.4);
			 Out(t, Preset::Fade, 0.4);
		 }},
		{{"fs_tumble", "Full screen", "3D: words tumble in"},
		 [](Builder &b) {
			 b.Times(1.6, 5.0, 6.4);
			 const char *w[3] = {"ДОБРО", "ПОЖАЛОВАТЬ", "В ЭФИР"};
			 const char *f[3] = {"Слово 1", "Слово 2", "Слово 3"};
			 for (int i = 0; i < 3; i++) {
				 Layer &t = b.Text(std::string("word") + std::to_string(i + 1), std::string("Word ") + std::to_string(i + 1), "", w[i], f[i],
						   960, 380 + i * 160, 1700, 150, 120, true, i == 1 ? kGold : kWhite, 1, 50, 50, "Bahnschrift");
				 Shadow(t, C(0, 0, 0, 200), 8, 14);
				 In(t, Preset::Tumble, 0.9, i * 0.25, SimpleEase::EaseOut);
				 Out(t, Preset::Tumble, 0.7, (2 - i) * 0.2, SimpleEase::EaseIn);
			 }
		 }},

		/* ======== timers and clocks ======== */
		{{"tm_big", "Timers and clocks", "Big countdown with a bar"},
		 [](Builder &b) {
			 b.Times(0.8, 5.0, 5.8);
			 Layer &l = b.Text("label", "Label", "", "ДО НАЧАЛА", "Надпись", 960, 330, 1200, 80, 52, true, kGold, 1, 50, 50, "Bahnschrift");
			 l.letter = 8;
			 In(l, Preset::Fade, 0.5);
			 Out(l, Preset::Fade, 0.4);
			 Layer &t = b.Text("timer", "Timer", "", "{timer}", "", 960, 520, 1400, 300, 260, true, kWhite, 1, 50, 50, "Bahnschrift");
			 Shadow(t, C(0, 0, 0, 200), 8, 18);
			 In(t, Preset::Zoom, 0.7, 0.1);
			 Out(t, Preset::Zoom, 0.5);
			 Layer &bg = b.Rect("bar_bg", "Bar background", "", 960, 720, 900, 16, C(255, 255, 255, 60), 50, 50);
			 bg.radius = 8;
			 In(bg, Preset::Stretch, 0.5, 0.2);
			 Out(bg, Preset::Stretch, 0.4);
			 Layer &bar = b.Rect("bar", "Bar (time left)", "", 960, 720, 900, 16, kGold, 50, 50);
			 bar.radius = 8;
			 bar.timerBar = 1;
			 In(bar, Preset::Stretch, 0.5, 0.2);
			 Out(bar, Preset::Stretch, 0.4);
		 }},
		{{"tm_corner", "Timers and clocks", "Countdown in the corner"},
		 [](Builder &b) {
			 b.Times(0.6, 5.0, 5.6);
			 Layer &g = b.Group("box", "Box", 1820, 80, 320, 130, 100, 0);
			 In(g, Preset::SlideRight, 0.5);
			 Out(g, Preset::SlideRight, 0.4);
			 Layer &p = b.Rect("pill", "Plate", "box", 0, 0, 320, 130, kDark);
			 p.radius = 18;
			 b.Text("label", "Label", "box", "ДО ЭФИРА", "Надпись", 160, 30, 300, 40, 24, true, kGrey, 1, 50, 50);
			 b.Text("timer", "Timer", "box", "{timer}", "", 160, 78, 300, 70, 60, true, kWhite, 1, 50, 50, "Bahnschrift");
			 Layer &bar = b.Rect("bar", "Bar (time left)", "box", 20, 116, 280, 6, kRed);
			 bar.radius = 3;
			 bar.timerBar = 1;
		 }},
		{{"tm_clock", "Timers and clocks", "Clock in the corner"},
		 [](Builder &b) {
			 b.Times(0.6, 5.0, 5.6);
			 Layer &g = b.Group("box", "Box", 1820, 80, 240, 90, 100, 0);
			 In(g, Preset::Fade, 0.5);
			 Out(g, Preset::Fade, 0.4);
			 Layer &p = b.Rect("pill", "Plate", "box", 0, 0, 240, 90, C(0, 0, 0, 150));
			 p.radius = 45;
			 b.Text("clock", "Clock", "box", "{clock}", "", 120, 45, 220, 80, 52, true, kWhite, 1, 50, 50, "Bahnschrift");
		 }},
		{{"tm_flip3d", "Timers and clocks", "3D countdown card"},
		 [](Builder &b) {
			 b.Times(0.9, 5.0, 5.8);
			 Layer &g = b.Group("card", "Card", 960, 540, 900, 420, 50, 50);
			 In(g, Preset::FlipY, 0.8, 0.0, SimpleEase::Back);
			 Out(g, Preset::FlyFar, 0.7, 0.0, SimpleEase::EaseIn);
			 Loop(g, LoopPreset::Swing3D, 6.0, 8);
			 Layer &p = b.Rect("plate", "Plate", "card", 0, 0, 900, 420, kBlue);
			 Gradient2(p, C(40, 110, 240), C(12, 40, 120), 90);
			 p.radius = 28;
			 b.Text("label", "Label", "card", "СТАРТ ЧЕРЕЗ", "Надпись", 450, 90, 800, 70, 44, true, C(210, 225, 255), 1, 50, 50, "Bahnschrift");
			 b.Text("timer", "Timer", "card", "{timer}", "", 450, 250, 860, 240, 200, true, kWhite, 1, 50, 50, "Bahnschrift");
			 Layer &bar = b.Rect("bar", "Bar (time left)", "card", 60, 380, 780, 10, kWhite);
			 bar.radius = 5;
			 bar.timerBar = 1;
		 }},

		/* ======== social and bugs ======== */
		{{"so_live", "Social and bugs", "LIVE bug"},
		 [](Builder &b) {
			 b.Times(0.5, 5.0, 5.5);
			 Layer &g = b.Group("bug", "Bug", 100, 80, 300, 76);
			 In(g, Preset::Pop, 0.45, 0.0, SimpleEase::Back);
			 Out(g, Preset::Pop, 0.35, 0.0, SimpleEase::Back);
			 Layer &p = b.Rect("pill", "Plate", "bug", 0, 0, 300, 76, kRed);
			 p.radius = 38;
			 FitTo(p, {"text"}, 26, 44);
			 Layer &dot = b.Add(LayerType::Ellipse, "dot", "Dot", "bug", 42, 38, 22, 22, 50, 50);
			 dot.fill = kWhite;
			 Loop(dot, LoopPreset::Blink, 1.0, 85);
			 b.Text("text", "Text", "bug", "В ЭФИРЕ", "Надпись", 66, 0, 400, 76, 34, true, kWhite, 0, 0, 0, "Bahnschrift");
		 }},
		{{"so_subscribe", "Social and bugs", "Subscribe"},
		 [](Builder &b) {
			 b.Times(0.7, 6.0, 6.6);
			 Layer &g = b.Group("btn", "Button", 960, 900, 620, 110, 50, 50);
			 In(g, Preset::Pop, 0.6, 0.0, SimpleEase::Back);
			 Out(g, Preset::Pop, 0.4, 0.0, SimpleEase::Back);
			 Loop(g, LoopPreset::Bob, 1.6, 10);
			 Layer &p = b.Rect("pill", "Plate", "btn", 0, 0, 620, 110, kRed);
			 p.radius = 55;
			 Shadow(p, C(0, 0, 0, 150), 6, 12);
			 b.Text("text", "Text", "btn", "ПОДПИСЫВАЙТЕСЬ", "Надпись", 310, 55, 580, 100, 46, true, kWhite, 1, 50, 50, "Bahnschrift");
		 }},
		{{"so_location", "Social and bugs", "Location tag"},
		 [](Builder &b) {
			 b.Times(0.8, 5.0, 5.8);
			 b.Group("tag", "Tag", 100, 90, 700, 80);
			 Layer &sq = b.Rect("mark", "Mark", "tag", 0, 0, 80, 80, kGold);
			 In(sq, Preset::Pop, 0.4, 0.0, SimpleEase::Back);
			 Out(sq, Preset::Pop, 0.3, 0.2, SimpleEase::Back);
			 Layer &dot = b.Add(LayerType::Ellipse, "pin", "Pin", "tag", 40, 40, 26, 26, 50, 50);
			 dot.fill = C(20, 22, 26);
			 In(dot, Preset::Fade, 0.2, 0.3);
			 Out(dot, Preset::Fade, 0.1);
			 Layer &box = b.Rect("box", "Box", "tag", 80, 0, 500, 80, kDark);
			 FitTo(box, {"place"}, 26);
			 In(box, Preset::WipeLeft, 0.4, 0.2);
			 Out(box, Preset::WipeRight, 0.3);
			 Layer &t = b.Text("place", "Place", "tag", "Алматы, Казахстан", "Место", 106, 0, 900, 80, 36, true, kWhite);
			 In(t, Preset::Fade, 0.3, 0.45);
			 Out(t, Preset::Fade, 0.15);
		 }},
		{{"so_channel", "Social and bugs", "Channel name in the corner"},
		 [](Builder &b) {
			 b.Times(0.8, 5.0, 5.8);
			 Layer &t = b.Text("channel", "Channel", "", "НАЗВАНИЕ КАНАЛА", "Канал", 1820, 80, 800, 60, 34, true, C(255, 255, 255, 200), 2, 100, 0,
					   "Bahnschrift");
			 t.letter = 4;
			 Shadow(t, C(0, 0, 0, 160), 2, 6);
			 In(t, Preset::Blur, 0.6);
			 Out(t, Preset::Blur, 0.5);
			 Loop(t, LoopPreset::Breathe, 4.0, 2);
		 }},
	};
	return list;
}

/* the 1920 x 1080 layout to the canvas */
void ScaleTo(Doc &d, uint32_t cw, uint32_t ch)
{
	const double fx = (cw ? cw : 1920) / 1920.0, fy = (ch ? ch : 1080) / 1080.0, k = std::min(fx, fy);
	d.w = (int)(cw ? cw : 1920);
	d.h = (int)(ch ? ch : 1080);
	if (std::fabs(fx - 1.0) < 1e-9 && std::fabs(fy - 1.0) < 1e-9)
		return;
	d.persp *= k;
	for (Layer &l : d.layers) {
		const bool top = l.parent.empty();
		/* a full-width layer on the canvas stays full width */
		const bool fullW = top && l.Get(Prop::W) >= 1919.0 && l.Get(Prop::X) <= 1.0;
		l.Set(Prop::X, l.Get(Prop::X) * (top ? fx : k));
		l.Set(Prop::Y, l.Get(Prop::Y) * (top ? fy : k));
		l.Set(Prop::W, l.Get(Prop::W) * (fullW ? fx : k));
		l.Set(Prop::H, l.Get(Prop::H) * k);
		l.Set(Prop::Z, l.Get(Prop::Z) * k);
		l.size *= k;
		l.letter *= k;
		l.radius *= k;
		l.strokeW *= k;
		l.outlineW *= k;
		l.shadowDist *= k;
		l.shadowBlur *= k;
		l.fitPad *= k;
		l.fitExtra *= k;
	}
}

} // namespace

const std::vector<StyleInfo> &Styles()
{
	static const std::vector<StyleInfo> list = []() {
		std::vector<StyleInfo> v;
		for (const Style &s : All())
			v.push_back(s.info);
		return v;
	}();
	return list;
}

bool StyleDoc(const std::string &id, uint32_t cw, uint32_t ch, Doc &out)
{
	for (const Style &s : All()) {
		if (id != s.info.id)
			continue;
		Builder b;
		s.make(b);
		ScaleTo(b.d, cw, ch);
		b.d.tpl = id;
		RegenerateAll(b.d);
		out = b.d;
		return true;
	}
	return false;
}

/* ---- motion presets for a whole title ---- */

namespace {
struct Motion {
	MotionPreset info;
	Preset in, out;
	double inDur, outDur;
	SimpleEase inEase, outEase;
	bool typeText; // text layers type in (by words), the rest as `in`
};
const std::vector<Motion> &Motions()
{
	static const std::vector<Motion> list = {
		{{"fade", "Fade"}, Preset::Fade, Preset::Fade, 0.5, 0.4, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
		{{"slide", "Slide in from the left, out to the left"}, Preset::SlideLeft, Preset::SlideLeft, 0.6, 0.45, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
		{{"fly_blur", "Fly through (motion blur)"}, Preset::SlideBlurRight, Preset::SlideBlurLeft, 0.5, 0.4, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
		{{"wipe", "Wipe"}, Preset::WipeLeft, Preset::WipeRight, 0.5, 0.4, SimpleEase::EaseInOut, SimpleEase::EaseInOut, false},
		{{"pop", "Pop"}, Preset::Pop, Preset::Pop, 0.45, 0.35, SimpleEase::Back, SimpleEase::Back, false},
		{{"zoom", "Zoom"}, Preset::Zoom, Preset::Zoom, 0.6, 0.5, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
		{{"drop", "Drop with a bounce"}, Preset::Drop, Preset::Drop, 0.7, 0.45, SimpleEase::Back, SimpleEase::EaseIn, false},
		{{"unfold", "Unfold"}, Preset::Unfold, Preset::Unfold, 0.45, 0.35, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
		{{"type", "Typewriter (texts), fade (the rest)"}, Preset::Fade, Preset::Fade, 0.4, 0.3, SimpleEase::EaseOut, SimpleEase::EaseIn, true},
		{{"flip3d", "3D flip"}, Preset::FlipX, Preset::FlipX, 0.7, 0.5, SimpleEase::Back, SimpleEase::EaseIn, false},
		{{"door3d", "3D door"}, Preset::Door, Preset::Door, 0.8, 0.6, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
		{{"fly3d", "3D: from the distance, away at the viewer"}, Preset::FlyFar, Preset::FlyCamera, 1.0, 0.8, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
		{{"spin3d", "3D spin"}, Preset::Spin3D, Preset::Spin3D, 0.9, 0.7, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
		{{"tumble3d", "3D tumble"}, Preset::Tumble, Preset::Tumble, 0.9, 0.7, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
		{{"none", "No animation (cut)"}, Preset::None, Preset::None, 0.0, 0.0, SimpleEase::EaseOut, SimpleEase::EaseIn, false},
	};
	return list;
}
} // namespace

const std::vector<MotionPreset> &MotionPresets()
{
	static const std::vector<MotionPreset> list = []() {
		std::vector<MotionPreset> v;
		for (const Motion &m : Motions())
			v.push_back(m.info);
		return v;
	}();
	return list;
}

void ApplyMotionPreset(Doc &d, const std::string &id, const std::vector<std::string> &ids, double stagger)
{
	const Motion *m = nullptr;
	for (const Motion &x : Motions())
		if (id == x.info.id)
			m = &x;
	if (!m)
		return;
	/* the layers: the chosen ones, or every layer on the canvas (a group moves as one) - bottom to top */
	std::vector<int> idx;
	for (int i : DrawOrder(d)) {
		const Layer &l = d.layers[(size_t)i];
		const bool chosen = ids.empty() ? l.parent.empty() : std::find(ids.begin(), ids.end(), l.id) != ids.end();
		if (chosen)
			idx.push_back(i);
	}
	stagger = std::clamp(stagger, 0.0, 2.0);
	double inLen = 0.0, outLen = 0.0;
	for (size_t k = 0; k < idx.size(); k++) {
		Layer &l = d.layers[(size_t)idx[k]];
		const bool type = m->typeText && IsTextLayer(l.type);
		l.in.preset = (int)(type ? Preset::TypeWords : m->in);
		l.in.dur = type ? std::max(0.6, m->inDur * 2.0) : m->inDur;
		l.in.delay = stagger * (double)k;
		l.in.ease = type ? SimpleEase::Linear : m->inEase;
		l.out.preset = (int)m->out;
		l.out.dur = m->outDur;
		l.out.delay = stagger * (double)(idx.size() - 1 - k); /* the last in goes first */
		l.out.ease = m->outEase;
		inLen = std::max(inLen, l.in.delay + l.in.dur);
		outLen = std::max(outLen, l.out.delay + l.out.dur);
	}
	/* the phases long enough for the animations */
	const double hold = std::max(0.5, d.outStart - d.inEnd);
	if (m->in != Preset::None)
		d.inEnd = std::max(inLen, 0.1);
	d.outStart = d.inEnd + hold;
	d.end = d.outStart + (m->out != Preset::None ? std::max(outLen, 0.1) : 0.0);
	RegenerateAll(d);
}

} // namespace title
} // namespace myobs
