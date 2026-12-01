/* The open project (*.myobs, core/projectdata.hpp): the state of one show, autosaved.
 *
 * proj::Store() is the project's key store with the QSettings interface (value / setValue /
 * contains / remove), so project state is read and written like settings:
 *     proj::Store().setValue("inputs/currentTab", name);
 *     proj::Store().value("switcher/fadeMs", 500).toInt();
 * Values that are JSON (object or array, given as QByteArray / QString or QJsonValue) are kept as
 * real JSON in the file and come back as compact JSON text (QByteArray).
 *
 * In the project: video format, sound (sample rate, routing, devices), recording, switcher, inputs
 * and tabs, triggers, screens, overlays, streaming, mixer. QSettings keeps only what belongs to
 * the computer: hot keys, render GPU, remote control (OSC), folders, recent projects, stream keys
 * («streamKeys/<id>» - never in a project file that may be passed around). Calls keep their
 * ducking and return settings in the input's settings (inputs/list), the return bus in mixer/busCalls.
 *
 * Every change is saved by itself a second later (and at exit); the program's own state (fader
 * positions) is looked at every 10 s. Groups that other parts of the
 * program may still keep in QSettings (kMirrored) are copied into the project on save and back to
 * QSettings when the project opens, so their state follows the project too.
 *
 * Opening another project restarts the program (the engine takes its format only at start). */
#pragma once

#include "i18n.hpp"

#include "projectdata.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariant>

#include <filesystem>
#include <functional>
#include <map>

namespace proj {

/* groups that belong to the project (a QSettings key "group/..." of these is migrated into it) */
inline const QStringList &Groups()
{
	static const QStringList g = {"video",	"audio",   "record", "switcher", "inputs", "screens",
				      "triggers", "overlays", "stream", "mixer",    "outputs", "calls"};
	return g;
}

/* still kept in QSettings by their code: mirrored into the project */
inline const QStringList &Mirrored()
{
	static const QStringList g = {"mixer", "stream", "overlays", "outputs", "calls"};
	return g;
}

/* app-wide keys inside project groups */
inline bool AppWideKey(const QString &key)
{
	return key == "video/renderGpu";
}

inline QString Extension()
{
	return "myobs";
}

inline QString DefaultFolder()
{
	return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + TR("Project", "/MyOBS/Projects");
}

/* ---- value <-> JSON text ---- */

inline std::string ToJsonText(const QVariant &v)
{
	if (!v.isValid() || v.isNull())
		return "null";
	if (v.metaType().id() == QMetaType::QJsonValue || v.metaType().id() == QMetaType::QJsonObject ||
	    v.metaType().id() == QMetaType::QJsonArray || v.metaType().id() == QMetaType::QJsonDocument) {
		QJsonValue j = v.metaType().id() == QMetaType::QJsonDocument
				       ? (v.value<QJsonDocument>().isArray() ? QJsonValue(v.value<QJsonDocument>().array())
									     : QJsonValue(v.value<QJsonDocument>().object()))
				       : QJsonValue::fromVariant(v);
		if (j.isObject())
			return QJsonDocument(j.toObject()).toJson(QJsonDocument::Indented).trimmed().toStdString();
		if (j.isArray())
			return QJsonDocument(j.toArray()).toJson(QJsonDocument::Indented).trimmed().toStdString();
		const QByteArray a = QJsonDocument(QJsonArray{j}).toJson(QJsonDocument::Compact);
		return a.mid(1, a.size() - 2).toStdString();
	}
	if (v.metaType().id() == QMetaType::QByteArray || v.metaType().id() == QMetaType::QString) {
		const QByteArray raw = v.toByteArray().trimmed();
		if (raw.startsWith('{') || raw.startsWith('[')) {
			QJsonParseError err;
			const QJsonDocument d = QJsonDocument::fromJson(raw, &err);
			if (err.error == QJsonParseError::NoError)
				return d.toJson(QJsonDocument::Indented).trimmed().toStdString();
		}
		return myobs::JsonQuote(v.toString().toStdString());
	}
	if (v.metaType().id() == QMetaType::QStringList) {
		return QJsonDocument(QJsonArray::fromStringList(v.toStringList())).toJson(QJsonDocument::Compact).toStdString();
	}
	if (v.metaType().id() == QMetaType::Bool)
		return v.toBool() ? "true" : "false";
	bool ok = false;
	const double d = v.toDouble(&ok);
	if (ok && v.metaType().id() != QMetaType::QChar) {
		const QByteArray a = QJsonDocument(QJsonArray{d}).toJson(QJsonDocument::Compact);
		return a.mid(1, a.size() - 2).toStdString();
	}
	return myobs::JsonQuote(v.toString().toStdString());
}

inline QVariant FromJsonText(const std::string &text)
{
	if (text.empty())
		return {};
	const char c = text[0];
	if (c == '{' || c == '[') {
		const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromStdString(text));
		return d.toJson(QJsonDocument::Compact);
	}
	const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromStdString("[" + text + "]"));
	const QJsonValue j = d.array().isEmpty() ? QJsonValue() : d.array().at(0);
	if (j.isString())
		return j.toString();
	if (j.isBool())
		return j.toBool();
	if (j.isDouble()) {
		const double v = j.toDouble();
		if (v == (double)(qint64)v && v >= -9.0e15 && v <= 9.0e15)
			return (qint64)v;
		return v;
	}
	return {};
}

