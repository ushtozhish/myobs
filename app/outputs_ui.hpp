/* «NDI / SRT выходы»: NDI and SRT outputs, each with its own picture (Program, Preview, clean program,
 * multiview, a screen, any input) and a sound bus, their settings page (one tab, cards),
 * start / stop of each, «Запуск» of each (by hand / when MyOBS starts / with «● Эфир» / with «● Запись»,
 * core/projectformat.hpp StartMode; FollowShow), the commands of the category «Выходы»
 * (ndi/start|stop, srt/start|stop, input/reconnect), and the network inputs «+ SRT» / «+ URL»
 * (state on the tile, numbers in «Аналитика»).
 *
 * The NDI outputs are kept on this computer (QSettings «outputs/ndi»), like the stream platforms. */
#pragma once

#include "i18n.hpp"

#include <obs.h>

#include "commands.hpp"
#include "projectformat.hpp" /* StartMode */
#include "ndiout.hpp"
#include "osc.hpp" /* LocalIPv4 */
#include "screenfeeds.hpp"
#include "streams.hpp"
#include "switcher.hpp"

#include <QCheckBox>
#include <QClipboard>
#include <QGuiApplication>
#include <QSpinBox>
#include <QUrl>
#include <QUrlQuery>
#include <QColor>
#include <QComboBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>

#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace outputsui {

/* ---- what the outputs need from the program (set by the main window) ---- */
struct Context {
	myobs::Switcher *sw = nullptr;
	std::function<appstreams::StreamControl *()> streams;
	std::function<myobs::ScreenBuses *()> buses;
	std::function<obs_source_t *()> multiview;
	std::function<QStringList()> inputNames; // names of the inputs, in order
};

inline Context &Ctx()
{
	static Context c;
	return c;
}

/* a card above the NDI outputs: the virtual camera (vcam_ui.hpp), made by the main window */
inline std::function<QWidget *(QWidget *)> &TopCard()
{
	static std::function<QWidget *(QWidget *)> f;
	return f;
}

/* ---- NDI outputs: settings ---- */

struct NdiCfg {
	QString id;
	QString name = "MyOBS Program";
	QString feed = "program"; // program | preview | clean | multiview | bus | input
	int index = 0;            // bus: screen from 0
	QString input;            // input: its name (kept when inputs move)
	int bus = 0;              // 0 Master, 1 A, 2 B; -1 = no sound
	myobs::projfmt::StartMode start = myobs::projfmt::StartMode::Manual; // «Запуск»
	QString groups;
};

inline std::vector<NdiCfg> LoadNdi()
{
	std::vector<NdiCfg> out;
	const QJsonArray arr = QJsonDocument::fromJson(QSettings().value("outputs/ndi").toByteArray()).array();
	for (const QJsonValue &v : arr) {
		const QJsonObject o = v.toObject();
		NdiCfg c;
		c.id = o["id"].toString();
		if (c.id.isEmpty())
			continue;
		c.name = o["name"].toString("MyOBS Program");
		c.feed = o["feed"].toString("program");
		c.index = o["index"].toInt(0);
		c.input = o["input"].toString();
		c.bus = std::clamp(o["bus"].toInt(0), -1, 2);
		c.start = myobs::projfmt::StartModeFrom(o["start"].toString().toStdString(), o["autostart"].toBool(false));
		c.groups = o["groups"].toString();
		out.push_back(c);
	}
	return out;
}

