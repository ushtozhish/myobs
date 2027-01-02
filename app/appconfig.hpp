/* Program settings in one place: project video format, sound, recording (in the project file,
 * project.hpp) and hot keys (QSettings, the computer's).
 * Read at start (main.cpp), by «● Запись» (inputs.hpp) and by the «Настройки» window (settings.hpp). */
#pragma once

#include "i18n.hpp"

#include "recorder.hpp"
#include "project.hpp" // app/project.hpp
#include "projectformat.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QSettings>
#include <QStandardPaths>
#include <QString>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace appcfg {

/* ---- project format ---- */

/* the project's format: core/projectformat.hpp (exact frame rates, «Вертикальный»), keys video/... */
using VideoFormat = myobs::projfmt::Format;

inline VideoFormat LoadVideo()
{
	auto &s = proj::Store();
	return myobs::projfmt::ReadFormat([&s](const char *key) -> std::optional<double> {
		if (!s.contains(key))
			return std::nullopt;
		bool ok = false;
		const double v = s.value(key).toDouble(&ok);
		return ok ? std::optional<double>(v) : std::nullopt;
	});
}

inline void SaveVideo(const VideoFormat &f)
{
	auto &s = proj::Store();
	myobs::projfmt::WriteFormat(f, [&s](const char *key, double v) { s.setValue(key, (qint64)std::llround(v)); });
}

/* «Вписывание по умолчанию»: «Картинка в кадре» of every input added from now on (fit / fill / stretch) */
inline QString DefaultFit()
{
	return QString::fromStdString(
		myobs::projfmt::ValidFit(proj::Store().value(myobs::projfmt::kDefaultFitKey, "fit").toString().toStdString()));
}

inline void SetDefaultFit(const QString &fit)
{
	proj::Store().setValue(myobs::projfmt::kDefaultFitKey, QString::fromStdString(myobs::projfmt::ValidFit(fit.toStdString())));
}

/* A new canvas size (another size or «Вертикальный»): the positions and crops placed by hand in canvas pixels
 * (layers and the base picture, input JSON «layers») keep their place relative to the canvas; «centre» stays
 * the centre; every input is fitted into the whole new canvas anyway (Switcher::ApplyFit). Run at start, before
 * the inputs are restored: «video/placedFor» is the canvas the saved positions were made on. */
inline int FitPlacementsToCanvas(uint32_t W, uint32_t H)
{
	auto &s = proj::Store();
	const QString now = QString("%1x%2").arg(W).arg(H);
	const QStringList was = s.value("video/placedFor").toString().split('x');
	s.setValue("video/placedFor", now);
	if (was.size() != 2)
		return 0; /* first start of this version: the positions are made for this canvas */
	const uint32_t w0 = was[0].toUInt(), h0 = was[1].toUInt();
	if (!w0 || !h0 || (w0 == W && h0 == H))
		return 0;
	QJsonArray list = QJsonDocument::fromJson(s.value("inputs/list").toByteArray()).array();
	int moved = 0;
	for (qsizetype i = 0; i < list.size(); i++) {
		QJsonObject in = list[i].toObject();
		QJsonArray layers = in["layers"].toArray();
		if (layers.isEmpty())
			continue;
		for (qsizetype k = 0; k < layers.size(); k++) {
			QJsonObject l = layers[k].toObject();
			l["x"] = myobs::projfmt::MapPos((float)l["x"].toDouble(-1), w0, W);
			l["y"] = myobs::projfmt::MapPos((float)l["y"].toDouble(-1), h0, H);
			const QJsonArray c = l["crop"].toArray();
			if (c.size() == 4)
				l["crop"] = QJsonArray{myobs::projfmt::MapCrop(c[0].toInt(), w0, W), myobs::projfmt::MapCrop(c[1].toInt(), h0, H),
						       myobs::projfmt::MapCrop(c[2].toInt(), w0, W), myobs::projfmt::MapCrop(c[3].toInt(), h0, H)};
			layers[k] = l;
			moved++;
		}
		in["layers"] = layers;
		list[i] = in;
	}
	if (moved)
		s.setValue("inputs/list", QJsonDocument(list).toJson(QJsonDocument::Compact));
	return moved;
}

inline uint32_t LoadSampleRate()
{
	const uint32_t r = proj::Store().value("audio/sampleRate", 48000).toUInt();
	return r == 44100 ? 44100 : 48000;
}

/* ---- recording ---- */

inline QString RecordFolder()
{
	const QString def = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + "/MyOBS";
	return proj::Store().value("record/folder", def).toString();
}

inline QString DefaultPattern()
{
	return "MyOBS_%Y-%m-%d_%H-%M-%S";
}

/* %Y year, %m month, %d day, %H hour, %M minute, %S second */
inline QString ExpandPattern(QString pattern, const QDateTime &t)
{
	if (pattern.trimmed().isEmpty())
		pattern = DefaultPattern();
	const std::pair<const char *, const char *> map[] = {{"%Y", "yyyy"}, {"%m", "MM"}, {"%d", "dd"},
							     {"%H", "HH"},   {"%M", "mm"}, {"%S", "ss"}};
	for (const auto &[key, fmt] : map)
		pattern.replace(key, t.toString(fmt));
	/* characters a Windows file name cannot have */
	for (const QChar c : QString("<>:\"/\\|?*"))
		pattern.replace(c, '_');
	return pattern;
}

/* hybrid MP4 by default since 0.13 (readable after a crash like MKV, a plain MP4 for editing); a project of
 * before that still says «mkv» - the old default, written by every Settings → OK - moves to MP4 once */