/* ---- the open project ---- */

class Model {
public:
	static Model &Get()
	{
		static Model m;
		return m;
	}

	/* QSettings-like store */
	QVariant value(const QString &key, const QVariant &def = {}) const
	{
		auto it = data_.values.find(key.toStdString());
		return it == data_.values.end() ? def : FromJsonText(it->second);
	}
	bool contains(const QString &key) const { return data_.Has(key.toStdString()); }
	void setValue(const QString &key, const QVariant &v)
	{
		const std::string k = key.toStdString(), text = ToJsonText(v);
		auto it = data_.values.find(k);
		if (it != data_.values.end() && it->second == text)
			return;
		data_.values[k] = text;
		Changed();
	}
	/* a key, or a whole group ("inputs" removes every "inputs/...") */
	void remove(const QString &key)
	{
		const std::string k = key.toStdString();
		const size_t before = data_.values.size();
		data_.values.erase(k);
		data_.RemoveGroup(k);
		if (data_.values.size() != before)
			Changed();
	}
	QJsonValue json(const QString &key) const
	{
		const QVariant v = value(key);
		const QJsonDocument d = QJsonDocument::fromJson(v.toByteArray());
		if (d.isArray())
			return d.array();
		if (d.isObject())
			return d.object();
		return QJsonValue::fromVariant(v);
	}
	void setJson(const QString &key, const QJsonValue &v) { setValue(key, QVariant::fromValue(v)); }

	/* ---- the file ---- */
	QString Path() const { return path_; }
	QString Name() const { return path_.isEmpty() ? TR("Project", "Untitled") : QFileInfo(path_).completeBaseName(); }
	const myobs::ProjectData &Data() const { return data_; }
	QString LastError() const { return error_; }

	/* called before each save: the program puts its latest state in (fader positions, ...) */
	void SetBeforeSave(std::function<void()> fn) { beforeSave_ = std::move(fn); }
	/* title of the main window and the like */
	void SetOnSaved(std::function<void()> fn) { onSaved_ = std::move(fn); }

	static bool Read(const QString &path, myobs::ProjectData &out, QString *error)
	{
		std::string err;
		if (!out.Load(std::filesystem::path(path.toStdWString()), &err)) {
			if (error)
				*error = i18n::TrCore(err);
			return false;
		}
		return true;
	}
	static bool Write(const QString &path, const myobs::ProjectData &data, QString *error)
	{
		std::string err;
		if (!data.Save(std::filesystem::path(path.toStdWString()), &err)) {
			if (error)
				*error = i18n::TrCore(err);
			return false;
		}
		return true;
	}