inline void SaveNdi(const std::vector<NdiCfg> &list)
{
	QJsonArray arr;
	for (const NdiCfg &c : list) {
		QJsonObject o;
		o["id"] = c.id;
		o["name"] = c.name;
		o["feed"] = c.feed;
		o["index"] = c.index;
		if (!c.input.isEmpty())
			o["input"] = c.input;
		o["bus"] = c.bus;
		o["start"] = myobs::projfmt::StartModeKey(c.start);
		o["autostart"] = c.start == myobs::projfmt::StartMode::WithProgram; /* older versions */
		if (!c.groups.isEmpty())
			o["groups"] = c.groups;
		arr.append(o);
	}
	QSettings().setValue("outputs/ndi", QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

inline QString NewId()
{
	return QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
}

inline QString FeedText(const NdiCfg &c)
{
	if (c.feed == "preview")
		return TR("Outputs", "Preview");
	if (c.feed == "clean")
		return TR("Outputs", "Program without overlays");
	if (c.feed == "multiview")
		return TR("Outputs", "Multiview");
	if (c.feed == "bus")
		return TR("Outputs", "Screen %1").arg(c.index + 1);
	if (c.feed == "input")
		return TR("Outputs", "Input «%1»").arg(c.input);
	return TR("Outputs", "Program");
}

/* ---- NDI outputs: running ---- */

class NdiControl {
public:
	NdiControl()
	{
		engine_.SetResolver([](myobs::NdiFeed f, int index) -> obs_source_t * {
			Context &c = Ctx();
			switch (f) {
			case myobs::NdiFeed::Preview:
				return c.sw ? c.sw->InputScene(c.sw->Preview()) : nullptr;
			case myobs::NdiFeed::Clean:
				return c.sw ? c.sw->CleanProgram() : nullptr;
			case myobs::NdiFeed::Multiview:
				return c.multiview ? c.multiview() : nullptr;
			case myobs::NdiFeed::Bus: {
				myobs::ScreenBuses *b = c.buses ? c.buses() : nullptr;
				return b ? b->Source(index) : nullptr;
			}
			case myobs::NdiFeed::Input:
				return c.sw ? c.sw->InputScene(index) : nullptr;
			default:
				return nullptr;
			}
		});
	}

	myobs::NdiOutputs &Engine() { return engine_; }

	/* by id or by NDI name; false: error() */
	bool Start(const QString &idOrName, QString *error = nullptr)
	{
		for (const NdiCfg &c : LoadNdi())
			if (c.id == idOrName || c.name.compare(idOrName, Qt::CaseInsensitive) == 0)
				return StartCfg(c, error);
		if (error)
			*error = TR("Outputs", "no NDI output «%1»").arg(idOrName);
		return false;
	}

	bool StartCfg(const NdiCfg &c, QString *error = nullptr)
	{
		myobs::NdiOutputConfig o;
		o.id = c.id.toStdString();
		o.name = c.name.trimmed().isEmpty() ? std::string("MyOBS") : c.name.trimmed().toStdString();
		o.feed = myobs::NdiFeedFromKey(c.feed.toStdString());
		o.index = c.index;
		o.audioBus = c.bus;
		o.groups = c.groups.toStdString();
		if (o.feed == myobs::NdiFeed::Input) {
			const QStringList names = Ctx().inputNames ? Ctx().inputNames() : QStringList();
			o.index = (int)names.indexOf(c.input);
			if (o.index < 0) {
				if (error)
					*error = TR("Outputs", "the input «%1» is not in the project").arg(c.input);
				return false;
			}
		}
		if (o.feed == myobs::NdiFeed::Multiview && !(Ctx().multiview && Ctx().multiview())) {
			if (error)
				*error = TR("Outputs", "the multiview is not made yet");
			return false;
		}
		if (!engine_.Start(o)) {
			if (error)
				*error = i18n::TrCore(engine_.Error(), "Plugins");
			errors_[c.id] = i18n::TrCore(engine_.Error(), "Plugins");
			return false;
		}
		errors_.erase(c.id);
		return true;
	}

	void Stop(const QString &idOrName)
	{
		for (const NdiCfg &c : LoadNdi())
			if (c.id == idOrName || c.name.compare(idOrName, Qt::CaseInsensitive) == 0)
				engine_.Stop(c.id.toStdString());
		engine_.Stop(idOrName.toStdString());
	}

	void StopAll() { engine_.StopAll(); }
	bool IsOn(const QString &id) const { return engine_.IsOn(id.toStdString()); }
	QString LastError(const QString &id) const
	{
		auto it = errors_.find(id);
		return it == errors_.end() ? QString() : it->second;
	}

	/* «При запуске MyOBS» */
	QStringList StartAutostart()
	{
		QStringList errors;
		for (const NdiCfg &c : LoadNdi())
			if (c.start == myobs::projfmt::StartMode::WithProgram) {
				QString e;
				if (!StartCfg(c, &e))
					errors << c.name + ": " + e;
			}
		return errors;
	}

	/* the tile's «NDI out»: the input's own NDI output on / off (made on first use) */
	bool InputOn(const QString &input) const
	{
		for (const NdiCfg &c : LoadNdi())
			if (c.feed == "input" && c.input == input)
				return engine_.IsOn(c.id.toStdString());
		return false;
	}

	bool ToggleInput(const QString &input, QString *error)
	{
		std::vector<NdiCfg> list = LoadNdi();
		for (const NdiCfg &c : list)
			if (c.feed == "input" && c.input == input) {
				if (engine_.IsOn(c.id.toStdString())) {
					engine_.Stop(c.id.toStdString());
					return true;
				}
				return StartCfg(c, error);
			}
		NdiCfg c;
		c.id = NewId();
		c.feed = "input";
		c.input = input;
		c.name = "MyOBS " + input;
		c.bus = 0;
		list.push_back(c);
		SaveNdi(list);
		return StartCfg(c, error);
	}

	/* an input renamed: its NDI outputs follow */
	void RenameInput(const QString &from, const QString &to)
	{
		std::vector<NdiCfg> list = LoadNdi();
		bool changed = false;
		for (NdiCfg &c : list)
			if (c.feed == "input" && c.input == from) {
				c.input = to;
				changed = true;
			}
		if (changed)
			SaveNdi(list);
	}

	std::vector<myobs::NdiOutputStatus> Status() { return engine_.Status(); }

private:
	myobs::NdiOutputs engine_;
	std::map<QString, QString> errors_;
};

inline NdiControl *&NdiPtr()
{
	static NdiControl *p = nullptr;
	return p;
}

inline NdiControl *Ndi()
{
	return NdiPtr();
}

/* a short line of an NDI output's state (page, analytics) */
inline QString NdiStateText(const myobs::NdiOutputStatus &s, QColor *color = nullptr)
{
	QString t;
	if (!s.running) {
		t = TR("Outputs", "stopped");
		if (!s.error.empty())
			t += ": " + i18n::TrCore(s.error, "Plugins");
		if (color)
			*color = QColor("#e0312b");
		return t;
	}
	t = TR("Outputs", "● sending, receivers: %1").arg(s.connections);
	if (s.tallyProgram)
		t += TR("Outputs", ", on PROGRAM");
	else if (s.tallyPreview)
		t += TR("Outputs", ", on PREVIEW");
	t += TR("Outputs", ", %1 fps, %2 ms per frame").arg(s.fps, 0, 'f', 1).arg(s.costMs, 0, 'f', 2);
	if (s.ownRender)
		t += TR("Outputs", ", own render");
	if (color)
		*color = s.connections ? QColor("#3ec46d") : QColor("#e0b31e");
	return t;
}

/* ---- SRT outputs: each its own picture (like NDI), sound bus, caller / listener ----
 *
 * Kept on this computer (QSettings «outputs/srt», passphrases «outputs/srtKeys/<id>»). They used to be the
 * «SRT (own server)» platforms of «Стрим»: those move here once (feed: program). Program shares the
 * encoder of the recording / stream when its settings match; any other picture is rendered in a view of its
 * own (myobs::FeedView) with its own encoder. Encoder settings: those of «Стрим». */

struct SrtCfg {
	QString id;
	QString name = "SRT";
	QString feed = "program"; // as NdiCfg: program | preview | clean | multiview | bus | input
	int index = 0;
	QString input;
	int bus = 0; // 0 Master, 1 A, 2 B
	QString mode = "caller"; // caller | listener
	QString host;            // caller: the receiver; listener: local address (empty = all network cards)
	int port = 9000;
	int latency = 200; // ms
	int keyLen = 0;    // 0 auto, 16 / 24 / 32
	QString streamId;
	QString passphrase;
	QStringList bondIps; // bond: the connections to send over (empty = all with internet)
	bool adaptive = false;        // caller / bond: the bitrate follows the connections (on by default for bonding)
	int abrMin = 0, abrMax = 0;   // its bounds, kbit/s; 0 = automatic
	myobs::projfmt::StartMode start = myobs::projfmt::StartMode::Manual; // «Запуск»
};

/* the address MyOBS's SRT output opens (FFmpeg / OBS SRT: latency in microseconds) */
inline QString SrtOutputUrl(const SrtCfg &c)
{
	appstreams::PlatformCfg p;
	p.srtMode = c.mode;
	p.srtHost = c.host;
	p.srtPort = c.port;
	p.srtLatency = c.latency;
	p.srtKeyLen = c.keyLen;
	p.srtBondIps = c.bondIps;
	return appstreams::SrtUrl(p);
}

/* the address the receiver types (vMix, OBS, Larix, a decoder, «+ SRT» of MyOBS): with every sign */
inline QString SrtReceiverAddress(const SrtCfg &c, bool hidePassphrase, const QString &thisIp)
{
	QString url = c.mode == "listener" ? QString("srt://%1:%2?mode=caller&latency=%3").arg(thisIp).arg(c.port).arg(c.latency)
					   : QString("srt://:%1?mode=listener&latency=%2").arg(c.port).arg(c.latency);
	if (!c.passphrase.isEmpty())
		url += "&passphrase=" + (hidePassphrase ? QString(c.passphrase.size(), QChar(0x2022)) : c.passphrase);
	if (!c.streamId.isEmpty())
		url += "&streamid=" + c.streamId;
	return url;
}

inline QString ThisComputerIp()
{
	const std::vector<std::string> ips = myobs::LocalIPv4();
	return ips.empty() ? QString("127.0.0.1") : QString::fromStdString(ips.front());
}

inline SrtCfg SrtFromJson(const QJsonObject &o)
{
	SrtCfg c;
	c.id = o["id"].toString();
	c.name = o["name"].toString("SRT");
	c.feed = o["feed"].toString("program");
	c.index = o["index"].toInt(0);
	c.input = o["input"].toString();
	c.bus = std::clamp(o["bus"].toInt(0), 0, 2);
	c.mode = o["mode"].toString("caller");
	if (c.mode != "listener" && c.mode != "bond")
		c.mode = "caller";
	for (const QJsonValue &ip : o["bond_ips"].toArray())
		c.bondIps << ip.toString();
	c.host = o["host"].toString();
	c.port = std::clamp(o["port"].toInt(9000), 1, 65535);
	c.latency = std::clamp(o["latency"].toInt(200), 20, 20000);
	c.keyLen = o["keylen"].toInt(0);
	c.streamId = o["streamid"].toString();
	c.adaptive = o["adaptive"].toBool(c.mode == "bond");
	c.abrMin = std::clamp(o["abr_min"].toInt(0), 0, 50000);
	c.abrMax = std::clamp(o["abr_max"].toInt(0), 0, 50000);
	c.start = myobs::projfmt::StartModeFrom(o["start"].toString().toStdString(), o["autostart"].toBool(false));
	return c;
}

inline QJsonObject SrtToJson(const SrtCfg &c)
{
	QJsonObject o;
	o["id"] = c.id;
	o["name"] = c.name;
	o["feed"] = c.feed;
	o["index"] = c.index;
	if (!c.input.isEmpty())
		o["input"] = c.input;
	o["bus"] = c.bus;
	o["mode"] = c.mode;
	o["host"] = c.host;
	o["port"] = c.port;
	o["latency"] = c.latency;
	o["keylen"] = c.keyLen;
	o["streamid"] = c.streamId;
	if (!c.bondIps.isEmpty())
		o["bond_ips"] = QJsonArray::fromStringList(c.bondIps);
	o["adaptive"] = c.adaptive;
	o["abr_min"] = c.abrMin;
	o["abr_max"] = c.abrMax;
	o["start"] = myobs::projfmt::StartModeKey(c.start);
	o["autostart"] = c.start == myobs::projfmt::StartMode::WithProgram; /* older versions */
	return o;
}

inline void SaveSrt(const std::vector<SrtCfg> &list)
{
	QSettings s;
	QJsonArray arr;
	QStringList ids;
	for (const SrtCfg &c : list) {
		arr.append(SrtToJson(c));
		s.setValue("outputs/srtKeys/" + c.id, c.passphrase);
		ids << c.id;
	}
	s.setValue("outputs/srt", QJsonDocument(arr).toJson(QJsonDocument::Compact));
	s.beginGroup("outputs/srtKeys");
	for (const QString &k : s.childKeys())
		if (!ids.contains(k))
			s.remove(k);
	s.endGroup();
}

/* an «SRT (own server)» platform or a custom srt://… platform of «Стрим» as an SRT output (feed: program) */
inline bool SrtFromPlatform(const appstreams::PlatformCfg &p, SrtCfg &c)
{
	c.id = p.id;
	c.name = p.name.isEmpty() ? QString("SRT") : p.name;
	c.bus = p.bus;
	c.start = p.autostart ? myobs::projfmt::StartMode::WithProgram : myobs::projfmt::StartMode::Manual;
	if (p.IsSrt()) {
		c.mode = p.srtMode;
		c.host = p.srtHost;
		c.port = p.srtPort;
		c.latency = p.srtLatency;
		c.keyLen = p.srtKeyLen;
		c.streamId = p.srtStreamId;
		c.passphrase = p.key;
		c.bondIps = p.srtBondIps;
		c.adaptive = p.srtAdaptive;
		c.abrMin = p.srtAbrMin;
		c.abrMax = p.srtAbrMax;
		return true;
	}
	if (!p.server.trimmed().startsWith("srt://"))
		return false;
	const QUrl u(p.server.trimmed());
	const QUrlQuery q(u);
	c.mode = q.queryItemValue("mode") == "listener" ? "listener" : "caller";
	c.host = u.host() == "0.0.0.0" ? QString() : u.host();
	c.port = u.port(9000);
	if (q.hasQueryItem("latency")) {
		const qint64 l = q.queryItemValue("latency").toLongLong();
		c.latency = std::clamp((int)(l < 100000 ? l : l / 1000), 20, 20000); /* ms, or FFmpeg's µs */
	}
	c.keyLen = q.queryItemValue("pbkeylen").toInt();
	c.streamId = q.hasQueryItem("streamid") ? q.queryItemValue("streamid") : p.key.trimmed();
	c.passphrase = q.queryItemValue("passphrase");
	return true;
}

/* the SRT outputs; the first time, the SRT platforms of «Стрим» move here (and leave «Стрим») */
inline std::vector<SrtCfg> LoadSrt()
{
	QSettings s;
	std::vector<SrtCfg> out;
	if (!s.contains("outputs/srt")) {
		std::vector<appstreams::PlatformCfg> rest;
		for (const appstreams::PlatformCfg &p : appstreams::LoadPlatforms()) {
			SrtCfg c;
			if (SrtFromPlatform(p, c))
				out.push_back(c);
			else
				rest.push_back(p);
		}
		SaveSrt(out); /* also when there were none: done once */
		if (!out.empty()) {
			appstreams::SavePlatforms(rest);
			blog(LOG_INFO, "[MyOBS] %d SRT platform(s) of «Stream» moved to «NDI / SRT outputs»", (int)out.size());
		}
		return out;
	}
	for (const QJsonValue &v : QJsonDocument::fromJson(s.value("outputs/srt").toByteArray()).array()) {
		SrtCfg c = SrtFromJson(v.toObject());
		if (c.id.isEmpty())
			continue;
		c.passphrase = s.value("outputs/srtKeys/" + c.id).toString();
		out.push_back(c);
	}
	return out;
}

/* the address, the key length and the passphrase: what is wrong, empty when all is right */
inline QString SrtProblem(const SrtCfg &c)
{
	const int n = (int)c.passphrase.size();
	if (n && (n < 10 || n > 79))
		return TR("Outputs", "the passphrase must be 10–79 characters");
	if (c.mode == "caller" && c.host.trimmed().isEmpty())
		return TR("Outputs", "no receiver address (Caller calls it)");
	if (c.mode == "bond" && c.host.trimmed().isEmpty())
		return TR("Outputs", "no bonding server address");
	return {};
}

/* SRT outputs kept elsewhere: the field output to the bonding server (Settings → «Бондинг», bond_ui.hpp). They
 * start, stop and follow their «Запуск» like the others, without a card on this page. */
inline std::function<std::vector<SrtCfg>()> &ExtraSrt()
{
	static std::function<std::vector<SrtCfg>()> f;
	return f;
}

/* the SRT outputs of this page and those kept elsewhere */
inline std::vector<SrtCfg> AllSrt()
{
	std::vector<SrtCfg> out = LoadSrt();
	if (ExtraSrt())
		for (const SrtCfg &c : ExtraSrt()())
			out.push_back(c);
	return out;
}

inline QString FeedKey(const QString &feed, int index, const QString &input)
{
	return feed == "bus" ? QString("bus:%1").arg(index) : feed == "input" ? "input:" + input : feed;
}

inline void FeedFromKey(const QString &key, QString &feed, int &index, QString &input)
{
	if (key.startsWith("bus:")) {
		feed = "bus";
		index = key.mid(4).toInt();
	} else if (key.startsWith("input:")) {
		feed = "input";
		input = key.mid(6);
	} else {
		feed = key;
	}
}

/* «Picture»: the same list for NDI and SRT outputs */
inline void FillFeeds(QComboBox *c, const QString &feed, int index, const QString &input)
{
	c->addItem(TR("Outputs", "Program"), "program");
	c->addItem(TR("Outputs", "Preview"), "preview");
	c->addItem(TR("Outputs", "Program without overlays"), "clean");
	c->addItem(TR("Outputs", "Multiview"), "multiview");
	for (int i = 0; i < myobs::ScreenBuses::kMax; i++)
		c->addItem(TR("Outputs", "Screen %1").arg(i + 1), QString("bus:%1").arg(i));
	const QStringList inputs = Ctx().inputNames ? Ctx().inputNames() : QStringList();
	for (const QString &n : inputs)
		c->addItem(TR("Outputs", "Input «%1»").arg(n), "input:" + n);
	if (feed == "input" && !inputs.contains(input))
		c->addItem(TR("Outputs", "Input «%1» (not in this project)").arg(input), "input:" + input);
	c->setCurrentIndex(std::max(0, c->findData(FeedKey(feed, index, input))));
}

class SrtControl {
public:
	SrtControl()
	{
		streamer_.SetRetryPolicy(2000, 1.5, 15000);
		(void)LoadSrt(); /* moves the SRT platforms of «Стрим» here once */
	}
	~SrtControl() { streamer_.StopAll(); }

	bool Start(const QString &idOrName, QString *error = nullptr)
	{
		for (const SrtCfg &c : AllSrt())
			if (c.id == idOrName || c.name.compare(idOrName, Qt::CaseInsensitive) == 0)
				return StartCfg(c, error);
		if (error)
			*error = TR("Outputs", "no SRT output «%1»").arg(idOrName);
		return false;
	}

	bool StartCfg(const SrtCfg &c, QString *error = nullptr)
	{
		auto fail = [&](const QString &e) {
			errors_[c.id] = e;
			if (error)
				*error = e;
			return false;
		};
		if (streamer_.IsOn(c.id.toStdString()))
			return true;
		if (const QString p = SrtProblem(c); !p.isEmpty())
			return fail(p);
		myobs::StreamTarget t;
		t.id = c.id.toStdString();
		t.name = (c.name.isEmpty() ? QString("SRT") : c.name).toStdString();
		t.server = SrtOutputUrl(c).toStdString();
		t.key = c.streamId.trimmed().toStdString();
		t.passphrase = c.passphrase.trimmed().toStdString();
		t.audioBus = (uint32_t)std::clamp(c.bus, 0, 2);
		if (c.mode == "bond")
			for (const QString &ip : c.bondIps)
				t.bondIps.push_back(ip.toStdString());
		t.adaptive = c.adaptive && c.mode != "listener";
		t.minKbps = (uint32_t)std::max(0, c.abrMin);
		t.maxKbps = (uint32_t)std::max(0, c.abrMax);
		const myobs::NdiFeed feed = myobs::NdiFeedFromKey(c.feed.toStdString());
		if (feed != myobs::NdiFeed::Program) {
			int index = c.index;
			if (feed == myobs::NdiFeed::Input) {
				const QStringList names = Ctx().inputNames ? Ctx().inputNames() : QStringList();
				index = (int)names.indexOf(c.input);
				if (index < 0)
					return fail(TR("Outputs", "the input «%1» is not in the project").arg(c.input));
			}
			if (feed == myobs::NdiFeed::Multiview && !(Ctx().multiview && Ctx().multiview()))
				return fail(TR("Outputs", "the multiview is not made yet"));
			auto view = std::make_shared<myobs::FeedView>();
			std::string e;
			if (!view->Make(Resolver(), feed, index, t.name, e))
				return fail(i18n::TrCore(e, "Plugins"));
			t.video = view->Video();
			t.hold = view; /* released after the output and its encoders */
		}
		streamer_.SetSettings(appstreams::LoadStreamSettings());
		if (!streamer_.Start(t))
			return fail(i18n::TrCore(streamer_.Error()));
		errors_.erase(c.id);
		return true;
	}

	void Stop(const QString &idOrName)
	{
		for (const SrtCfg &c : AllSrt())
			if (c.id == idOrName || c.name.compare(idOrName, Qt::CaseInsensitive) == 0)
				streamer_.Stop(c.id.toStdString());
		streamer_.Stop(idOrName.toStdString());
	}
	void StopAll() { streamer_.StopAll(); }
	bool IsOn(const QString &id) const { return streamer_.IsOn(id.toStdString()); }
	bool AnyOn() const { return streamer_.AnyOn(); }
	QString LastError(const QString &id) const
	{
		auto it = errors_.find(id);
		return it == errors_.end() ? QString() : it->second;
	}
	std::vector<myobs::StreamStatus> Status() { return streamer_.Status(); }

	QStringList StartAutostart()
	{
		QStringList errors;
		for (const SrtCfg &c : AllSrt())
			if (c.start == myobs::projfmt::StartMode::WithProgram) {
				QString e;
				if (!StartCfg(c, &e))
					errors << c.name + ": " + e;
			}
		return errors;
	}

	/* the picture of a feed (render thread): as the NDI outputs see it */
	static myobs::NdiOutputs::Resolver Resolver()
	{
		return [](myobs::NdiFeed f, int index) -> obs_source_t * {
			Context &c = Ctx();
			switch (f) {
			case myobs::NdiFeed::Preview:
				return c.sw ? c.sw->InputScene(c.sw->Preview()) : nullptr;
			case myobs::NdiFeed::Clean:
				return c.sw ? c.sw->CleanProgram() : nullptr;
			case myobs::NdiFeed::Multiview:
				return c.multiview ? c.multiview() : nullptr;
			case myobs::NdiFeed::Bus: {
				myobs::ScreenBuses *b = c.buses ? c.buses() : nullptr;
				return b ? b->Source(index) : nullptr;
			}
			case myobs::NdiFeed::Input:
				return c.sw ? c.sw->InputScene(index) : nullptr;
			default:
				return nullptr;
			}
		};
	}

private:
	myobs::Streamer streamer_;
	std::map<QString, QString> errors_;
};

inline SrtControl *&SrtPtr()
{
	static SrtControl *p = nullptr;
	return p;
}

inline SrtControl *Srt()
{
	return SrtPtr();
}

inline bool StartSrt(const QString &idOrName)
{
	if (!Srt())
		return false;
	if (!idOrName.isEmpty())
		return Srt()->Start(idOrName);
	bool ok = true;
	for (const SrtCfg &c : AllSrt())
		ok = Srt()->StartCfg(c) && ok;
	return ok;
}

inline bool StopSrt(const QString &idOrName)
{
	if (!Srt())
		return false;
	if (idOrName.isEmpty())
		Srt()->StopAll();
	else
		Srt()->Stop(idOrName);
	return true;
}

inline const myobs::StreamStatus *FindStream(const std::vector<myobs::StreamStatus> &st, const QString &id)
{
	for (const myobs::StreamStatus &s : st)
		if (QString::fromStdString(s.id) == id)
			return &s;
	return nullptr;
}

inline QString SrtStateText(const myobs::StreamStatus *s, QColor *color = nullptr)
{
	if (!s) {
		if (color)
			*color = QColor("#8a8f97");
		return TR("Outputs", "stopped");
	}
	QString t;
	QColor c("#e0b31e");
	switch (s->state) {
	case myobs::StreamState::Live:
		t = TR("Outputs", "● live, %1 kbps, lost frames %2, congestion %3%").arg((int)(s->kbps + 0.5)).arg(s->dropped).arg((int)(s->congestion * 100 + 0.5));
		c = QColor("#3ec46d");
		break;
	case myobs::StreamState::Connecting:
		t = s->listener ? TR("Outputs", "waiting for the receiver to call in…") : TR("Outputs", "connecting…");
		break;
	case myobs::StreamState::Waiting:
		t = TR("Outputs", "reconnect %1 in %2 s").arg(s->reconnects).arg((int)std::ceil(s->retryInSec));
		c = QColor("#e07b1e");
		break;
	default:
		t = TR("Outputs", "stopped");
	}
	if (!s->error.empty() && s->state != myobs::StreamState::Live)
		t += " — " + i18n::TrCore(s->error);
	if (color)
		*color = c;
	return t;
}

/* ---- the settings page ---- */

class OutputsPage : public QWidget {
public:
	explicit OutputsPage(QWidget *parent) : QWidget(parent)
	{
		auto *v = new QVBoxLayout(this);
		v->addWidget(Note(TR("Outputs", "Every output sends its own picture — the program, Preview, the program without overlays, the multiview, a screen or one input — with one sound bus. NDI: a source on the network for vMix, OBS, Resolume, NDI Studio Monitor. SRT: MPEG-TS to a receiver, a server or another studio. Every picture other than Program is rendered separately (more load on the graphics card)."),
				  this));
		if (TopCard())
			v->addWidget(TopCard()(this));
		v->addWidget(new QLabel(TR("Outputs", "<b>NDI outputs</b>"), this));
		v->addWidget(Note(TR("Outputs", "Receivers see «COMPUTER (name)». Needs the NDI Runtime (NDI Tools) on this computer."), this));
		ndiHost_ = new QWidget(this);
		ndiCards_ = new QVBoxLayout(ndiHost_);
		ndiCards_->setContentsMargins(0, 0, 0, 0);
		ndiCards_->setSpacing(8);
		v->addWidget(ndiHost_);

		auto *line = new QFrame(this);
		line->setFrameShape(QFrame::HLine);
		line->setStyleSheet("color: #33373e;");
		v->addWidget(line);
		v->addWidget(new QLabel(TR("Outputs", "<b>SRT outputs</b>"), this));
		v->addWidget(Note(TR("Outputs", "Caller: MyOBS calls the receiver at its address and port. Listener: MyOBS waits on the port, the receiver calls this computer. The encoder settings are those of «Stream»."),
				  this));
		srtHost_ = new QWidget(this);
		srtCards_ = new QVBoxLayout(srtHost_);
		srtCards_->setContentsMargins(0, 0, 0, 0);
		srtCards_->setSpacing(8);
		v->addWidget(srtHost_);

		auto *addRow = new QHBoxLayout();
		auto *addNdi = new QPushButton(TR("Outputs", "+ NDI output"), this);
		addNdi->setObjectName("addNdiOutput");
		addNdi->setAutoDefault(false);
		connect(addNdi, &QPushButton::clicked, this, [this]() {
			NdiCfg c;
			c.id = NewId();
			c.name = UniqueName("MyOBS Program");
			AddNdiCard(c);
		});
		auto *addSrt = new QPushButton(TR("Outputs", "+ SRT output"), this);
		addSrt->setObjectName("addSrtOutput");
		addSrt->setAutoDefault(false);
		connect(addSrt, &QPushButton::clicked, this, [this]() {
			SrtCfg c;
			c.id = NewId();
			c.name = TR("Outputs", "SRT output");
			c.mode = "caller";
			c.host = "127.0.0.1";
			AddSrtCard(c);
		});
		addRow->addWidget(addNdi);
		addRow->addWidget(addSrt);
		addRow->addStretch(1);
		v->addLayout(addRow);
		v->addStretch(1);

		for (const NdiCfg &c : LoadNdi())
			AddNdiCard(c);
		for (const SrtCfg &c : LoadSrt())
			AddSrtCard(c);
		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this]() { RefreshState(); });
		timer->start(500);
		RefreshState();
	}

	void Save()
	{
		SaveNdi(CurrentNdi());
		SaveSrt(CurrentSrt());
	}

	int NdiCardCount() const
	{
		int n = 0;
		for (const NdiCard &c : ndiList_)
			n += c.frame ? 1 : 0;
		return n;
	}
	int SrtCardCount() const
	{
		int n = 0;
		for (const SrtCard &c : srtList_)
			n += c.frame ? 1 : 0;
		return n;
	}

private:
	struct NdiCard {
		QString id;
		QPointer<QFrame> frame;
		QComboBox *start = nullptr;
		QLineEdit *name = nullptr;
		QComboBox *feed = nullptr, *bus = nullptr;
		QPushButton *button = nullptr;
		QLabel *state = nullptr;
	};
	struct SrtCard {
		QString id;
		QPointer<QFrame> frame;
		QComboBox *start = nullptr;
		QLineEdit *name = nullptr, *host = nullptr, *passphrase = nullptr, *streamId = nullptr;
		QComboBox *feed = nullptr, *bus = nullptr, *mode = nullptr, *keyLen = nullptr;
		QSpinBox *port = nullptr, *latency = nullptr;
		QLabel *hostLabel = nullptr, *hostExample = nullptr, *address = nullptr, *state = nullptr;
		QPushButton *button = nullptr;
		appstreams::BondPicker *bond = nullptr;
		QLabel *bondLabel = nullptr;
		appstreams::AdaptivePicker *adaptive = nullptr;
		QLabel *adaptiveLabel = nullptr;
	};

	static QLabel *Note(const QString &text, QWidget *parent)
	{
		auto *l = new QLabel(text, parent);
		l->setWordWrap(true);
		l->setObjectName("settingsNote");
		return l;
	}
	static QLabel *Example(const QString &text, QWidget *parent)
	{
		auto *l = new QLabel(text, parent);
		l->setWordWrap(true);
		l->setObjectName("fieldExample");
		l->setTextInteractionFlags(Qt::TextSelectableByMouse);
		l->setStyleSheet("color: #8a8f97;");
		return l;
	}
	static QLabel *RowText(const QString &text, QWidget *parent)
	{
		auto *l = new QLabel(text, parent);
		l->setWordWrap(true);
		l->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
		return l;
	}

	QString UniqueName(const QString &base) const
	{
		QStringList names;
		for (const NdiCard &c : ndiList_)
			if (c.frame)
				names << c.name->text().trimmed();
		QString n = base;
		for (int i = 2; names.contains(n); i++)
			n = QString("%1 %2").arg(base).arg(i);
		return n;
	}

	std::vector<NdiCfg> CurrentNdi() const
	{
		std::vector<NdiCfg> list;
		for (const NdiCard &c : ndiList_) {
			if (!c.frame)
				continue;
			NdiCfg n;
			n.id = c.id;
			n.name = c.name->text().trimmed();
			FeedFromKey(c.feed->currentData().toString(), n.feed, n.index, n.input);
			n.bus = c.bus->currentData().toInt();
			n.start = (myobs::projfmt::StartMode)c.start->currentData().toInt();
			for (const NdiCfg &old : LoadNdi())
				if (old.id == n.id)
					n.groups = old.groups;
			list.push_back(n);
		}
		return list;
	}

	SrtCfg CardCfg(const SrtCard &c) const
	{
		SrtCfg n;
		n.id = c.id;
		n.name = c.name->text().trimmed();
		FeedFromKey(c.feed->currentData().toString(), n.feed, n.index, n.input);
		n.bus = c.bus->currentData().toInt();
		n.mode = c.mode->currentData().toString();
		n.host = c.host->text().trimmed();
		n.port = c.port->value();
		n.latency = c.latency->value();
		n.keyLen = c.keyLen->currentData().toInt();
		n.streamId = c.streamId->text().trimmed();
		n.passphrase = c.passphrase->text().trimmed();
		n.bondIps = c.bond ? c.bond->Ips() : QStringList();
		if (c.adaptive) {
			n.adaptive = c.adaptive->On();
			n.abrMin = c.adaptive->Min();
			n.abrMax = c.adaptive->Max();
		}
		n.start = (myobs::projfmt::StartMode)c.start->currentData().toInt();
		return n;
	}

	std::vector<SrtCfg> CurrentSrt() const
	{
		std::vector<SrtCfg> list;
		for (const SrtCard &c : srtList_)
			if (c.frame)
				list.push_back(CardCfg(c));
		return list;
	}

	/* «Запуск» of an output */
	static QComboBox *StartCombo(myobs::projfmt::StartMode mode, QWidget *parent)
	{
		auto *c = new QComboBox(parent);
		c->setObjectName("outputStart");
		c->addItem(TR("Outputs", "By hand — the Start / Stop button"), (int)myobs::projfmt::StartMode::Manual);
		c->addItem(TR("Outputs", "When MyOBS starts"), (int)myobs::projfmt::StartMode::WithProgram);
		c->addItem(TR("Outputs", "Together with «● Live» (starts and stops with it)"), (int)myobs::projfmt::StartMode::WithLive);
		c->addItem(TR("Outputs", "Together with «● Record» (starts and stops with it)"), (int)myobs::projfmt::StartMode::WithRecord);
		c->setCurrentIndex(std::max(0, c->findData((int)mode)));
		c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		c->setMinimumContentsLength(14);
		c->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		c->setToolTip(TR("Outputs", "The Start / Stop button and the commands work in every mode"));
		return c;
	}

	/* the top row of a card: the name, Delete */
	QFrame *CardFrame(QWidget *host, const char *objectName, QGridLayout *&g)
	{
		auto *frame = new QFrame(host);
		frame->setObjectName(objectName);
		frame->setStyleSheet(QString("QFrame#%1 { border: 1px solid #33373e; background: #202328; }").arg(objectName));
		g = new QGridLayout(frame);
		g->setColumnStretch(1, 1);
		return frame;
	}

	void AddNdiCard(const NdiCfg &cfg)
	{
		NdiCard c;
		c.id = cfg.id;
		QGridLayout *g = nullptr;
		QFrame *frame = CardFrame(ndiHost_, "ndiCard", g);
		c.frame = frame;
		c.start = StartCombo(cfg.start, frame);
		c.name = new QLineEdit(cfg.name, frame);
		c.name->setPlaceholderText(TR("Outputs", "NDI name, e.g. MyOBS Program"));
		c.name->setToolTip(TR("Outputs", "Receivers see «COMPUTER (name)»"));
		auto *remove = new QPushButton(TR("Outputs", "Delete"), frame);
		remove->setAutoDefault(false);
		auto *top = new QHBoxLayout();
		top->addWidget(new QLabel("<b>NDI</b>", frame));
		top->addWidget(c.name, 1);
		top->addWidget(remove);
		g->addLayout(top, 0, 0, 1, 3);
		g->addWidget(RowText(TR("Outputs", "When it starts"), frame), 3, 0);
		g->addWidget(c.start, 3, 1, 1, 2);

		g->addWidget(RowText(TR("Outputs", "Picture"), frame), 1, 0);
		c.feed = new QComboBox(frame);
		c.feed->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		c.feed->setMinimumContentsLength(14);
		c.feed->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		FillFeeds(c.feed, cfg.feed, cfg.index, cfg.input);
		g->addWidget(c.feed, 1, 1, 1, 2);

		g->addWidget(RowText(TR("Outputs", "Sound"), frame), 2, 0);
		c.bus = new QComboBox(frame);
		for (int b = 0; b < 3; b++)
			c.bus->addItem(TR("Stream", appstreams::kBusNames[b]), b);
		c.bus->addItem(TR("Outputs", "No sound"), -1);
		c.bus->setCurrentIndex(std::max(0, c.bus->findData(cfg.bus)));
		auto *busRow = new QHBoxLayout();
		busRow->addWidget(c.bus);
		busRow->addStretch(1);
		c.button = new QPushButton(TR("Outputs", "Start"), frame);
		c.button->setAutoDefault(false);
		busRow->addWidget(c.button);
		g->addLayout(busRow, 2, 1, 1, 2);
		c.state = new QLabel(frame);
		c.state->setWordWrap(true);
		g->addWidget(c.state, 4, 0, 1, 3);

		const size_t index = ndiList_.size();
		ndiList_.push_back(c);
		connect(remove, &QPushButton::clicked, this, [this, index]() {
			NdiCard &card = ndiList_[index];
			if (Ndi())
				Ndi()->Stop(card.id);
			if (card.frame)
				card.frame->deleteLater();
			card.frame = nullptr;
			SaveNdi(CurrentNdi());
		});
		connect(c.button, &QPushButton::clicked, this, [this, index]() {
			NdiCard &card = ndiList_[index];
			if (!Ndi())
				return;
			if (Ndi()->IsOn(card.id)) {
				Ndi()->Stop(card.id);
			} else {
				SaveNdi(CurrentNdi()); /* starts what is on the card */
				QString e;
				for (const NdiCfg &n : CurrentNdi())
					if (n.id == card.id)
						Ndi()->StartCfg(n, &e);
			}
			RefreshState();
		});
		ndiCards_->addWidget(frame);
	}

	void AddSrtCard(const SrtCfg &cfg)
	{
		SrtCard c;
		c.id = cfg.id;
		QGridLayout *g = nullptr;
		QFrame *frame = CardFrame(srtHost_, "srtCard", g);
		c.frame = frame;
		c.start = StartCombo(cfg.start, frame);
		c.name = new QLineEdit(cfg.name, frame);
		c.name->setPlaceholderText(TR("Outputs", "Name, e.g. SRT studio B"));
		c.name->setToolTip(TR("Outputs", "For you and for the commands srt/start, srt/stop"));
		auto *remove = new QPushButton(TR("Outputs", "Delete"), frame);
		remove->setAutoDefault(false);
		auto *top = new QHBoxLayout();
		top->addWidget(new QLabel("<b>SRT</b>", frame));
		top->addWidget(c.name, 1);
		top->addWidget(remove);
		g->addLayout(top, 0, 0, 1, 3);
		int r = 1;
		auto row = [&](const QString &label, QWidget *w) {
			g->addWidget(RowText(label, frame), r, 0);
			g->addWidget(w, r, 1, 1, 2);
			r++;
		};
		auto example = [&](QLabel *l) {
			g->addWidget(l, r, 1, 1, 2);
			r++;
		};

		c.feed = new QComboBox(frame);
		c.feed->setObjectName("srtFeed");
		c.feed->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		c.feed->setMinimumContentsLength(14);
		c.feed->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		FillFeeds(c.feed, cfg.feed, cfg.index, cfg.input);
		row(TR("Outputs", "Picture"), c.feed);
		c.bus = new QComboBox(frame);
		for (int b = 0; b < 3; b++)
			c.bus->addItem(TR("Stream", appstreams::kBusNames[b]), b);
		c.bus->setCurrentIndex(std::max(0, c.bus->findData(cfg.bus)));
		row(TR("Outputs", "Sound"), c.bus);
		row(TR("Outputs", "When it starts"), c.start);

		c.mode = new QComboBox(frame);
		c.mode->setObjectName("srtMode");
		c.mode->addItem(TR("Outputs", "Caller — MyOBS calls the receiver"), "caller");
		c.mode->addItem(TR("Outputs", "Listener — MyOBS waits, the receiver calls in"), "listener");
		c.mode->addItem(TR("Outputs", "Bonding — over several internet connections at once (SRTLA)"), "bond");
		c.mode->setCurrentIndex(std::max(0, c.mode->findData(cfg.mode)));
		c.mode->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		c.mode->setMinimumContentsLength(14);
		row(TR("Outputs", "Mode"), c.mode);

		c.host = new QLineEdit(cfg.host, frame);
		c.host->setObjectName("srtHost");
		c.hostLabel = RowText(QString(), frame);
		g->addWidget(c.hostLabel, r, 0);
		g->addWidget(c.host, r, 1, 1, 2);
		r++;
		c.hostExample = Example(QString(), frame);
		example(c.hostExample);

		c.bondLabel = RowText(TR("Outputs", "Connections"), frame);
		c.bondLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
		g->addWidget(c.bondLabel, r, 0);
		c.bond = new appstreams::BondPicker(cfg.bondIps, frame);
		g->addWidget(c.bond, r, 1, 1, 2);
		r++;

		c.adaptiveLabel = RowText(TR("Outputs", "Bitrate"), frame);
		c.adaptiveLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
		g->addWidget(c.adaptiveLabel, r, 0);
		c.adaptive = new appstreams::AdaptivePicker(cfg.adaptive, cfg.abrMin, cfg.abrMax, frame);
		g->addWidget(c.adaptive, r, 1, 1, 2);
		r++;

		c.port = new QSpinBox(frame);
		c.port->setRange(1, 65535);
		c.port->setValue(cfg.port);
		row(TR("Outputs", "Port"), c.port);
		example(Example(TR("Properties", "Example: ") + TR("Outputs", "9000 — the receiver uses the same port"), frame));

		c.latency = new QSpinBox(frame);
		c.latency->setRange(20, 20000);
		c.latency->setSingleStep(10);
		c.latency->setSuffix(TR("Outputs", " ms"));
		c.latency->setValue(cfg.latency);
		c.latency->setToolTip(TR("Outputs", "About 3–4 × the round trip (RTT); the same on both sides"));
		row(TR("Outputs", "Latency"), c.latency);
		example(Example(TR("Properties", "Example: ") + TR("Properties", "200 (one building: 80–120, internet: 500–1000); the same on both sides"), frame));

		c.passphrase = new QLineEdit(cfg.passphrase, frame);
		c.passphrase->setEchoMode(QLineEdit::Password);
		c.passphrase->setPlaceholderText(TR("Properties", "for example: MyShowSecret2026"));
		row(TR("Outputs", "Passphrase (10–79 characters, empty — no encryption)"), c.passphrase);
		example(Example(TR("Properties", "Example: ") + TR("Outputs", "MyShowSecret2026 — the receiver has the same: &passphrase=MyShowSecret2026"), frame));
		c.keyLen = new QComboBox(frame);
		c.keyLen->addItem(TR("Outputs", "Automatic"), 0);
		c.keyLen->addItem("AES-128", 16);
		c.keyLen->addItem("AES-192", 24);
		c.keyLen->addItem("AES-256", 32);
		c.keyLen->setCurrentIndex(std::max(0, c.keyLen->findData(cfg.keyLen)));
		row(TR("Outputs", "Encryption key length"), c.keyLen);
		c.streamId = new QLineEdit(cfg.streamId, frame);
		c.streamId->setPlaceholderText(TR("Properties", "usually empty"));
		row(TR("Outputs", "Stream ID"), c.streamId);
		example(Example(TR("Properties", "Example: ") + TR("Outputs", "live/studio — for a server that sorts streams by id"), frame));

		/* the whole address for the receiver, with every sign, and how to type it there */
		c.address = new QLabel(frame);
		c.address->setObjectName("srtReceiverAddress");
		c.address->setWordWrap(true);
		c.address->setTextInteractionFlags(Qt::TextSelectableByMouse);
		g->addWidget(c.address, r, 0, 1, 3);
		r++;
		auto *copy = new QPushButton(TR("Outputs", "Copy the address for the receiver"), frame);
		copy->setObjectName("copyReceiverAddress");
		copy->setAutoDefault(false);
		copy->setToolTip(TR("Outputs", "With this computer's IP, the port, the latency, the passphrase and the stream id"));
		c.button = new QPushButton(TR("Outputs", "Start"), frame);
		c.button->setAutoDefault(false);
		auto *buttons = new QHBoxLayout();
		buttons->addWidget(copy);
		buttons->addStretch(1);
		buttons->addWidget(c.button);
		g->addLayout(buttons, r, 0, 1, 3);
		r++;
		g->addWidget(Example(TR("Outputs", "To this same computer: this output Caller, address 127.0.0.1, port 9000; the input «+ SRT» Listener, port 9000. vMix: Add Input → Stream → SRT (Listener, port). OBS: Media Source, srt://:9000?mode=listener. Larix Player / a decoder: the address above."),
				     frame),
			     r, 0, 1, 3);
		r++;
		c.state = new QLabel(frame);
		c.state->setWordWrap(true);
		g->addWidget(c.state, r, 0, 1, 3);

		const size_t index = srtList_.size();
		srtList_.push_back(c);
		auto update = [this, index]() { UpdateSrtCard(srtList_[index]); };
		connect(c.mode, &QComboBox::currentIndexChanged, this, update);
		connect(c.host, &QLineEdit::textChanged, this, update);
		connect(c.port, &QSpinBox::valueChanged, this, update);
		connect(c.latency, &QSpinBox::valueChanged, this, update);
		connect(c.passphrase, &QLineEdit::textChanged, this, update);
		connect(c.streamId, &QLineEdit::textChanged, this, update);
		UpdateSrtCard(srtList_[index]);
		connect(copy, &QPushButton::clicked, this, [this, index, copy]() {
			QGuiApplication::clipboard()->setText(SrtReceiverAddress(CardCfg(srtList_[index]), false, ThisComputerIp()));
			copy->setText(TR("Properties", "Copied ✓"));
			QTimer::singleShot(1500, copy, [copy]() { copy->setText(TR("Outputs", "Copy the address for the receiver")); });
		});
		connect(remove, &QPushButton::clicked, this, [this, index]() {
			SrtCard &card = srtList_[index];
			if (Srt())
				Srt()->Stop(card.id);
			if (card.frame)
				card.frame->deleteLater();
			card.frame = nullptr;
			SaveSrt(CurrentSrt());
		});
		connect(c.button, &QPushButton::clicked, this, [this, index]() {
			SrtCard &card = srtList_[index];
			if (!Srt())
				return;
			if (Srt()->IsOn(card.id)) {
				Srt()->Stop(card.id);
			} else {
				SaveSrt(CurrentSrt()); /* starts what is on the card */
				Srt()->StartCfg(CardCfg(card));
			}
			RefreshState();
		});
		srtCards_->addWidget(frame);
	}

	void UpdateSrtCard(SrtCard &c)
	{
		const bool listener = c.mode->currentData().toString() == "listener";
		const bool bond = c.mode->currentData().toString() == "bond";
		c.bond->setVisible(bond);
		c.bondLabel->setVisible(bond);
		c.adaptive->setVisible(!listener); /* adaptive bitrate: caller and bonding */
		c.adaptiveLabel->setVisible(!listener);
		c.adaptive->ModeChanged(c.mode->currentData().toString());
		if (bond) {
			c.hostLabel->setText(TR("Outputs", "Bonding server"));
			c.host->setPlaceholderText(TR("Outputs", "studio.example.com or the studio's IP"));
			c.hostExample->setText(TR("Properties", "Example: ") +
					       TR("Outputs", "the studio's MyOBS with «Bonding server» on its «+ SRT» input (port 5000), srtla_rec or a BELABOX cloud"));
			c.address->setText(TR("Outputs", "<b>The server puts the connections together</b> and hands the stream to its SRT listener; the passphrase and latency are the same there."));
			return;
		}
		c.hostLabel->setText(listener ? TR("Outputs", "Local address") : TR("Outputs", "Receiver address"));
		c.host->setPlaceholderText(listener ? TR("Properties", "empty — all network cards") : QString("192.168.1.50"));
		c.hostExample->setText(TR("Properties", "Example: ") +
				       (listener ? TR("Properties", "empty; or 192.168.1.10 — only this network card")
						 : TR("Outputs", "192.168.1.50 — the receiver's computer; 127.0.0.1 — this same computer")));
		const SrtCfg cfg = CardCfg(c);
		c.address->setText(QString("%1<br><span style='font-family: Consolas, monospace'>%2</span>")
					   .arg(listener ? TR("Outputs", "<b>The receiver calls this computer</b> (Caller):")
							 : TR("Outputs", "<b>The receiver waits</b> (Listener):"),
						SrtReceiverAddress(cfg, true, ThisComputerIp()).toHtmlEscaped()));
	}

	void RefreshState()
	{
		const std::vector<myobs::NdiOutputStatus> nst = Ndi() ? Ndi()->Status() : std::vector<myobs::NdiOutputStatus>();
		for (NdiCard &c : ndiList_) {
			if (!c.frame)
				continue;
			const myobs::NdiOutputStatus *s = nullptr;
			for (const myobs::NdiOutputStatus &x : nst)
				if (QString::fromStdString(x.id) == c.id)
					s = &x;
			QColor color("#8a8f97");
			QString text;
			if (s) {
				text = NdiStateText(*s, &color);
			} else {
				text = TR("Outputs", "stopped");
				const QString e = Ndi() ? Ndi()->LastError(c.id) : QString();
				if (!e.isEmpty()) {
					text += ": " + e;
					color = QColor("#e0312b");
				}
			}
			c.state->setText(QString("<span style='color:%1'>%2</span>").arg(color.name(), text.toHtmlEscaped()));
			c.button->setText(s ? TR("Outputs", "Stop") : TR("Outputs", "Start"));
		}
		const std::vector<myobs::StreamStatus> sst = Srt() ? Srt()->Status() : std::vector<myobs::StreamStatus>();
		for (SrtCard &c : srtList_) {
			if (!c.frame)
				continue;
			const myobs::StreamStatus *s = FindStream(sst, c.id);
			QColor color;
			QString text = SrtStateText(s, &color);
			if (!s) {
				const QString e = Srt() ? Srt()->LastError(c.id) : QString();
				const QString problem = SrtProblem(CardCfg(c));
				if (!problem.isEmpty() || !e.isEmpty()) {
					text += ": " + (problem.isEmpty() ? e : problem);
					color = QColor("#e0312b");
				}
			}
			c.state->setText(QString("<span style='color:%1'>%2</span>").arg(color.name(), text.toHtmlEscaped()) +
					 (s ? appstreams::AdaptiveHtml(*s) + appstreams::BondLinksHtml(*s) : QString()));
			c.button->setText(s ? TR("Outputs", "Stop") : TR("Outputs", "Start"));
		}
	}

	QWidget *ndiHost_ = nullptr, *srtHost_ = nullptr;
	QVBoxLayout *ndiCards_ = nullptr, *srtCards_ = nullptr;
	std::vector<NdiCard> ndiList_;
	std::vector<SrtCard> srtList_;
};

