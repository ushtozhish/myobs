/* Program settings in one place: project video format, sound, recording (in the project file,
 * project.hpp) and hot keys (QSettings, the computer's).
 * Read at start (main.cpp), by «● Запись» (inputs.hpp) and by the «Настройки» window (settings.hpp). */
#pragma once

#if __has_include("i18n.hpp")
#include "i18n.hpp"
#elif !defined(MYOBS_TR_FALLBACK)
#define MYOBS_TR_FALLBACK /* until the interface languages (i18n.hpp) arrive */
#include <QCoreApplication>
inline QString TR(const char *context, const char *source, const char *disambiguation = nullptr, int n = -1)
{
	return QCoreApplication::translate(context, source, disambiguation, n);
}
#endif

#include "recorder.hpp"
#include "project.hpp" // app/project.hpp

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QKeySequence>
#include <QSettings>
#include <QStandardPaths>
#include <QString>

#include <algorithm>
#include <vector>

namespace appcfg {

/* ---- project format ---- */

struct VideoFormat {
	uint32_t width = 1920, height = 1080;
	uint32_t fpsNum = 50, fpsDen = 1;
	double Fps() const { return fpsDen ? (double)fpsNum / fpsDen : 0.0; }
};

inline VideoFormat LoadVideo()
{
	auto &s = proj::Store();
	VideoFormat f;
	f.width = std::max(16u, s.value("video/width", 1920).toUInt());
	f.height = std::max(16u, s.value("video/height", 1080).toUInt());
	if (s.contains("video/fpsNum")) {
		f.fpsNum = std::max(1u, s.value("video/fpsNum").toUInt());
		f.fpsDen = std::max(1u, s.value("video/fpsDen", 1).toUInt());
	} else {
		f.fpsNum = std::max(1u, s.value("video/fps", 50).toUInt());
		f.fpsDen = 1;
	}
	return f;
}

inline void SaveVideo(const VideoFormat &f)
{
	auto &s = proj::Store();
	s.setValue("video/width", f.width);
	s.setValue("video/height", f.height);
	s.setValue("video/fpsNum", f.fpsNum);
	s.setValue("video/fpsDen", f.fpsDen);
	s.setValue("video/fps", (uint32_t)(f.Fps() + 0.5));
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

inline QString Container()
{
	const QString c = proj::Store().value("record/container", "mkv").toString();
	return c == "mp4" || c == "mov" ? c : "mkv";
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
		l.push_back({"cut", "CUT — Preview в эфир", QKeySequence(Qt::Key_Space)});
		l.push_back({"fade", "FADE — Preview в эфир переходом", QKeySequence(Qt::Key_Return)});
		l.push_back({"merge", TR("Hotkeys", "MERGE — Preview to air with the Merge transition"), QKeySequence(Qt::Key_M)});
		l.push_back({"stinger1", TR("Hotkeys", "Stinger 1 — Preview to air under stinger 1"), QKeySequence()});
		l.push_back({"stinger2", TR("Hotkeys", "Stinger 2 — Preview to air under stinger 2"), QKeySequence()});
		l.push_back({"record", "Запись старт / стоп", QKeySequence(Qt::CTRL | Qt::Key_R)});
		l.push_back({"stream", "Стрим старт / стоп (все платформы)", QKeySequence()});
		l.push_back({"screensOff", "Выключить все экраны (вывод во весь экран)", QKeySequence(Qt::Key_Escape)});
		for (int i = 1; i <= 9; i++)
			l.push_back({QString("preview%1").arg(i), QString("Вход %1 в Preview").arg(i),
				     QKeySequence(QKeyCombination(Qt::Key(Qt::Key_0 + i)))});
		for (int i = 1; i <= 9; i++)
			l.push_back({QString("program%1").arg(i), QString("Вход %1 сразу в эфир (CUT)").arg(i),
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