	/* the project in use from now on (at start, before anything reads it) */
	void Use(const QString &path, myobs::ProjectData data)
	{
		path_ = QDir::fromNativeSeparators(path);
		data_ = std::move(data);
		/* mirrored groups: the project's state goes to QSettings for the code that reads it there */
		QSettings s;
		for (const QString &g : Mirrored())
			s.remove(g);
		mirrorSeen_.clear();
		for (const auto &[k, v] : data_.values) {
			const QString key = QString::fromStdString(k);
			if (Mirrored().contains(key.section('/', 0, 0))) {
				s.setValue(key, FromJsonText(v));
				mirrorSeen_[k] = v;
			}
		}
		RememberRecent(path_);
		QSettings().setValue("project/last", path_);
		StartTimers();
	}

	/* now (debounced saves call this too); false if the file could not be written */
	bool Save()
	{
		if (saving_)
			return true;
		saving_ = true;
		if (beforeSave_)
			beforeSave_();
		PullMirrored();
		saving_ = false;
		dirty_ = false;
		if (path_.isEmpty())
			return false;
		QString err;
		const bool ok = Write(path_, data_, &err);
		error_ = ok ? QString() : err;
		if (ok)
			savedAt_ = QDateTime::currentDateTime();
		if (onSaved_)
			onSaved_();
		return ok;
	}
	/* «Сохранить как»: the project continues in the new file */
	bool SaveAs(const QString &path)
	{
		const QString old = path_;
		path_ = QDir::fromNativeSeparators(path);
		if (!Save()) {
			path_ = old;
			return false;
		}
		RememberRecent(path_);
		QSettings().setValue("project/last", path_);
		return true;
	}
	QDateTime SavedAt() const { return savedAt_; }
	bool Dirty() const { return dirty_; }

	static QStringList Recent()
	{
		QStringList out;
		for (const QString &p : QSettings().value("project/recent").toStringList())
			if (QFileInfo::exists(p))
				out << p;
		return out;
	}

private:
	Model() = default;

	void Changed()
	{
		dirty_ = true;
		if (debounce_ && !saving_)
			debounce_->start();
	}

	void StartTimers()
	{
		if (!QCoreApplication::instance() || debounce_)
			return;
		debounce_ = new QTimer(QCoreApplication::instance());
		debounce_->setSingleShot(true);
		debounce_->setInterval(1000);
		QObject::connect(debounce_, &QTimer::timeout, [this]() { Save(); });
		/* mirrored groups have no change signal: look every 2 s */
		poll_ = new QTimer(QCoreApplication::instance());
		poll_->setInterval(2000);
		QObject::connect(poll_, &QTimer::timeout, [this]() {
			if (PullMirrored())
				Changed();
		});
		poll_->start();
		/* state that changes without a setValue (a fader dragged): looked at every 10 s */
		periodic_ = new QTimer(QCoreApplication::instance());
		periodic_->setInterval(10000);
		QObject::connect(periodic_, &QTimer::timeout, [this]() {
			if (beforeSave_ && !saving_) {
				saving_ = true;
				beforeSave_();
				saving_ = false;
			}
			if (dirty_)
				Save();
		});
		periodic_->start();
		QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, [this]() { Save(); });
	}

	/* QSettings -> project for the mirrored groups; a key the program did not change since it was
	 * put there keeps the project's value (it may have been set through Store() meanwhile) */
	bool PullMirrored()
	{
		QSettings s;
		bool changed = false;
		std::map<std::string, std::string> now;
		for (const QString &g : Mirrored()) {
			s.beginGroup(g);
			for (const QString &k : s.allKeys())
				now[(g + "/" + k).toStdString()] = ToJsonText(s.value(k));
			s.endGroup();
		}
		for (const auto &[k, v] : now) {
			auto seen = mirrorSeen_.find(k);
			if (seen != mirrorSeen_.end() && seen->second == v)
				continue;
			mirrorSeen_[k] = v;
			if (data_.Get(k, "\x01") != v) {
				data_.values[k] = v;
				changed = true;
			}
		}
		for (auto it = mirrorSeen_.begin(); it != mirrorSeen_.end();) {
			if (!now.count(it->first)) {
				if (data_.values.erase(it->first))
					changed = true;
				it = mirrorSeen_.erase(it);
			} else {
				++it;
			}
		}
		return changed;
	}

	static void RememberRecent(const QString &path)
	{
		if (path.isEmpty())
			return;
		QSettings s;
		QStringList list = s.value("project/recent").toStringList();
		list.removeAll(path);
		list.prepend(path);
		while (list.size() > 10)
			list.removeLast();
		s.setValue("project/recent", list);
	}

	myobs::ProjectData data_;
	QString path_;
	QString error_;
	QDateTime savedAt_;
	bool dirty_ = false;
	bool saving_ = false;
	std::map<std::string, std::string> mirrorSeen_;
	std::function<void()> beforeSave_;
	std::function<void()> onSaved_;
	QTimer *debounce_ = nullptr;
	QTimer *poll_ = nullptr;
	QTimer *periodic_ = nullptr;
};