/* ---- network inputs («+ SRT», «+ URL») ---- */

inline bool IsNet(obs_source_t *src)
{
	return src && std::string(obs_source_get_unversioned_id(src)) == "myobs_net";
}

inline QJsonObject NetStats(obs_source_t *src)
{
	QJsonObject o;
	if (!IsNet(src))
		return o;
	calldata_t cd = {};
	if (proc_handler_call(obs_source_get_proc_handler(src), "get_net_stats", &cd)) {
		const char *j = calldata_string(&cd, "json");
		if (j)
			o = QJsonDocument::fromJson(QByteArray(j)).object();
	}
	calldata_free(&cd);
	return o;
}

inline bool Reconnect(obs_source_t *src)
{
	if (!IsNet(src))
		return false;
	calldata_t cd = {};
	proc_handler_call(obs_source_get_proc_handler(src), "reconnect", &cd);
	calldata_free(&cd);
	return true;
}

/* all numbers in one line (tile tooltip, «Аналитика») */
inline QString NetDetail(const QJsonObject &o)
{
	QStringList d;
	d << QString("%1 %2").arg(o["proto"].toString(), o["target"].toString());
	if (!o["peer"].toString().isEmpty())
		d << TR("Outputs", "from %1").arg(o["peer"].toString());
	d << TR("Outputs", "%1 kbps").arg(o["kbps"].toDouble(), 0, 'f', 0);
	if (o["proto"].toString() == "SRT")
		d << TR("Outputs", "RTT %1 ms, latency %2 ms, lost %3, recovered %4, dropped %5")
			     .arg(o["rtt_ms"].toDouble(), 0, 'f', 1)
			     .arg(o["latency_ms"].toInt())
			     .arg(o["lost"].toInt())
			     .arg(o["recovered"].toInt())
			     .arg(o["dropped"].toInt());
	if (!o["video"].toString().isEmpty())
		d << TR("Outputs", "%1 %2×%3, %4 fps, %5 decoding")
			     .arg(o["video"].toString().toUpper())
			     .arg(o["width"].toInt())
			     .arg(o["height"].toInt())
			     .arg(o["fps"].toDouble(), 0, 'f', 1)
			     .arg(o["hw"].toBool() ? (o["gpu"].toString().isEmpty() ? TR("Outputs", "GPU") : o["gpu"].toString()) : TR("Outputs", "CPU"));
	if (!o["audio"].toString().isEmpty())
		d << TR("Outputs", "sound %1").arg(o["audio"].toString().toUpper());
	if (o["reconnects"].toInt())
		d << TR("Outputs", "reconnects %1").arg(o["reconnects"].toInt());
	if (!o["error"].toString().isEmpty() && o["state"].toString() != "live")
		d << TR("Outputs", "last error: %1").arg(i18n::TrCore(o["error"].toString(), "Plugins"));
	QString text = d.join(", ");
	/* the bonding server: every connection of the sender, its rate */
	const QJsonObject b = o["bond"].toObject();
	if (!b.isEmpty()) {
		text += "\n" + TR("Outputs", "Bonding server (SRTLA) on UDP port %1").arg(b["port"].toInt());
		if (!b["error"].toString().isEmpty())
			text += ": " + TR("Outputs", "does not work — %1").arg(b["error"].toString());
		const QJsonArray links = b["links"].toArray();
		if (links.isEmpty() && b["error"].toString().isEmpty())
			text += ": " + TR("Outputs", "no sender connected");
		for (const QJsonValue &v : links) {
			const QJsonObject l = v.toObject();
			text += "\n  " + TR("Outputs", "%1 — %2 kbps%3")
						 .arg(l["addr"].toString())
						 .arg(l["kbps"].toDouble(), 0, 'f', 0)
						 .arg(l["idle_ms"].toInt() > 1500 ? TR("Outputs", ", silent %1 s").arg(l["idle_ms"].toInt() / 1000) : QString());
		}
	}
	return text;
}

