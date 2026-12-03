/* Demo screenshots: `myobs.exe --demo-screenshots <folder>`.
 *
 * Builds a demo set of inputs (generated pictures), runs a small switching scenario and saves
 * screenshots of the main window. Monitors and tile thumbnails are captured from the engine
 * itself (rendered into a texture and read back), so the screenshots work on a machine without a
 * visible desktop as well (CI). Settings of the demo are kept apart from the user's settings. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>
#include "thumbs.hpp"
#include <graphics/graphics.h>
#include <graphics/vec4.h>

#include <QDir>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLinearGradient>
#include <QPainter>
#include <QSettings>
#include <QWidget>

#include <util/platform.h>

#include <atomic>
#include <cmath>
#include <thread>
#include <utility>
#include <vector>

namespace demo {

/* Renders a source (or the program output when source is null) into a w x h image. */
inline QImage Capture(obs_source_t *source, uint32_t w, uint32_t h)
{
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	QImage out;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *stage = gs_stagesurface_create(w, h, GS_RGBA);
	if (tr && stage && gs_texrender_begin(tr, w, h)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)ovi.base_width, 0.0f, (float)ovi.base_height, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		if (source)
			obs_source_video_render(source);
		else
			obs_render_main_texture();
		gs_blend_state_pop();
		gs_texrender_end(tr);
		gs_stage_texture(stage, gs_texrender_get_texture(tr));
		uint8_t *data = nullptr;
		uint32_t linesize = 0;
		if (gs_stagesurface_map(stage, &data, &linesize)) {
			out = QImage(data, (int)w, (int)h, (int)linesize, QImage::Format_RGBA8888).copy();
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

/* Window screenshot with the engine pictures painted into the display widgets. The first
 * `thumbCount` displays are tile thumbnails: a picture with transparency lies on a checkerboard, as
 * in the program (thumbs.hpp). */
inline QImage Shot(QWidget *window, const std::vector<std::pair<QWidget *, obs_source_t *>> &displays, bool withProgram,
		   QWidget *programWidget, size_t thumbCount = 0)
{
	QImage img = window->grab().toImage().convertToFormat(QImage::Format_RGB32);
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	QPainter g(&img);
	g.setRenderHint(QPainter::SmoothPixmapTransform);
	auto paint = [&](QWidget *w, obs_source_t *src, bool program, bool checker) {
		const QRect r(w->mapTo(window, QPoint(0, 0)), w->size());
		/* only the part that is really on screen (a tile scrolled half out of the tiles area) */
		QRect vis = r; /* clipped by every parent (a scroll area) */
		for (QWidget *p = w->parentWidget(); p && p != window; p = p->parentWidget())
			vis &= QRect(p->mapTo(window, QPoint(0, 0)), p->size());
		if (vis.isEmpty())
			return;
		g.save();
		g.setClipRect(vis);
		const double scale = std::min((double)r.width() / ovi.base_width, (double)r.height() / ovi.base_height);
		const int pw = std::max(1, (int)(ovi.base_width * scale)), ph = std::max(1, (int)(ovi.base_height * scale));
		g.fillRect(r, QColor("#0b0c0e"));
		const QPoint at(r.x() + (r.width() - pw) / 2, r.y() + (r.height() - ph) / 2);
		if (checker) {
			const int cell = std::max(2, std::min(pw, ph) / 14);
			for (int y = 0; y < ph; y += cell)
				for (int x = 0; x < pw; x += cell)
					g.fillRect(QRect(at + QPoint(x, y), QSize(std::min(cell, pw - x), std::min(cell, ph - y))),
						   ((x / cell + y / cell) & 1) ? QColor("#3a3f45") : QColor("#2b3033"));
		}
		QImage pic = Capture(program ? nullptr : src, (uint32_t)pw, (uint32_t)ph);
		if (!pic.isNull()) {
			/* the engine's picture is premultiplied */
			pic.reinterpretAsFormat(QImage::Format_RGBA8888_Premultiplied);
			g.drawImage(at, pic);
		}
		g.restore();
	};
	for (size_t i = 0; i < displays.size(); i++)
		paint(displays[i].first, displays[i].second, false, i < thumbCount && Thumbs::HasVideo(displays[i].second));
	if (withProgram && programWidget)
		paint(programWidget, nullptr, true, false);
	return img;
}

/* Demo sound: «myobs_demo_tone», a speech-like tone (bursts and pauses, stereo) so the meters and
 * the mixer move on a machine without microphones (CI). Settings: level, freq, seed, pan. */
struct DemoTone {
	static constexpr double kPi = 3.14159265358979323846;
	obs_source_t *source;
	float level, freq, pan;
	uint32_t seed;
	std::atomic<bool> stop{false};
	std::thread thread;
	void Run()
	{
		constexpr uint32_t kRate = 48000, kChunk = 480;
		std::vector<float> l(kChunk), r(kChunk);
		uint64_t frames = 0, rng = 0x9E3779B97F4A7C15ull * (seed + 1);
		const uint64_t start = os_gettime_ns();
		double phase = 0.0;
		while (!stop) {
			for (uint32_t i = 0; i < kChunk; i++) {
				const double t = (double)(frames + i) / kRate;
				/* syllables (~4 Hz) inside phrases (~0.3 Hz) with short pauses */
				const double phrase = 0.5 + 0.5 * std::sin(2 * kPi * (0.23 + 0.05 * seed) * t + seed);
				const double syll = std::fabs(std::sin(2 * kPi * (3.1 + 0.4 * seed) * t));
				const double env = phrase > 0.25 ? (0.25 + 0.75 * phrase) * (0.35 + 0.65 * syll) : 0.03;
				rng = rng * 6364136223846793005ull + 1442695040888963407ull;
				const double noise = ((rng >> 33) & 0xFFFF) / 32768.0 - 1.0;
				phase += 2 * kPi * freq * (1.0 + 0.15 * std::sin(2 * kPi * 0.8 * t)) / kRate;
				const double v = level * env * (0.75 * std::sin(phase) + 0.25 * std::sin(phase * 2.01) + 0.12 * noise);
				l[i] = (float)(v * (1.0 - 0.5 * pan));
				r[i] = (float)(v * (1.0 + 0.5 * pan));
			}
			obs_source_audio a = {};
			a.data[0] = reinterpret_cast<const uint8_t *>(l.data());
			a.data[1] = reinterpret_cast<const uint8_t *>(r.data());
			a.frames = kChunk;
			a.speakers = SPEAKERS_STEREO;
			a.format = AUDIO_FORMAT_FLOAT_PLANAR;
			a.samples_per_sec = kRate;
			a.timestamp = start + frames * 1000000000ull / kRate;
			obs_source_output_audio(source, &a);
			frames += kChunk;
			os_sleepto_ns(start + frames * 1000000000ull / kRate);
		}
	}
};

inline void RegisterSources()
{
	obs_source_info info = {};
	info.id = "myobs_demo_tone";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_AUDIO;
	info.get_name = [](void *) { return "Demo tone"; };
	info.create = [](obs_data_t *settings, obs_source_t *source) -> void * {
		auto *t = new DemoTone{source,
				       (float)obs_data_get_double(settings, "level"),
				       (float)obs_data_get_double(settings, "freq"),
				       (float)obs_data_get_double(settings, "pan"),
				       (uint32_t)obs_data_get_int(settings, "seed")};
		if (t->freq <= 0.0f)
			t->freq = 220.0f;
		t->thread = std::thread([t]() { t->Run(); });
		return t;
	};
	info.destroy = [](void *data) {
		auto *t = static_cast<DemoTone *>(data);
		t->stop = true;
		t->thread.join();
		delete t;
	};
	obs_register_source(&info);
}

inline QJsonObject ToneInput(const QString &type, const QString &name, double level, int seed, double pan, bool afv,
			     double volume = 1.0)
{
	QJsonObject o;
	o["type"] = type;
	o["name"] = name;
	o["tab"] = "";
	o["volume"] = volume;
	o["routes"] = 1;
	o["afv"] = afv;
	o["sourceId"] = "myobs_demo_tone";
	o["settings"] = QJsonObject{{"level", level}, {"freq", 140.0 + 37.0 * seed}, {"seed", seed}, {"pan", pan}};
	return o;
}

/* Demo pictures and the demo input list (written into the demo settings before the window opens).
 * vertical: a 9:16 project (1080x1920) with 9:16 pictures. */
inline void Prepare(const QString &dir, bool vertical = false)
{
	const int W = vertical ? 1080 : 1920, H = vertical ? 1920 : 1080;
	QDir().mkpath(dir);
	struct Pic {
		QString name, title, tab;
		QColor a, b;
	};
	const Pic pics[] = {
		{TR("Demo", "Camera 1"), TR("Demo", "CAMERA 1 · HOST"), TR("Demo", "Cameras"), QColor("#1d3b5c"), QColor("#0d1a29")},
		{TR("Demo", "Camera 2"), TR("Demo", "CAMERA 2 · GUEST"), TR("Demo", "Cameras"), QColor("#5c3a1d"), QColor("#29190d")},
		{TR("Demo", "Camera 3"), TR("Demo", "CAMERA 3 · WIDE"), TR("Demo", "Cameras"), QColor("#2d5c3a"), QColor("#0f2914")},
		{TR("Demo", "Placeholder"), TR("Demo", "SHOW PLACEHOLDER"), TR("Demo", "Graphics"), QColor("#4a1d5c"), QColor("#1e0d29")},
		{TR("Demo", "Title"), TR("Demo", "TITLE · FIRST LAST NAME"), TR("Demo", "Graphics"), QColor("#5c1d24"), QColor("#290d10")},
	};
	QJsonArray inputs;
	for (const Pic &p : pics) {
		QImage img(W, H, QImage::Format_RGB32);
		QPainter g(&img);
		QLinearGradient grad(0, 0, W, H);
		grad.setColorAt(0, p.a);
		grad.setColorAt(1, p.b);
		g.fillRect(img.rect(), grad);
		g.setPen(QPen(QColor(255, 255, 255, 40), 2));
		for (int x = 0; x < W; x += 160)
			g.drawLine(x, 0, x, H);
		for (int y = 0; y < H; y += 160)
			g.drawLine(0, y, W, y);
		QFont f("Segoe UI", 96, QFont::Bold);
		g.setFont(f);
		g.setPen(Qt::white);
		g.drawText(img.rect().adjusted(40, 0, -40, 0), Qt::AlignCenter | Qt::TextWordWrap,
			   QString(p.title).replace(" · ", vertical ? "\n" : " · "));
		g.end();
		QDir().mkpath(dir + (vertical ? "/inputs-9x16" : "/inputs"));
		const QString file = dir + (vertical ? "/inputs-9x16/" : "/inputs/") + QString(p.name) + ".png";
		img.save(file);
		QJsonObject o;
		o["type"] = "image";
		o["name"] = QString(p.name);
		o["tab"] = QString(p.tab);
		o["volume"] = 1.0;
		o["audioOnAir"] = true;
		o["afv"] = true;
		o["settings"] = QJsonObject{{"file", file}};
		inputs.append(o);
	}
	QJsonObject color;
	color["type"] = "color";
	color["name"] = TR("Demo", "Black");
	color["tab"] = "";
	color["volume"] = 1.0;
	color["audioOnAir"] = true;
	color["afv"] = true;
	color["settings"] = QJsonObject{{"color", (qint64)0xFF000000LL}, {"width", W}, {"height", H}};
	inputs.append(color);
	/* inputs with sound for the mixer */
	inputs.append(ToneInput("mic", TR("Demo", "Host microphone"), 0.22, 1, -0.3, false));
	inputs.append(ToneInput("mic", TR("Demo", "Guest microphone"), 0.16, 2, 0.3, false));
	inputs.append(ToneInput("call", TR("Demo", "Call · Almaty"), 0.2, 3, 0.0, false));
	inputs.append(ToneInput("clip", TR("Demo", "Music · bed"), 0.3, 4, 0.1, false, 0.35));
	inputs.append(ToneInput("camera", TR("Demo", "Camera 4 · room sound"), 0.15, 5, -0.1, true));
	/* overlays: a lower third and a logo with transparency (tab «Графика») */
	{
		/* at the project's format (9:16 too): the lower third near the bottom, the logo top right */
		const int tx = vertical ? 60 : 120, ty = H - 260, tw = std::min(1100, W - 2 * tx);
		QImage third(W, H, QImage::Format_ARGB32);
		third.fill(Qt::transparent);
		QPainter g(&third);
		g.setRenderHint(QPainter::Antialiasing);
		g.fillRect(QRect(tx, ty, tw, 150), QColor(20, 24, 32, 225));
		g.fillRect(QRect(tx, ty, 14, 150), QColor("#e0312b"));
		g.setPen(Qt::white);
		g.setFont(QFont("Segoe UI", 44, QFont::Bold));
		g.drawText(QRect(tx + 50, ty + 8, tw - 60, 80), Qt::AlignVCenter | Qt::AlignLeft, TR("Demo", "Anna Ivanova"));
		g.setPen(QColor("#c9ccd1"));
		g.setFont(QFont("Segoe UI", 28));
		g.drawText(QRect(tx + 50, ty + 80, tw - 60, 60), Qt::AlignVCenter | Qt::AlignLeft,
			   TR("Demo", "studio guest · Almaty"));
		g.end();
		QImage logo(W, H, QImage::Format_ARGB32);
		logo.fill(Qt::transparent);
		QPainter l(&logo);
		l.setRenderHint(QPainter::Antialiasing);
		l.setBrush(QColor(224, 49, 43, 230));
		l.setPen(Qt::NoPen);
		const QRect badge(W - 320, 60, 240, 110);
		l.drawRoundedRect(badge, 18, 18);
		l.setPen(Qt::white);
		l.setFont(QFont("Segoe UI", 40, QFont::Bold));
		l.drawText(badge, Qt::AlignCenter, "LIVE");
		l.end();
		const std::pair<QString, QImage *> ov[] = {{TR("Demo", "Lower third · title"), &third}, {TR("Demo", "Logo"), &logo}};
		for (const auto &[name, img] : ov) {
			const QString file = dir + (vertical ? "/inputs-9x16/" : "/inputs/") + QString(name).replace(QString::fromUtf8(" · "), "_") + ".png";
			img->save(file);
			QJsonObject o;
			o["type"] = "image";
			o["name"] = name;
			o["tab"] = TR("Demo", "Graphics");
			o["volume"] = 1.0;
			o["afv"] = true;
			o["settings"] = QJsonObject{{"file", file}};
			inputs.append(o);
		}
	}
	QSettings s;
	s.clear();
	s.setValue("inputs/list", QJsonDocument(inputs).toJson(QJsonDocument::Compact));
	QJsonArray tabs;
	tabs.append(QJsonObject{{"name", TR("Demo", "Cameras")}, {"color", "#3a8ee6"}});
	tabs.append(QJsonObject{{"name", TR("Demo", "Graphics")}, {"color", "#b56ce0"}});
	s.setValue("inputs/tabs", QJsonDocument(tabs).toJson(QJsonDocument::Compact));
	s.setValue("inputs/currentTab", "");
	s.setValue("switcher/fadeMs", 2000);
	s.setValue("video/fps", 30);
	if (vertical) {
		s.setValue("video/width", W);
		s.setValue("video/height", H);
	}
	s.setValue("mixer/open", false);
	s.setValue("mixer/pinned", true);
	s.remove("mixer/floatRect"); /* the unpinned mixer window at its first place, over the MyOBS window */
	s.setValue("mixer/floatOnTop", true);
}

} // namespace demo
