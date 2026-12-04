/* MyOBS <-> MyOBS Encoder: files in a shared folder and a local wake-up channel (header-only, Qt Core +
 * Qt Network). Both programs include it.
 *
 * %LOCALAPPDATA%/MyOBS/encoder/
 *   myobs-status.json  MyOBS writes it every second: is it on air (stream, recording, screens), the
 *                      project's format. Older than 5 s (or the MyOBS process gone) = MyOBS is not running.
 *   requests/<id>.json MyOBS: «encode these clips» (path, in / out, the clip's id). The Encoder takes them
 *                      (reads and deletes) on start and on every wake-up.
 *   done/<id>.json     The Encoder: a file asked for by MyOBS is ready (the clip's id, the new file, the
 *                      source range it holds, its rate). MyOBS takes them and offers to swap the source.
 * Wake-up: a QLocalServer of the running Encoder (name ServerName()); a line "wake" makes it read the
 * requests and come to the front. No Encoder running: MyOBS starts myobs-encoder.exe. */
#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QLocalSocket>
#include <QSaveFile>
#include <QStandardPaths>
#include <QString>
#include <QUuid>

#include <algorithm>

namespace myobs::enclink {

inline QString BaseDir()
{
	QString base = qEnvironmentVariable("LOCALAPPDATA");
	if (base.isEmpty())
		base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
	return base + "/MyOBS/encoder";
}
inline QString RequestsDir()
{
	return BaseDir() + "/requests";
}
inline QString DoneDir()
{
	return BaseDir() + "/done";
}
inline QString StatusFile()
{
	return BaseDir() + "/myobs-status.json";
}
inline QString ServerName()
{
	QString user = qEnvironmentVariable("USERNAME");
	if (user.isEmpty())
		user = qEnvironmentVariable("USER");
	return "MyOBS-Encoder-" + user;
}
inline QString EncoderExeName()
{
#ifdef _WIN32
	return "myobs-encoder.exe";
#else
	return "myobs-encoder";
#endif
}

inline bool WriteJson(const QString &path, const QJsonObject &o)
{
	QDir().mkpath(QFileInfo(path).absolutePath());
	QSaveFile f(path); /* written whole and renamed: the reader never sees half a file */
	if (!f.open(QIODevice::WriteOnly))
		return false;
	f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
	return f.commit();
}
inline QJsonObject ReadJson(const QString &path)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
		return {};
	return QJsonDocument::fromJson(f.readAll()).object();
}

/* ---- MyOBS's state ---- */
struct Status {
	bool running = false; // MyOBS is running (status fresh)
	bool stream = false, record = false, screens = false, outputs = false;
	int width = 0, height = 0, fpsNum = 0, fpsDen = 1;
	bool OnAir() const { return running && (stream || record || screens || outputs); }
};

inline void WriteStatus(const Status &s, qint64 pid)
{
	QJsonObject o;
	o["pid"] = pid;
	o["time"] = QDateTime::currentMSecsSinceEpoch();
	o["stream"] = s.stream;
	o["record"] = s.record;
	o["screens"] = s.screens;
	o["outputs"] = s.outputs;
	o["width"] = s.width;
	o["height"] = s.height;
	o["fpsNum"] = s.fpsNum;
	o["fpsDen"] = s.fpsDen;
	WriteJson(StatusFile(), o);
}

/* MyOBS at its end: not running any more (the Encoder stops warning at once) */
inline void ClearStatus()
{
	QFile::remove(StatusFile());
}

inline Status ReadStatus()
{
	Status s;
	const QJsonObject o = ReadJson(StatusFile());
	if (o.isEmpty())
		return s;
	const qint64 age = QDateTime::currentMSecsSinceEpoch() - (qint64)o["time"].toDouble();
	s.running = age >= -5000 && age < 5000;
	s.stream = o["stream"].toBool();
	s.record = o["record"].toBool();
	s.screens = o["screens"].toBool();
	s.outputs = o["outputs"].toBool();
	s.width = o["width"].toInt();
	s.height = o["height"].toInt();
	s.fpsNum = o["fpsNum"].toInt();
	s.fpsDen = std::max(1, o["fpsDen"].toInt(1));
	return s;
}