/* the tile's state: «SRT 4.8 Мбит/с · пинг 12 мс», «ждём :9000», «переподключение» */
inline QString NetStatusText(obs_source_t *src, QString *tip, QColor *color)
{
	const QJsonObject o = NetStats(src);
	const QString state = o["state"].toString();
	if (tip)
		*tip = NetDetail(o);
	if (state == "live") {
		*color = o["since_data_s"].toDouble() > 1.0 ? QColor("#e0b31e") : QColor("#3ec46d");
		QString t = TR("Outputs", "%1 %2 Mbit/s").arg(o["proto"].toString()).arg(o["kbps"].toDouble() / 1000.0, 0, 'f', 1);
		if (o["proto"].toString() == "SRT")
			t += TR("Outputs", " · RTT %1 ms").arg(o["rtt_ms"].toDouble(), 0, 'f', 0);
		const int lost = o["dropped"].toInt();
		if (lost)
			t += TR("Outputs", " · lost %1").arg(lost);
		const QJsonObject b = o["bond"].toObject();
		if (!b.isEmpty() && !b["links"].toArray().isEmpty())
			t += TR("Outputs", " · connections: %1").arg(b["links"].toArray().size());
		return t;
	}
	*color = QColor("#e0b31e");
	if (state == "listening") {
		const QString target = o["target"].toString();
		const int colon = target.lastIndexOf(':');
		QString t = TR("Outputs", "waiting for the sender :%1").arg(colon >= 0 ? target.mid(colon + 1).section(' ', 0, 0) : QString());
		const QJsonObject b = o["bond"].toObject();
		if (!b.isEmpty())
			t += b["error"].toString().isEmpty() ? TR("Outputs", " · bonding :%1").arg(b["port"].toInt())
							     : TR("Outputs", " · bonding does not work");
		return t;
	}
	if (state == "reconnecting") {
		*color = QColor("#e07b1e");
		return TR("Outputs", "reconnecting (%1)").arg(o["reconnects"].toInt());
	}
	if (state == "starting")
		return TR("Outputs", "starting…");
	if (state == "off") {
		*color = QColor("#8a8f97");
		return TR("Outputs", "no address");
	}
	return TR("Outputs", "connecting…");
}