/* the store: proj::Store().value(...) / setValue(...) */
inline Model &Store()
{
	return Model::Get();
}

/* a free file name "<folder>/<name>.myobs" (adds " 2", " 3" ... if taken) */
inline QString FreePath(const QString &folder, const QString &name)
{
	QString clean = name.trimmed();
	for (const QChar c : QString("<>:\"/\\|?*"))
		clean.replace(c, '_');
	if (clean.isEmpty())
		clean = TR("Project", "Project");
	QString path = folder + "/" + clean + "." + Extension();
	for (int n = 2; QFileInfo::exists(path); n++)
		path = folder + "/" + clean + QString(" %1.").arg(n) + Extension();
	return path;
}

/* project keys still in QSettings (versions before the project file) -> a project */
inline myobs::ProjectData FromLegacySettings(bool removeThem)
{
	myobs::ProjectData d;
	QSettings s;
	for (const QString &key : s.allKeys()) {
		if (!Groups().contains(key.section('/', 0, 0)) || AppWideKey(key))
			continue;
		d.values[key.toStdString()] = ToJsonText(s.value(key));
		if (removeThem && !Mirrored().contains(key.section('/', 0, 0)))
			s.remove(key);
	}
	return d;
}

/* At start, before the engine reads the format: the project from the command line (a .myobs file
 * opened from Explorer), else the last one, else a new one (taking over settings of older
 * versions). `warning` gets a message for the user if the last project could not be opened. */
inline void OpenAtStart(const QString &fromCommandLine, const QString &folder, QString &warning)
{
	QSettings s;
	QString path = fromCommandLine.isEmpty() ? s.value("project/last").toString() : fromCommandLine;
	myobs::ProjectData data;
	if (!path.isEmpty()) {
		QString err;
		if (Model::Read(path, data, &err)) {
			Store().Use(path, std::move(data));
			return;
		}
		warning = TR("Project", "Project «%1» did not open: %2.\nA new project was created.").arg(QDir::toNativeSeparators(path), err);
	}
	const bool first = s.value("project/last").toString().isEmpty() && fromCommandLine.isEmpty();
	data = first ? FromLegacySettings(true) : myobs::ProjectData();
	const QString file = FreePath(folder.isEmpty() ? DefaultFolder() : folder, first ? TR("Project", "My project") : TR("Project", "New project"));
	QString err;
	if (!Model::Write(file, data, &err) && warning.isEmpty())
		warning = TR("Project", "The project is not saved to «%1»: %2").arg(QDir::toNativeSeparators(file), err);
	Store().Use(file, std::move(data));
}

} // namespace proj