/* ---- requests (MyOBS -> Encoder) ---- */
struct RequestFile {
	QString path;
	qint64 in = 0, out = -1; // the clip's in / out (frames of the file)
	QString clip;            // the clip input's id (obs_source_get_uuid)
	QString name;            // the input's name (shown in the Encoder)
};

inline QString WriteRequest(const QList<RequestFile> &files)
{
	const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
	QJsonArray a;
	for (const RequestFile &f : files) {
		QJsonObject o;
		o["path"] = f.path;
		o["in"] = (double)f.in;
		o["out"] = (double)f.out;
		o["clip"] = f.clip;
		o["name"] = f.name;
		a.append(o);
	}
	QJsonObject root;
	root["id"] = id;
	root["files"] = a;
	return WriteJson(RequestsDir() + "/" + id + ".json", root) ? id : QString();
}

/* the waiting requests, oldest first; their files are deleted */
inline QList<RequestFile> TakeRequests()
{
	QList<RequestFile> out;
	QDir dir(RequestsDir());
	const QFileInfoList files = dir.entryInfoList({"*.json"}, QDir::Files, QDir::Time | QDir::Reversed);
	for (const QFileInfo &fi : files) {
		const QJsonObject root = ReadJson(fi.absoluteFilePath());
		QFile::remove(fi.absoluteFilePath());
		for (const QJsonValue &v : root["files"].toArray()) {
			const QJsonObject o = v.toObject();
			RequestFile f;
			f.path = o["path"].toString();
			f.in = (qint64)o["in"].toDouble();
			f.out = (qint64)o["out"].toDouble(-1);
			f.clip = o["clip"].toString();
			f.name = o["name"].toString();
			if (!f.path.isEmpty())
				out.append(f);
		}
	}
	return out;
}

/* ---- results (Encoder -> MyOBS) ---- */
struct Done {
	QString clip, name, source, output;
	double segStart = 0.0, segEnd = 0.0; // the source range in the new file (seconds from its first frame)
	int fpsNum = 0, fpsDen = 1;
	qint64 frames = 0;
};

inline bool WriteDone(const Done &d)
{
	QJsonObject o;
	o["clip"] = d.clip;
	o["name"] = d.name;
	o["source"] = d.source;
	o["output"] = d.output;
	o["segStart"] = d.segStart;
	o["segEnd"] = d.segEnd;
	o["fpsNum"] = d.fpsNum;
	o["fpsDen"] = d.fpsDen;
	o["frames"] = (double)d.frames;
	return WriteJson(DoneDir() + "/" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json", o);
}

inline QList<Done> TakeDone()
{
	QList<Done> out;
	QDir dir(DoneDir());
	for (const QFileInfo &fi : dir.entryInfoList({"*.json"}, QDir::Files, QDir::Time | QDir::Reversed)) {
		const QJsonObject o = ReadJson(fi.absoluteFilePath());
		QFile::remove(fi.absoluteFilePath());
		Done d;
		d.clip = o["clip"].toString();
		d.name = o["name"].toString();
		d.source = o["source"].toString();
		d.output = o["output"].toString();
		d.segStart = o["segStart"].toDouble();
		d.segEnd = o["segEnd"].toDouble();
		d.fpsNum = o["fpsNum"].toInt();
		d.fpsDen = std::max(1, o["fpsDen"].toInt(1));
		d.frames = (qint64)o["frames"].toDouble();
		if (!d.output.isEmpty())
			out.append(d);
	}
	return out;
}

/* the running Encoder reads the requests and comes to the front; false: no Encoder running */
inline bool Wake(int timeoutMs = 500)
{
	QLocalSocket s;
	s.connectToServer(ServerName());
	if (!s.waitForConnected(timeoutMs))
		return false;
	s.write("wake\n");
	s.flush();
	s.waitForBytesWritten(timeoutMs);
	s.waitForReadyRead(timeoutMs);
	s.disconnectFromServer();
	return true;
}

} // namespace myobs::enclink