inline QString Container()
{
	auto &st = proj::Store();
	if (!st.value("record/hybridMp4", false).toBool()) {
		st.setValue("record/hybridMp4", true);
		if (st.value("record/container").toString() == "mkv")
			st.setValue("record/container", "mp4");
	}
	const QString c = st.value("record/container", "mp4").toString();
	return c == "mkv" || c == "mov" ? c : "mp4";
}

/* everything «● Запись» needs, path included (a new file name each time) */
inline myobs::RecordSettings LoadRecord()
{
	auto &s = proj::Store();
	myobs::RecordSettings rs;
	rs.audioTracks = (uint32_t)s.value("record/tracks", 1).toInt();
	if (!rs.audioTracks)
		rs.audioTracks = 1;
	rs.videoEncoder = s.value("record/encoder", "").toString().toStdString();
	rs.rateControl = s.value("record/rateControl", "CBR").toString().toStdString();
	rs.videoKbps = std::max(500u, s.value("record/videoKbps", 40000).toUInt());
	rs.quality = s.value("record/quality", 20).toUInt();
	rs.keyframeEvery = std::max(1u, s.value("record/keyint", 10).toUInt());
	rs.preset = s.value("record/preset", "").toString().toStdString();
	rs.audioKbps = s.value("record/audioKbps", 320).toUInt();
	/* parts: «Split the recording» in Settings → Recording */
	const QString split = s.value("record/split", "off").toString();
	rs.splitMinutes = split == "time" ? std::clamp(s.value("record/splitMinutes", 10).toUInt(), 1u, 1440u) : 0u;
	rs.splitMb = split == "size" ? std::clamp(s.value("record/splitMb", 4096).toUInt(), 50u, 1024u * 1024u) : 0u;
	const QString dir = RecordFolder();
	QDir().mkpath(dir);
	const QString base = dir + "/" + ExpandPattern(s.value("record/pattern", DefaultPattern()).toString(),
							 QDateTime::currentDateTime());
	const QString ext = "." + Container();
	QString path = base + ext;
	for (int n = 2; QFileInfo::exists(path); n++)
		path = base + QString("_%1").arg(n) + ext;
	rs.path = QDir::toNativeSeparators(path).toStdString();
	return rs;
}

/* ---- hot keys ---- */

struct HotkeyDef {
	QString id;
	QString title;
	QKeySequence def;
};

inline const std::vector<HotkeyDef> &Hotkeys()
{
	static const std::vector<HotkeyDef> list = [] {
		std::vector<HotkeyDef> l;
		l.push_back({"cut", TR("Hotkeys", "CUT — Preview to air"), QKeySequence(Qt::CTRL | Qt::Key_Space)});
		l.push_back({"fade", TR("Hotkeys", "FADE — Preview to air with a transition"), QKeySequence(Qt::Key_Return)});
		l.push_back({"merge", TR("Hotkeys", "MERGE — Preview to air with the Merge transition"), QKeySequence(Qt::Key_M)});
		l.push_back({"stinger1", TR("Hotkeys", "Stinger 1 — Preview to air under stinger 1"), QKeySequence()});
		l.push_back({"stinger2", TR("Hotkeys", "Stinger 2 — Preview to air under stinger 2"), QKeySequence()});
		l.push_back({"record", TR("Hotkeys", "Recording start / stop"), QKeySequence(Qt::CTRL | Qt::Key_R)});
		l.push_back({"stream", TR("Hotkeys", "Stream start / stop (all platforms)"), QKeySequence()});
		l.push_back({"screensOff", TR("Hotkeys", "Turn off all screens (full-screen outputs)"), QKeySequence(Qt::Key_Escape)});
		for (int i = 1; i <= 9; i++)
			l.push_back({QString("preview%1").arg(i), TR("Hotkeys", "Input %1 to Preview").arg(i),
				     QKeySequence(QKeyCombination(Qt::Key(Qt::Key_0 + i)))});
		/* screen buses (screens.hpp): Preview to screen 1..4 - Alt+digit is free (digits = Preview, Ctrl = air) */
		for (int i = 1; i <= 4; i++)
			l.push_back({QString("screen%1").arg(i), TR("Hotkeys", "Preview to screen S%1 (its own switching, the program does not change)").arg(i),
				     QKeySequence(QKeyCombination(Qt::AltModifier, Qt::Key(Qt::Key_0 + i)))});
		for (int i = 1; i <= 9; i++)
			l.push_back({QString("program%1").arg(i), TR("Hotkeys", "Input %1 straight to air (CUT)").arg(i),
				     QKeySequence(QKeyCombination(Qt::ControlModifier, Qt::Key(Qt::Key_0 + i)))});
		return l;
	}();
	return list;
}

inline QKeySequence Hotkey(const QString &id)
{
	for (const HotkeyDef &h : Hotkeys())
		if (h.id == id) {
			QSettings s;
			const QString key = "hotkeys/" + id;
			return s.contains(key) ? QKeySequence(s.value(key).toString(), QKeySequence::PortableText) : h.def;
		}
	return {};
}

inline void SetHotkey(const QString &id, const QKeySequence &seq)
{
	QSettings().setValue("hotkeys/" + id, seq.toString(QKeySequence::PortableText));
}

/* set by «Перезапустить»: main() starts the program again after the engine is shut down */
inline bool &RestartRequested()
{
	static bool restart = false;
	return restart;
}

} // namespace appcfg