/* ---- commands (category «Выходы») ---- */

inline void RegisterCommands(std::function<obs_source_t *(const myobs::CommandArgs &, size_t)> findInput)
{
	using myobs::CommandArgs;
	myobs::CommandBus &bus = myobs::Commands();
	bus.Register("ndi/start", [](const CommandArgs &a) {
		if (!Ndi())
			return false;
		if (a.empty()) {
			bool ok = true;
			for (const NdiCfg &c : LoadNdi())
				ok = Ndi()->StartCfg(c) && ok;
			return ok;
		}
		return Ndi()->Start(QString::fromStdString(a[0].text));
	});
	bus.Register("ndi/stop", [](const CommandArgs &a) {
		if (!Ndi())
			return false;
		if (a.empty())
			Ndi()->StopAll();
		else
			Ndi()->Stop(QString::fromStdString(a[0].text));
		return true;
	});
	bus.Register("srt/start", [](const CommandArgs &a) { return StartSrt(a.empty() ? QString() : QString::fromStdString(a[0].text)); });
	bus.Register("srt/stop", [](const CommandArgs &a) { return StopSrt(a.empty() ? QString() : QString::fromStdString(a[0].text)); });
	bus.Register("input/reconnect", [findInput](const CommandArgs &a) { return Reconnect(findInput(a, 0)); });
}

/* at the start of MyOBS: the NDI and SRT outputs of «При запуске MyOBS» */
inline void Autostart()
{
	if (Ndi()) {
		const QStringList errors = Ndi()->StartAutostart();
		for (const QString &e : errors)
			blog(LOG_WARNING, "[MyOBS] NDI autostart: %s", e.toUtf8().constData());
	}
	if (Srt()) {
		const QStringList errors = Srt()->StartAutostart();
		for (const QString &e : errors)
			blog(LOG_WARNING, "[MyOBS] SRT autostart: %s", e.toUtf8().constData());
	}
	appstreams::StreamControl *st = Ctx().streams ? Ctx().streams() : nullptr;
	if (st)
		for (const appstreams::PlatformCfg &p : appstreams::LoadPlatforms())
			if (p.autostart)
				st->StartOne(p.id);
}

/* ---- «Запуск»: outputs that follow «● Эфир» / «● Запись» ---- */

inline myobs::projfmt::ShowEvents &ShowState()
{
	static myobs::projfmt::ShowEvents e;
	return e;
}

/* «● Эфир» (the stream platforms) or «● Запись» went on / off (polled by the window, InputsPanel::CheckGlobalEvents):
 * the outputs of those modes start / stop with it. An output that cannot start never stops the stream or the
 * recording: its error stays on its card, in the warning line and in «Аналитика» (FollowProblems). */
inline void FollowShow(bool live, bool recording)
{
	using myobs::projfmt::StartAction;
	for (myobs::projfmt::ShowEvent ev : ShowState().Update(live, recording)) {
		if (Ndi())
			for (const NdiCfg &c : LoadNdi()) {
				const int a = StartAction(c.start, ev);
				QString e;
				if (a > 0 && !Ndi()->StartCfg(c, &e))
					blog(LOG_WARNING, "[MyOBS] NDI output «%s» did not start with %s: %s", c.name.toUtf8().constData(),
					     c.start == myobs::projfmt::StartMode::WithLive ? "Live" : "Record", e.toUtf8().constData());
				else if (a > 0)
					blog(LOG_INFO, "[MyOBS] NDI output «%s» started with %s", c.name.toUtf8().constData(),
					     c.start == myobs::projfmt::StartMode::WithLive ? "Live" : "Record");
				else if (a < 0 && Ndi()->IsOn(c.id)) {
					Ndi()->Stop(c.id);
					blog(LOG_INFO, "[MyOBS] NDI output «%s» stopped with %s", c.name.toUtf8().constData(),
					     c.start == myobs::projfmt::StartMode::WithLive ? "Live" : "Record");
				}
			}
		if (Srt())
			for (const SrtCfg &c : AllSrt()) {
				const int a = StartAction(c.start, ev);
				QString e;
				if (a > 0 && !Srt()->StartCfg(c, &e))
					blog(LOG_WARNING, "[MyOBS] SRT output «%s» did not start with %s: %s", c.name.toUtf8().constData(),
					     c.start == myobs::projfmt::StartMode::WithLive ? "Live" : "Record", e.toUtf8().constData());
				else if (a > 0)
					blog(LOG_INFO, "[MyOBS] SRT output «%s» started with %s", c.name.toUtf8().constData(),
					     c.start == myobs::projfmt::StartMode::WithLive ? "Live" : "Record");
				else if (a < 0 && Srt()->IsOn(c.id)) {
					Srt()->Stop(c.id);
					blog(LOG_INFO, "[MyOBS] SRT output «%s» stopped with %s", c.name.toUtf8().constData(),
					     c.start == myobs::projfmt::StartMode::WithLive ? "Live" : "Record");
				}
			}
	}
}

/* outputs that should run now with «● Эфир» / «● Запись» and do not: «NDI «MyOBS Program»: <why>» */
inline QStringList FollowProblems(bool live, bool recording)
{
	using myobs::projfmt::StartMode;
	QStringList out;
	auto due = [&](StartMode m) { return (m == StartMode::WithLive && live) || (m == StartMode::WithRecord && recording); };
	if (Ndi())
		for (const NdiCfg &c : LoadNdi())
			if (due(c.start) && !Ndi()->IsOn(c.id)) {
				const QString e = Ndi()->LastError(c.id);
				out << TR("Outputs", "NDI «%1» did not start").arg(c.name) + (e.isEmpty() ? QString() : ": " + e);
			}
	if (Srt())
		for (const SrtCfg &c : AllSrt())
			if (due(c.start) && !Srt()->IsOn(c.id)) {
				const QString e = Srt()->LastError(c.id);
				out << TR("Outputs", "SRT «%1» did not start").arg(c.name) + (e.isEmpty() ? QString() : ": " + e);
			}
	return out;
}

/* the outputs running now (Settings: what a restart interrupts) */
inline QStringList RunningNames()
{
	QStringList out;
	if (Ndi())
		for (const NdiCfg &c : LoadNdi())
			if (Ndi()->IsOn(c.id))
				out << TR("Outputs", "NDI «%1»").arg(c.name);
	if (Srt())
		for (const SrtCfg &c : AllSrt())
			if (Srt()->IsOn(c.id))
				out << TR("Outputs", "SRT «%1»").arg(c.name);
	return out;
}

} // namespace outputsui
