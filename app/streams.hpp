/* Streaming in the program: platforms (YouTube, Telegram, Instagram, TikTok, Facebook, VK, Twitch,
 * own server), their settings page («Настройки» → «Стрим»), the «● Эфир» button (all switched-on
 * platforms start / stop) and the «Стрим» window with the state of every platform.
 *
 * Stream keys are kept on this computer only (QSettings «streamKeys/<id>»), never in the project
 * file or the repository; in the window they are hidden until «Показать» is pressed. */
#pragma once
#include <deque>

#include "i18n.hpp"

#include <obs.h>

#include "appconfig.hpp"
#include "encoders.hpp"
#include "recorder.hpp"
#include "rtmpsink.hpp"
#include "streamer.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QRadioButton>
#include <QMessageBox>
#include <QPointer>
#include <QPainter>
#include <QPushButton>
#include <QStyle>
#include <QStyleOptionButton>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace appstreams {

/* ---- platforms ---- */

struct Preset {
	const char *id;
	const char *name;
	const char *server;      // filled in when the preset is chosen (empty: the platform gives it)
	const char *placeholder; // what the address looks like
	const char *hint;        // where to take the address and the key
};

/* Bonding (SRTLA): the internet connections of this computer to send over, a box each. None ticked = every
 * connection that reaches the internet (and those that appear later, a phone plugged in mid-show). */
class BondPicker : public QWidget {
public:
	BondPicker(const QStringList &checked, QWidget *parent) : QWidget(parent), checked_(checked)
	{
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		list_ = new QVBoxLayout;
		v->addLayout(list_);
		auto *row = new QHBoxLayout;
		auto *refresh = new QPushButton(TR("Stream", "Refresh the list"), this);
		refresh->setAutoDefault(false);
		row->addWidget(refresh);
		row->addStretch(1);
		v->addLayout(row);
		auto *note = new QLabel(TR("Stream", "Each connection needs its own way to the internet: a USB modem, a phone over USB, Wi-Fi, cable. None ticked — all connections with internet, also those that appear during the show."), this);
		note->setWordWrap(true);
		note->setStyleSheet("color:#8a8f97");
		v->addWidget(note);
		connect(refresh, &QPushButton::clicked, this, [this]() {
			checked_ = Ips();
			Fill();
		});
		Fill();
	}

	QStringList Ips() const
	{
		QStringList out;
		for (QCheckBox *b : boxes_)
			if (b->isChecked())
				out << b->property("ip").toString();
		return out;
	}

private:
	void Fill()
	{
		for (QCheckBox *b : boxes_)
			b->deleteLater();
		boxes_.clear();
		QStringList seen;
		for (const myobs::NetInterface &i : myobs::NetInterfaces()) {
			const QString ip = QString::fromStdString(i.ipv4);
			const QString name = QString::fromStdString(i.name);
			auto *b = new QCheckBox(i.internet ? QString("%1 — %2").arg(name, ip) : TR("Stream", "%1 — %2 (no internet)").arg(name, ip), this);
			b->setProperty("ip", ip);
			b->setChecked(checked_.contains(ip));
			list_->addWidget(b);
			boxes_.push_back(b);
			seen << ip;
		}
		for (const QString &ip : checked_) /* ticked before, not here now (a modem unplugged): kept */
			if (!seen.contains(ip)) {
				auto *b = new QCheckBox(TR("Stream", "%1 (not connected now)").arg(ip), this);
				b->setProperty("ip", ip);
				b->setChecked(true);
				list_->addWidget(b);
				boxes_.push_back(b);
			}
		if (boxes_.empty()) {
			auto *b = new QCheckBox(TR("Stream", "no network connections found"), this);
			b->setEnabled(false);
			list_->addWidget(b);
			boxes_.push_back(b);
		}
	}

	QStringList checked_;
	QVBoxLayout *list_ = nullptr;
	std::vector<QCheckBox *> boxes_;
};

/* «Adjust the bitrate to the connections» (SRT caller, bonding): on / off, the lowest and the highest video bitrate
 * (0 = automatic: the highest = the stream's bitrate, the lowest = a sixth of it). Wraps on narrow windows. */
class AdaptivePicker : public QWidget {
public:
	AdaptivePicker(bool on, int minKbps, int maxKbps, QWidget *parent) : QWidget(parent)
	{
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		box_ = new QCheckBox(TR("Stream", "Adjust the bitrate to the connections"), this);
		box_->setObjectName("adaptiveBitrate");
		box_->setChecked(on);
		box_->setToolTip(TR("Stream", "When the connections carry less (a modem loses signal), the video bitrate goes down at once and comes back up slowly when they can carry more — the picture does not break up"));
		v->addWidget(box_);
		auto *row = new QHBoxLayout;
		auto spin = [this](int value) {
			auto *s = new QSpinBox(this);
			s->setRange(0, 50000);
			s->setSingleStep(100);
			s->setSuffix(TR("Stream", " kbit/s"));
			s->setSpecialValueText(TR("Stream", "automatic"));
			s->setValue(value);
			s->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
			return s;
		};
		auto *fromLabel = new QLabel(TR("Stream", "from"), this);
		min_ = spin(minKbps);
		min_->setObjectName("adaptiveMin");
		min_->setToolTip(TR("Stream", "The lowest video bitrate; automatic — a sixth of the highest, at least 300"));
		auto *toLabel = new QLabel(TR("Stream", "to"), this);
		max_ = spin(maxKbps);
		max_->setObjectName("adaptiveMax");
		max_->setToolTip(TR("Stream", "The highest video bitrate; automatic — the bitrate of «Stream» settings"));
		row->addWidget(fromLabel);
		row->addWidget(min_, 1);
		row->addWidget(toLabel);
		row->addWidget(max_, 1);
		v->addLayout(row);
		auto *note = new QLabel(TR("Stream", "The stream gets an encoder of its own with a constant bitrate (CBR)."), this);
		note->setWordWrap(true);
		note->setStyleSheet("color:#8a8f97");
		v->addWidget(note);
		auto enable = [this, fromLabel, toLabel]() {
			for (QWidget *w : std::initializer_list<QWidget *>{min_, max_, fromLabel, toLabel})
				w->setEnabled(box_->isChecked());
		};
		enable();
		connect(box_, &QCheckBox::toggled, this, enable);
		connect(box_, &QCheckBox::clicked, this, [this]() { touched_ = true; });
	}
	bool On() const { return box_->isChecked(); }
	int Min() const { return min_->value(); }
	int Max() const { return max_->value(); }
	/* the mode is shown / changed: switching to bonding switches it on unless the operator decided already (the
	 * first call only remembers the mode: a saved choice stays) */
	void ModeChanged(const QString &mode)
	{
		if (!mode_.isNull() && mode != mode_ && !touched_ && mode == "bond")
			box_->setChecked(true);
		mode_ = mode;
	}

private:
	QCheckBox *box_ = nullptr;
	QSpinBox *min_ = nullptr, *max_ = nullptr;
	bool touched_ = false;
	QString mode_;
};

/* the adaptive bitrate of a running SRT stream: «bitrate now 3200 kbit/s (600…6000) ↓», or why it is off */
inline QString AdaptiveHtml(const myobs::StreamStatus &s)
{
	if (s.adaptive && s.targetKbps) {
		const QString arrow = s.adaptiveTrend < 0 ? QString(" <span style='color:#e07b1e'>↓</span>")
							  : s.adaptiveTrend > 0 ? QString(" <span style='color:#3ec46d'>↑</span>") : QString();
		return "<br>" + TR("Stream", "bitrate now %1 kbit/s (%2…%3)").arg(s.targetKbps).arg(s.minKbps).arg(s.maxKbps) + arrow;
	}
	if (!s.adaptiveOff.empty())
		return "<br><span style='color:#8a8f97'>" + i18n::TrCore(s.adaptiveOff).toHtmlEscaped() + "</span>";
	return QString();
}

/* the packets a connection lost over the last ~10 s, in % of the packets sent over it (SRT: 1316 bytes of
 * payload each); -1 until there are two readings */
inline double LostPercent(const std::string &link, uint64_t lost, double kbps)
{
	struct Reading {
		qint64 ms;
		uint64_t lost;
		double kbps;
	};
	static std::map<std::string, std::deque<Reading>> history;
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	std::deque<Reading> &h = history[link];
	if (!h.empty() && lost < h.back().lost)
		h.clear(); /* a new start */
	if (h.empty() || now - h.back().ms >= 500)
		h.push_back({now, lost, kbps});
	while (h.size() > 2 && now - h.front().ms > 10000)
		h.pop_front();
	if (h.size() < 2)
		return -1.0;
	const double sec = (h.back().ms - h.front().ms) / 1000.0;
	double avgKbps = 0;
	for (const Reading &r : h)
		avgKbps += r.kbps;
	avgKbps /= (double)h.size();
	const double sent = std::max(1.0, avgKbps * 1000.0 / 8.0 / 1316.0 * sec);
	return std::min(100.0, (double)(h.back().lost - h.front().lost) / sent * 100.0);
}

/* the connections of a bonded output, a line each: «● Wi-Fi 3.2 Mbit/s · 45 ms · lost 0.4%» */
inline QString BondLinksHtml(const myobs::StreamStatus &s)
{
	if (s.links.empty())
		return QString();
	QString h;
	for (const myobs::BondLinkStatus &l : s.links) {
		const QString name = QString::fromStdString(l.name.empty() ? l.ip : l.name).toHtmlEscaped();
		QString line;
		if (!l.error.empty())
			line = QString("<span style='color:#e0312b'>● %1 — %2</span>").arg(name, TR("Stream", "not connected"));
		else if (!l.up)
			line = QString("<span style='color:#e0b31e'>● %1 — %2</span>").arg(name, TR("Stream", "no answer from the server"));
		else if (l.stalled)
			line = QString("<span style='color:#e0b31e'>● %1 — %2</span>")
				       .arg(name, TR("Stream", "went silent: the picture goes over the other connections"));
		else {
			line = QString("<span style='color:#3ec46d'>●</span> %1 — %2").arg(name, TR("Stream", "%1 Mbit/s").arg(l.kbps / 1000.0, 0, 'f', 1));
			if (l.rttMs >= 0)
				line += TR("Stream", " · %1 ms").arg(l.rttMs);
			/* lost: of the last ~10 s, in % of what went over it (a count from the start says nothing now) */
			const double pct = LostPercent(name.toStdString(), l.lost, l.kbps);
			if (pct >= 0.05)
				line += TR("Stream", " · lost %1%").arg(pct, 0, 'f', pct < 10 ? 1 : 0);
			if (l.stalls)
				line += TR("Stream", " · went silent %1×").arg(l.stalls);
		}
		h += "<br>" + line;
	}
	return h;
}

inline const std::vector<Preset> &Presets()
{
	static const std::vector<Preset> list = {
		{"youtube", "YouTube", "rtmps://a.rtmps.youtube.com:443/live2", "rtmps://a.rtmps.youtube.com:443/live2",
		 QT_TRANSLATE_NOOP("Stream", "YouTube Studio → «Create» → «Go live» → «Stream key». The RTMPS address is already filled in.")},
		{"telegram", "Telegram", "", "rtmps://dc4-1.rtmp.t.me/s/",
		 QT_TRANSLATE_NOOP("Stream", "Telegram: channel or group → «Live stream» → «Start with…» → «Server URL» and «Stream key».")},
		{"instagram", "Instagram", "", "rtmps://edgetee-upload-….fbcdn.net:443/rtmp/",
		 QT_TRANSLATE_NOOP("Stream", "Instagram on a computer: «Create» → «Live» → «Stream URL» and «Stream key» (the key works for one broadcast).")},
		{"tiktok", "TikTok", "", "rtmp://push-rtmp-….tiktokcdn.com/…",
		 QT_TRANSLATE_NOOP("Stream", "TikTok LIVE Center / LIVE Studio: «Server URL» and «Stream Key» (not every account has a key).")},
		{"facebook", "Facebook", "rtmps://live-api-s.facebook.com:443/rtmp/", "rtmps://live-api-s.facebook.com:443/rtmp/",
		 QT_TRANSLATE_NOOP("Stream", "Facebook: «Live video» (Live Producer) → «Streaming software» → «Stream key».")},
		{"vk", QT_TRANSLATE_NOOP("Stream", "VK Video"), "", QT_TRANSLATE_NOOP("Stream", "rtmp://… (from the VK stream settings)"),
		 QT_TRANSLATE_NOOP("Stream", "VK Video → «Create a stream» → «Streaming software»: URL and key.")},
		{"twitch", "Twitch", "rtmp://live.twitch.tv/app", "rtmp://live.twitch.tv/app",
		 QT_TRANSLATE_NOOP("Stream", "Twitch: «Creator Dashboard» → «Settings» → «Stream» → «Primary Stream key».")},
		{"srt", QT_TRANSLATE_NOOP("Stream", "SRT (own server)"), "", "",
		 QT_TRANSLATE_NOOP("Stream", "SRT to your own server, a receiver or another studio (vMix, OBS, an SRT gateway, a decoder). Caller: MyOBS calls the address. Listener: MyOBS waits on the port and the receiver calls srt://<this computer's IP>:<port>. Latency about 3–4 × RTT; the passphrase (10–79 characters) and the stream id must match the receiver's.")},
		{"custom", QT_TRANSLATE_NOOP("Stream", "Custom server"), "", QT_TRANSLATE_NOOP("Stream", "rtmp://… or rtmps://…"),
		 QT_TRANSLATE_NOOP("Stream", "RTMP / RTMPS: address and key. SRT outputs are in Settings → «NDI / SRT outputs».")},
	};
	return list;
}

inline const Preset &FindPreset(const QString &id)
{
	for (const Preset &p : Presets())
		if (id == p.id)
			return p;
	return Presets().back();
}

inline const char *const kBusNames[3] = {QT_TRANSLATE_NOOP("Stream", "Master stream"), QT_TRANSLATE_NOOP("Stream", "Bus A"), QT_TRANSLATE_NOOP("Stream", "Bus B")};

struct PlatformCfg {
	QString id;     // stable id: the key is stored under it
	QString preset; // Presets() id
	QString name;
	QString server;
	QString key;    // from «streamKeys/<id>», not from the platform list
	bool enabled = true; // part of «● Эфир»
	int bus = 0;
	/* SRT (own server): the key field holds the passphrase */
	QString srtMode = "caller"; // caller | listener
	QString srtHost;            // caller: the receiver / server; listener: local address (empty = all)
	int srtPort = 9000;
	int srtLatency = 200;       // ms
	int srtKeyLen = 0;          // 0 = automatic, 16 / 24 / 32
	QString srtStreamId;
	QStringList srtBondIps;     // bond: the connections (IPv4) to send over; empty = every one with internet
	bool srtAdaptive = false;   // caller / bond: the bitrate follows the connections (on by default for bonding)
	int srtAbrMin = 0, srtAbrMax = 0; // its bounds, kbit/s; 0 = automatic
	bool autostart = false;     // starts with the program («NDI / SRT выходы»)

	bool IsSrt() const { return preset == "srt"; }
};

/* the address of an «SRT (own server)» platform: mode, latency (µs, as the SRT output reads it), key length */
inline QString SrtUrl(const PlatformCfg &p)
{
	if (p.srtMode == "bond") { /* SRT over several internet connections to an SRTLA server (streamer.hpp) */
		QString host = p.srtHost.trimmed();
		if (host.contains(':') && !host.startsWith('['))
			host = "[" + host + "]";
		QString url = QString("srtla://%1:%2?latency=%3&timeout=5000000").arg(host).arg(p.srtPort).arg(qint64(p.srtLatency) * 1000);
		if (p.srtKeyLen == 16 || p.srtKeyLen == 24 || p.srtKeyLen == 32)
			url += QString("&pbkeylen=%1").arg(p.srtKeyLen);
		return url;
	}
	const bool listener = p.srtMode == "listener";
	QString host = p.srtHost.trimmed();
	if (listener && host.isEmpty())
		host = "0.0.0.0";
	if (host.contains(':') && !host.startsWith('['))
		host = "[" + host + "]"; /* IPv6 */
	/* timeout: a connect or send that hangs (receiver gone, wrong passphrase) gives up after 5 s and the
	 * platform connects again, instead of waiting for ever */
	QString url = QString("srt://%1:%2?mode=%3&latency=%4&timeout=5000000")
			      .arg(host)
			      .arg(p.srtPort)
			      .arg(listener ? "listener" : "caller")
			      .arg(qint64(p.srtLatency) * 1000);
	if (p.srtKeyLen == 16 || p.srtKeyLen == 24 || p.srtKeyLen == 32)
		url += QString("&pbkeylen=%1").arg(p.srtKeyLen);
	return url;
}

/* what the «Стрим» window shows under the name */
inline QString AddressText(const PlatformCfg &p)
{
	if (p.IsSrt() && p.srtMode == "bond")
		return QString("SRTLA %1:%2").arg(p.srtHost).arg(p.srtPort);
	if (p.IsSrt())
		return p.srtMode == "listener" ? QString("SRT listener :%1").arg(p.srtPort) : QString("SRT %1:%2").arg(p.srtHost).arg(p.srtPort);
	return QUrl(p.server).host();
}

inline std::vector<PlatformCfg> LoadPlatforms()
{
	QSettings s;
	std::vector<PlatformCfg> out;
	const QJsonArray arr = QJsonDocument::fromJson(s.value("stream/platforms").toByteArray()).array();
	for (const QJsonValue &v : arr) {
		const QJsonObject o = v.toObject();
		PlatformCfg p;
		p.id = o["id"].toString();
		if (p.id.isEmpty())
			continue;
		p.preset = o["preset"].toString("custom");
		p.name = o["name"].toString(TR("Stream", FindPreset(p.preset).name));
		p.server = o["server"].toString();
		p.enabled = o["enabled"].toBool(true);
		p.bus = std::clamp(o["bus"].toInt(0), 0, 2);
		p.key = s.value("streamKeys/" + p.id).toString();
		const QJsonObject srt = o["srt"].toObject();
		p.srtMode = srt["mode"].toString("caller");
		if (p.srtMode != "listener" && p.srtMode != "bond")
			p.srtMode = "caller";
		for (const QJsonValue &ip : srt["bond_ips"].toArray())
			p.srtBondIps << ip.toString();
		p.srtHost = srt["host"].toString();
		p.srtPort = std::clamp(srt["port"].toInt(9000), 1, 65535);
		p.srtLatency = std::clamp(srt["latency"].toInt(200), 20, 8000);
		p.srtKeyLen = srt["keylen"].toInt(0);
		p.srtStreamId = srt["streamid"].toString();
		p.srtAdaptive = srt["adaptive"].toBool(p.srtMode == "bond");
		p.srtAbrMin = std::clamp(srt["abr_min"].toInt(0), 0, 50000);
		p.srtAbrMax = std::clamp(srt["abr_max"].toInt(0), 0, 50000);
		p.autostart = o["autostart"].toBool(false);
		out.push_back(p);
	}
	return out;
}

inline void SavePlatforms(const std::vector<PlatformCfg> &list)
{
	QSettings s;
	QJsonArray arr;
	QStringList ids;
	for (const PlatformCfg &p : list) {
		QJsonObject o;
		o["id"] = p.id;
		o["preset"] = p.preset;
		o["name"] = p.name;
		o["server"] = p.server;
		o["enabled"] = p.enabled;
		o["bus"] = p.bus;
		if (p.IsSrt()) {
			QJsonObject srt;
			srt["mode"] = p.srtMode;
			srt["host"] = p.srtHost;
			srt["port"] = p.srtPort;
			srt["latency"] = p.srtLatency;
			srt["keylen"] = p.srtKeyLen;
			srt["streamid"] = p.srtStreamId;
			if (!p.srtBondIps.isEmpty())
				srt["bond_ips"] = QJsonArray::fromStringList(p.srtBondIps);
			srt["adaptive"] = p.srtAdaptive;
			srt["abr_min"] = p.srtAbrMin;
			srt["abr_max"] = p.srtAbrMax;
			o["srt"] = srt;
		}
		if (p.autostart)
			o["autostart"] = true;
		arr.append(o);
		s.setValue("streamKeys/" + p.id, p.key);
		ids << p.id;
	}
	s.setValue("stream/platforms", QJsonDocument(arr).toJson(QJsonDocument::Compact));
	/* keys of removed platforms go away too */
	s.beginGroup("streamKeys");
	for (const QString &k : s.childKeys())
		if (!ids.contains(k))
			s.remove(k);
	s.endGroup();
}

inline QString NewPlatformId()
{
	return QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
}

inline myobs::StreamTarget Target(const PlatformCfg &p)
{
	myobs::StreamTarget t;
	t.id = p.id.toStdString();
	t.name = (p.name.isEmpty() ? TR("Stream", FindPreset(p.preset).name) : p.name).toStdString();
	t.server = p.server.trimmed().toStdString();
	t.key = p.key.trimmed().toStdString();
	t.audioBus = (uint32_t)p.bus;
	if (p.IsSrt()) { /* the stream id as the key, the passphrase in its own field */
		t.server = SrtUrl(p).toStdString();
		t.key = p.srtStreamId.trimmed().toStdString();
		t.passphrase = p.key.trimmed().toStdString();
		if (p.srtMode == "bond")
			for (const QString &ip : p.srtBondIps)
				t.bondIps.push_back(ip.toStdString());
		t.adaptive = p.srtAdaptive && p.srtMode != "listener";
		t.minKbps = (uint32_t)std::max(0, p.srtAbrMin);
		t.maxKbps = (uint32_t)std::max(0, p.srtAbrMax);
	}
	return t;
}

/* ---- encoder settings of the stream ---- */

inline double ProjectFps()
{
	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi) && ovi.fps_den)
		return (double)ovi.fps_num / ovi.fps_den;
	return appcfg::LoadVideo().Fps();
}

inline myobs::StreamSettings LoadStreamSettings()
{
	QSettings s;
	myobs::StreamSettings ss;
	if (s.value("stream/useRecordEncoder", false).toBool()) {
		/* exactly the recording's video settings: one encoder for both */
		const myobs::RecordSettings rs = appcfg::LoadRecord();
		ss.video.encoder = rs.videoEncoder;
		ss.video.preferNvenc = rs.preferNvenc;
		ss.video.rateControl = rs.rateControl;
		ss.video.kbps = rs.videoKbps;
		ss.video.quality = rs.quality;
		ss.video.preset = rs.preset;
		ss.video.keyintFrames = rs.keyframeEvery;
	} else {
		ss.video.encoder = s.value("stream/encoder", "").toString().toStdString();
		ss.video.rateControl = s.value("stream/rateControl", "CBR").toString().toStdString();
		ss.video.kbps = std::max(300u, s.value("stream/videoKbps", 6000).toUInt());
		ss.video.quality = s.value("stream/quality", 23).toUInt();
		ss.video.preset = s.value("stream/preset", "").toString().toStdString();
		const double sec = std::max(1, s.value("stream/keyintSec", 2).toInt());
		ss.video.keyintFrames = (uint32_t)std::max(1.0, sec * ProjectFps() + 0.5);
	}
	ss.audioKbps = s.value("stream/audioKbps", 160).toUInt();
	return ss;
}

/* ---- «Настройки» → «Стрим» ---- */

/* the way of going live, for the whole program: false directly from MyOBS, true through the bonding server;
 * the «● Эфир» button and the «Стрим» tab share it (QSettings «live/mode») */
inline bool &LiveBondFlag()
{
	static bool b = QSettings().value("live/mode").toString() == "bond";
	return b;
}
inline void SetLiveBondFlag(bool on)
{
	LiveBondFlag() = on;
	QSettings().setValue("live/mode", on ? "bond" : "direct");
}
/* something is on air (either way): the way cannot change now (set by StreamControl) */
inline std::function<bool()> &LiveBusy()
{
	static std::function<bool()> f;
	return f;
}

class StreamSettingsPage : public QWidget {
public:
	explicit StreamSettingsPage(QWidget *parent) : QWidget(parent)
	{
		QSettings s;
		auto *v = new QVBoxLayout(this);

		/* how «● Эфир» goes live: the same platforms below either way */
		v->addWidget(new QLabel(TR("Stream", "<b>How «● Live» goes live</b>"), this));
		auto *direct = new QRadioButton(TR("Stream", "Directly: MyOBS sends to each platform below"), this);
		auto *bonded = new QRadioButton(TR("Stream", "Through the bonding server: MyOBS sends once to your server over all connections, the server sends to each platform below (Settings → Bonding)"), this);
		direct->setObjectName("liveModeDirect");
		bonded->setObjectName("liveModeBond");
		(LiveBondFlag() ? bonded : direct)->setChecked(true);
		const bool busy = LiveBusy() && LiveBusy()();
		direct->setEnabled(!busy);
		bonded->setEnabled(!busy);
		v->addWidget(direct);
		v->addWidget(bonded);
		if (busy) {
			auto *n = new QLabel(TR("Stream", "On air now: the way changes after «● Live» is stopped."), this);
			n->setWordWrap(true);
			n->setObjectName("settingsNote");
			v->addWidget(n);
		}
		connect(bonded, &QRadioButton::toggled, this, [](bool on) {
			if (!(LiveBusy() && LiveBusy()()))
				SetLiveBondFlag(on);
		});
		v->addSpacing(8);

		auto *encTitle = new QLabel(TR("Stream", "<b>Live encoder</b>"), this);
		v->addWidget(encTitle);
		auto *f = new QFormLayout();
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		v->addLayout(f);

		useRecord_ = new QCheckBox(TR("Stream", "The same encoder as the recording (one encoder for the recording and all platforms)"), this);
		useRecord_->setChecked(s.value("stream/useRecordEncoder", false).toBool());
		f->addRow(useRecord_);

		encoder_ = new QComboBox(this);
		Narrow(encoder_);
		std::map<std::string, bool> registered;
		const char *type = nullptr;
		for (size_t i = 0; obs_enum_encoder_types(i, &type); i++)
			if (type && obs_get_encoder_type(type) == OBS_ENCODER_VIDEO &&
			    !(obs_get_encoder_caps(type) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL)))
				registered[type] = true;
		autoEncoder_ = registered.count("obs_nvenc_h264_tex") ? "obs_nvenc_h264_tex" : "obs_x264";
		encoder_->addItem(registered.count("obs_nvenc_h264_tex") ? TR("Stream", "Automatic (NVIDIA NVENC H.264)")
									  : TR("Stream", "Automatic (x264 H.264)"),
				  "");
		size_t count = 0;
		const myobs::EncoderInfo *known = myobs::KnownEncoders(count);
		for (size_t i = 0; i < count; i++)
			if (registered.count(known[i].id))
				encoder_->addItem(i18n::TrCore(std::string(known[i].name)), QString::fromUtf8(known[i].id));
		encoder_->setCurrentIndex(std::max(0, encoder_->findData(s.value("stream/encoder", "").toString())));
		f->addRow(TR("Stream", "Video encoder"), encoder_);

		rate_ = new QComboBox(this);
		Narrow(rate_);
		rate_->addItem(TR("Stream", "CBR — constant bitrate (for live)"), "CBR");
		rate_->addItem(TR("Stream", "VBR — variable bitrate"), "VBR");
		rate_->setCurrentIndex(std::max(0, rate_->findData(s.value("stream/rateControl", "CBR").toString())));
		f->addRow(TR("Stream", "Rate control"), rate_);

		kbps_ = new QSpinBox(this);
		kbps_->setRange(300, 60000);
		kbps_->setSingleStep(500);
		kbps_->setSuffix(TR("Stream", " kbps"));
		kbps_->setValue(s.value("stream/videoKbps", 6000).toInt());
		f->addRow(TR("Stream", "Video bitrate"), kbps_);

		keyint_ = new QSpinBox(this);
		keyint_->setRange(1, 10);
		keyint_->setSuffix(TR("Stream", " s"));
		keyint_->setValue(s.value("stream/keyintSec", 2).toInt());
		f->addRow(TR("Stream", "Keyframe every"), keyint_);

		preset_ = new QComboBox(this);
		Narrow(preset_);
		savedPreset_ = s.value("stream/preset", "").toString();
		f->addRow(TR("Stream", "Encoder preset"), preset_);

		audioKbps_ = new QComboBox(this);
		for (int k : {96, 128, 160, 192, 256, 320})
			audioKbps_->addItem(TR("Stream", "%1 kbps").arg(k), k);
		audioKbps_->setCurrentIndex(std::max(0, audioKbps_->findData(s.value("stream/audioKbps", 160).toInt())));
		f->addRow(TR("Stream", "AAC audio"), audioKbps_);

		shareNote_ = NoteLabel("", this);
		f->addRow(shareNote_);
		f->addRow(NoteLabel(TR("Stream", "For YouTube, Twitch, Facebook: CBR, keyframe 2 s. If the settings match the recording, one encoder serves the recording and the stream (less load). The settings apply from the next start of a platform."),
				    this));

		connect(useRecord_, &QCheckBox::toggled, this, [this]() { UpdateFields(); });
		connect(encoder_, &QComboBox::currentIndexChanged, this, [this]() { UpdateFields(); });
		connect(rate_, &QComboBox::currentIndexChanged, this, [this]() { UpdateFields(); });
		connect(kbps_, &QSpinBox::valueChanged, this, [this]() { UpdateFields(); });
		connect(keyint_, &QSpinBox::valueChanged, this, [this]() { UpdateFields(); });
		connect(preset_, &QComboBox::currentIndexChanged, this, [this]() { UpdateFields(); });

		auto *line = new QFrame(this);
		line->setFrameShape(QFrame::HLine);
		line->setStyleSheet("color: #33373e;");
		v->addWidget(line);
		v->addWidget(new QLabel(TR("Stream", "<b>Platforms</b>"), this));
		v->addWidget(NoteLabel(TR("Stream", "Platforms marked «Go live» start with the «● Live» button; each can also be started on its own in the «Stream» window. Keys are stored only on this computer."),
				       this));
		cardsHost_ = new QWidget(this);
		cards_ = new QVBoxLayout(cardsHost_);
		cards_->setContentsMargins(0, 0, 0, 0);
		cards_->setSpacing(8);
		v->addWidget(cardsHost_);

		auto *addRow = new QHBoxLayout();
		auto *add = new QPushButton(TR("Stream", "+ Add a platform"), this);
		add->setAutoDefault(false);
		auto *menu = new QMenu(add);
		for (const Preset &p : Presets()) {
			if (std::string(p.id) == "srt")
				continue; /* SRT outputs: «NDI / SRT выходы» (each with its own picture) */
			const QString id = p.id;
			menu->addAction(TR("Stream", p.name), this, [this, id]() {
				PlatformCfg c;
				c.id = NewPlatformId();
				c.preset = id;
				c.name = FindPreset(id).name;
				c.server = FindPreset(id).server;
				AddCard(c);
			});
		}
		add->setMenu(menu);
		addRow->addWidget(add);
		addRow->addStretch(1);
		v->addLayout(addRow);
		v->addStretch(1);

		for (const PlatformCfg &p : LoadPlatforms())
			AddCard(p);
		UpdateFields();
	}

	void Save()
	{
		QSettings s;
		s.setValue("stream/useRecordEncoder", useRecord_->isChecked());
		s.setValue("stream/encoder", encoder_->currentData().toString());
		s.setValue("stream/rateControl", rate_->currentData().toString());
		s.setValue("stream/videoKbps", kbps_->value());
		s.setValue("stream/keyintSec", keyint_->value());
		s.setValue("stream/preset", preset_->currentData().toString());
		s.setValue("stream/audioKbps", audioKbps_->currentData().toInt());
		std::vector<PlatformCfg> list;
		const std::vector<PlatformCfg> saved = LoadPlatforms();
		for (const Card &c : cardList_) {
			if (!c.frame)
				continue;
			PlatformCfg p;
			p.id = c.id;
			p.preset = c.preset->currentData().toString();
			p.name = c.name->text().trimmed();
			p.server = c.server->text().trimmed();
			p.key = c.key->text().trimmed();
			p.enabled = c.enabled->isChecked();
			p.bus = c.bus->currentIndex();
			p.srtMode = c.srtMode->currentData().toString();
			p.srtHost = c.srtHost->text().trimmed();
			p.srtPort = c.srtPort->value();
			p.srtLatency = c.srtLatency->value();
			p.srtKeyLen = c.srtKeyLen->currentData().toInt();
			p.srtStreamId = c.srtStreamId->text().trimmed();
			p.srtBondIps = c.srtBond ? c.srtBond->Ips() : QStringList();
			if (c.srtAdaptive) {
				p.srtAdaptive = c.srtAdaptive->On();
				p.srtAbrMin = c.srtAdaptive->Min();
				p.srtAbrMax = c.srtAdaptive->Max();
			}
			p.autostart = c.autostart; /* «with the program» is set on «NDI / SRT выходы» */
			for (const PlatformCfg &was : saved)
				if (was.id == p.id)
					p.autostart = was.autostart;
			list.push_back(p);
		}
		SavePlatforms(list);
	}

	/* the SRT cards' passphrase length (10–79) and port: what is wrong, empty when all is right */
	QString Problems() const
	{
		QStringList out;
		for (const Card &c : cardList_) {
			if (!c.frame || c.preset->currentData().toString() != "srt")
				continue;
			const int n = c.key->text().trimmed().size();
			if (n && (n < 10 || n > 79))
				out << TR("Stream", "%1: the SRT passphrase must be 10–79 characters").arg(c.name->text());
			if (c.srtMode->currentData().toString() != "listener" && c.srtHost->text().trimmed().isEmpty())
				out << TR("Stream", "%1: no receiver address").arg(c.name->text());
		}
		return out.join("\n");
	}

private:
	struct Card {
		QString id;
		QPointer<QFrame> frame;
		QCheckBox *enabled = nullptr;
		QComboBox *preset = nullptr, *bus = nullptr;
		QLineEdit *name = nullptr, *server = nullptr, *key = nullptr;
		QLabel *hint = nullptr, *serverLabel = nullptr, *keyLabel = nullptr;
		QString lastPreset;
		QWidget *srtBox = nullptr;
		QComboBox *srtMode = nullptr, *srtKeyLen = nullptr;
		QLineEdit *srtHost = nullptr, *srtStreamId = nullptr;
		QSpinBox *srtPort = nullptr, *srtLatency = nullptr;
		BondPicker *srtBond = nullptr;
		AdaptivePicker *srtAdaptive = nullptr;
		bool autostart = false;
	};

	static QLabel *NoteLabel(const QString &text, QWidget *parent)
	{
		auto *l = new QLabel(text, parent);
		l->setWordWrap(true);
		l->setObjectName("settingsNote");
		return l;
	}

	static void Narrow(QComboBox *c)
	{
		c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		c->setMinimumContentsLength(12);
		c->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	}

	std::string Family() const
	{
		std::string id = encoder_->currentData().toString().toStdString();
		if (id.empty())
			id = autoEncoder_;
		const myobs::EncoderInfo *e = myobs::FindEncoder(id);
		return e ? e->family : "x264";
	}

	void UpdateFields()
	{
		if (updating_)
			return;
		updating_ = true;
		const QString keep = preset_->count() ? preset_->currentData().toString() : savedPreset_;
		{
			const QSignalBlocker block(preset_);
			preset_->clear();
			for (const auto &[value, title] : myobs::EncoderPresets(Family()))
				preset_->addItem(i18n::TrCore(title), QString::fromStdString(value));
			preset_->setCurrentIndex(std::max(0, preset_->findData(keep)));
		}
		const bool own = !useRecord_->isChecked();
		for (QWidget *w : std::initializer_list<QWidget *>{encoder_, rate_, kbps_, keyint_, preset_})
			w->setEnabled(own);
		/* will the stream share the recording's encoder? */
		const myobs::RecordSettings rs = appcfg::LoadRecord();
		myobs::VideoEncoderParams rec;
		rec.encoder = rs.videoEncoder;
		rec.preferNvenc = rs.preferNvenc;
		rec.rateControl = rs.rateControl;
		rec.kbps = rs.videoKbps;
		rec.quality = rs.quality;
		rec.preset = rs.preset;
		rec.keyintFrames = rs.keyframeEvery;
		myobs::VideoEncoderParams st = rec;
		if (own) {
			st.encoder = encoder_->currentData().toString().toStdString();
			st.rateControl = rate_->currentData().toString().toStdString();
			st.kbps = (uint32_t)kbps_->value();
			st.preset = preset_->currentData().toString().toStdString();
			st.keyintFrames = (uint32_t)std::max(1.0, keyint_->value() * ProjectFps() + 0.5);
			st.quality = 23;
		}
		shareNote_->setText(myobs::SameVideoEncoder(rec, st)
					    ? TR("Stream", "The encoder is shared with the recording: the picture is encoded once for the recording and all platforms.")
					    : TR("Stream", "A separate live encoder (the settings differ from the recording). All platforms use one live encoder."));
		updating_ = false;
	}

	void AddCard(const PlatformCfg &p)
	{
		Card c;
		c.id = p.id;
		auto *frame = new QFrame(cardsHost_);
		frame->setObjectName("streamCard");
		frame->setStyleSheet("QFrame#streamCard { border: 1px solid #33373e; background: #202328; }");
		c.frame = frame;
		auto *g = new QGridLayout(frame);
		g->setColumnStretch(1, 1);

		c.enabled = new QCheckBox(TR("Stream", "Go live"), frame);
		c.enabled->setChecked(p.enabled);
		c.enabled->setToolTip(TR("Stream", "Start with the «● Live» button"));
		c.preset = new QComboBox(frame);
		for (const Preset &pr : Presets())
			if (std::string(pr.id) != "srt" || p.preset == "srt") /* SRT: «NDI / SRT выходы» */
				c.preset->addItem(TR("Stream", pr.name), QString::fromUtf8(pr.id));
		c.preset->setCurrentIndex(std::max(0, c.preset->findData(p.preset)));
		c.lastPreset = p.preset;
		c.name = new QLineEdit(p.name, frame);
		c.name->setPlaceholderText(TR("Stream", "Name"));
		auto *remove = new QPushButton(TR("Stream", "Delete"), frame);
		remove->setAutoDefault(false);
		auto *top = new QHBoxLayout();
		top->addWidget(c.enabled);
		top->addWidget(c.preset);
		top->addWidget(c.name, 1);
		top->addWidget(remove);
		g->addLayout(top, 0, 0, 1, 3);

		c.serverLabel = new QLabel(TR("Stream", "Server"), frame);
		g->addWidget(c.serverLabel, 1, 0);
		c.server = new QLineEdit(p.server, frame);
		g->addWidget(c.server, 1, 1, 1, 2);

		/* SRT (own server): mode, address, port, latency, key length, stream id */
		c.srtBox = new QWidget(frame);
		auto *sg = new QGridLayout(c.srtBox);
		sg->setContentsMargins(0, 0, 0, 0);
		sg->setColumnStretch(1, 1);
		c.srtMode = new QComboBox(c.srtBox);
		c.srtMode->addItem(TR("Stream", "Caller — MyOBS calls the receiver / server"), "caller");
		c.srtMode->addItem(TR("Stream", "Listener — MyOBS waits, the receiver calls in"), "listener");
		c.srtMode->addItem(TR("Stream", "Bonding — over several internet connections at once (SRTLA server)"), "bond");
		c.srtMode->setCurrentIndex(std::max(0, c.srtMode->findData(p.srtMode)));
		Narrow(c.srtMode);
		sg->addWidget(new QLabel(TR("Stream", "Mode"), c.srtBox), 0, 0);
		sg->addWidget(c.srtMode, 0, 1, 1, 3);
		auto *hostLabel = new QLabel(TR("Stream", "Address"), c.srtBox);
		sg->addWidget(hostLabel, 1, 0);
		c.srtHost = new QLineEdit(p.srtHost, c.srtBox);
		sg->addWidget(c.srtHost, 1, 1);
		sg->addWidget(new QLabel(TR("Stream", "Port"), c.srtBox), 1, 2);
		c.srtPort = new QSpinBox(c.srtBox);
		c.srtPort->setRange(1, 65535);
		c.srtPort->setValue(p.srtPort);
		sg->addWidget(c.srtPort, 1, 3);
		sg->addWidget(new QLabel(TR("Stream", "Latency"), c.srtBox), 2, 0);
		c.srtLatency = new QSpinBox(c.srtBox);
		c.srtLatency->setRange(20, 8000);
		c.srtLatency->setSingleStep(20);
		c.srtLatency->setSuffix(TR("Stream", " ms"));
		c.srtLatency->setValue(p.srtLatency);
		sg->addWidget(c.srtLatency, 2, 1);
		sg->addWidget(new QLabel(TR("Stream", "Key length"), c.srtBox), 2, 2);
		c.srtKeyLen = new QComboBox(c.srtBox);
		c.srtKeyLen->addItem(TR("Stream", "Automatic"), 0);
		c.srtKeyLen->addItem("AES-128", 16);
		c.srtKeyLen->addItem("AES-192", 24);
		c.srtKeyLen->addItem("AES-256", 32);
		c.srtKeyLen->setCurrentIndex(std::max(0, c.srtKeyLen->findData(p.srtKeyLen)));
		sg->addWidget(c.srtKeyLen, 2, 3);
		sg->addWidget(new QLabel(TR("Stream", "Stream ID"), c.srtBox), 3, 0);
		c.srtStreamId = new QLineEdit(p.srtStreamId, c.srtBox);
		c.srtStreamId->setPlaceholderText(TR("Stream", "streamid (if the receiver asks for one)"));
		sg->addWidget(c.srtStreamId, 3, 1, 1, 3);
		auto *bondLabel = new QLabel(TR("Stream", "Connections"), c.srtBox);
		bondLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
		sg->addWidget(bondLabel, 4, 0);
		c.srtBond = new BondPicker(p.srtBondIps, c.srtBox);
		sg->addWidget(c.srtBond, 4, 1, 1, 3);
		auto *abrLabel = new QLabel(TR("Stream", "Bitrate"), c.srtBox);
		abrLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
		sg->addWidget(abrLabel, 5, 0);
		c.srtAdaptive = new AdaptivePicker(p.srtAdaptive, p.srtAbrMin, p.srtAbrMax, c.srtBox);
		sg->addWidget(c.srtAdaptive, 5, 1, 1, 3);
		QComboBox *modeBox = c.srtMode;
		QLineEdit *hostEdit = c.srtHost;
		BondPicker *bondPick = c.srtBond;
		AdaptivePicker *abrPick = c.srtAdaptive;
		auto modeText = [modeBox, hostEdit, hostLabel, bondLabel, bondPick, abrLabel, abrPick]() {
			const QString m = modeBox->currentData().toString();
			const bool listener = m == "listener", bond = m == "bond";
			hostLabel->setText(listener ? TR("Stream", "Local address") : bond ? TR("Stream", "Bonding server") : TR("Stream", "Address"));
			hostEdit->setPlaceholderText(listener ? TR("Stream", "empty — all network cards")
							      : bond ? TR("Stream", "SRTLA server: MyOBS with a bonding server, srtla_rec, a cloud")
								     : TR("Stream", "receiver or server: IP or name"));
			bondLabel->setVisible(bond);
			bondPick->setVisible(bond);
			abrLabel->setVisible(!listener); /* adaptive bitrate: caller and bonding */
			abrPick->setVisible(!listener);
			abrPick->ModeChanged(m);
		};
		modeText();
		connect(c.srtMode, &QComboBox::currentIndexChanged, frame, modeText);
		g->addWidget(c.srtBox, 5, 0, 1, 3);
		c.autostart = p.autostart;

		c.keyLabel = new QLabel(TR("Stream", "Key"), frame);
		g->addWidget(c.keyLabel, 2, 0);
		c.key = new QLineEdit(p.key, frame);
		c.key->setEchoMode(QLineEdit::Password);
		c.key->setPlaceholderText(TR("Stream", "stream key"));
		g->addWidget(c.key, 2, 1);
		auto *show = new QPushButton(TR("Stream", "Show"), frame);
		show->setCheckable(true);
		show->setAutoDefault(false);
		QLineEdit *key = c.key;
		connect(show, &QPushButton::toggled, frame, [key, show](bool on) {
			key->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password);
			show->setText(on ? TR("Stream", "Hide") : TR("Stream", "Show"));
		});
		g->addWidget(show, 2, 2);

		g->addWidget(new QLabel(TR("Stream", "Sound"), frame), 3, 0);
		c.bus = new QComboBox(frame);
		for (const char *b : kBusNames)
			c.bus->addItem(TR("Stream", b));
		c.bus->setCurrentIndex(p.bus);
		auto *busRow = new QHBoxLayout();
		busRow->addWidget(c.bus);
		busRow->addStretch(1);
		g->addLayout(busRow, 3, 1, 1, 2);

		c.hint = NoteLabel("", frame);
		g->addWidget(c.hint, 4, 0, 1, 3);

		const size_t index = cardList_.size();
		cardList_.push_back(c);
		ApplyPreset(index, false);
		connect(c.preset, &QComboBox::currentIndexChanged, this, [this, index]() { ApplyPreset(index, true); });
		connect(remove, &QPushButton::clicked, this, [this, index]() {
			if (cardList_[index].frame)
				cardList_[index].frame->deleteLater();
			cardList_[index].frame = nullptr;
		});
		cards_->addWidget(frame);
	}

	/* a new platform kind: its address and name, unless the operator typed his own */
	void ApplyPreset(size_t index, bool changed)
	{
		Card &c = cardList_[index];
		const QString id = c.preset->currentData().toString();
		const Preset &now = FindPreset(id);
		if (changed) {
			const Preset &before = FindPreset(c.lastPreset);
			if (c.server->text().trimmed().isEmpty() || c.server->text().trimmed() == before.server)
				c.server->setText(QString::fromUtf8(now.server));
			if (c.name->text().trimmed().isEmpty() || c.name->text().trimmed() == TR("Stream", before.name))
				c.name->setText(TR("Stream", now.name));
			c.lastPreset = id;
		}
		c.server->setPlaceholderText(TR("Stream", now.placeholder));
		c.hint->setText(TR("Stream", now.hint));
		const bool srt = id == "srt";
		c.srtBox->setVisible(srt);
		c.serverLabel->setVisible(!srt);
		c.server->setVisible(!srt);
		c.keyLabel->setText(srt ? TR("Stream", "Passphrase") : TR("Stream", "Key"));
		c.key->setPlaceholderText(srt ? TR("Stream", "10–79 characters; empty — no encryption") : TR("Stream", "stream key"));
	}

	QCheckBox *useRecord_ = nullptr;
	QComboBox *encoder_ = nullptr, *rate_ = nullptr, *preset_ = nullptr, *audioKbps_ = nullptr;
	QSpinBox *kbps_ = nullptr, *keyint_ = nullptr;
	QLabel *shareNote_ = nullptr;
	QWidget *cardsHost_ = nullptr;
	QVBoxLayout *cards_ = nullptr;
	std::vector<Card> cardList_;
	std::string autoEncoder_;
	QString savedPreset_;
	bool updating_ = false;
};

/* ---- the streams themselves: «● Эфир», «Стрим» window ---- */

inline QString Hms(double sec)
{
	const qint64 s = (qint64)sec;
	return QString("%1:%2:%3").arg(s / 3600, 2, 10, QChar('0')).arg(s / 60 % 60, 2, 10, QChar('0')).arg(s % 60, 2, 10, QChar('0'));
}

/* «● Запись» / «● Эфир»: one word; while running the colours of CUT (dark red, red frame) and the time small
 * beside the word in a quiet colour. state: "" off (an ordinary grey button), "on", "trouble" (a platform
 * reconnects: the colours of FADE). The text() is the word only: the time is drawn, its room in sizeHint. */
class StateButton : public QPushButton {
public:
	StateButton(const QString &word, QWidget *parent) : QPushButton(word, parent) {}

	void SetState(const char *state, const QString &tail)
	{
		const QString st = QString::fromLatin1(state);
		if (st == state_ && tail == small_)
			return;
		const bool resize = tail.length() != small_.length() || st.isEmpty() != state_.isEmpty();
		state_ = st;
		small_ = tail;
		const QString name = objectName();
		setStyleSheet(st == "on"	? QString("QPushButton#%1 { background: #5a1714; border-color: #e0312b; color: #d8dade; font-weight: bold; }").arg(name)
			      : st == "trouble" ? QString("QPushButton#%1 { background: #4a2c0c; border-color: #f28c1e; color: #d8dade; font-weight: bold; }").arg(name)
						: QString());
		if (resize)
			updateGeometry();
		update();
	}
	QString State() const { return state_; }
	QString Small() const { return small_; }

	QSize sizeHint() const override
	{
		QSize s = QPushButton::sizeHint();
		if (!small_.isEmpty())
			s.rwidth() += SmallFont().horizontalAdvance(small_) + kGap;
		return s;
	}
	QSize minimumSizeHint() const override { return sizeHint(); }

protected:
	void paintEvent(QPaintEvent *e) override
	{
		if (small_.isEmpty()) {
			QPushButton::paintEvent(e);
			return;
		}
		/* the frame and background of the style sheet, then the word and the small time side by side */
		QStyleOptionButton opt;
		initStyleOption(&opt);
		opt.text.clear();
		QPainter p(this);
		style()->drawControl(QStyle::CE_PushButton, &opt, &p, this);
		const QFontMetrics big = fontMetrics();
		const QFontMetrics sm = SmallFont();
		const int wBig = big.horizontalAdvance(text()), wSmall = sm.horizontalAdvance(small_);
		int x = (width() - wBig - kGap - wSmall) / 2;
		p.setPen(QColor("#d8dade"));
		p.setFont(font());
		p.drawText(QRect(x, 0, wBig, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
		x += wBig + kGap;
		QFont f = font();
		f.setPixelSize(SmallPx());
		f.setBold(false);
		p.setFont(f);
		p.setPen(QColor("#c99a94"));
		p.drawText(QRect(x, 0, wSmall + 2, height()), Qt::AlignVCenter | Qt::AlignLeft, small_);
	}

private:
	static constexpr int kGap = 6;
	int SmallPx() const { return std::max(8, QFontInfo(font()).pixelSize() - 2); }
	QFontMetrics SmallFont() const
	{
		QFont f = font();
		f.setPixelSize(SmallPx());
		f.setBold(false);
		return QFontMetrics(f);
	}
	QString state_, small_;
};

class StreamControl : public QObject {
public:
	explicit StreamControl(QWidget *parent) : QObject(parent), parent_(parent)
	{
		/* «● Эфир ▾»: the word starts / stops every platform, the arrow (or a right click) opens the window of
		 * the platforms (state, bitrate, losses, reconnects; start and stop of each) */
		group_ = new QWidget(parent);
		auto *row = new QHBoxLayout(group_);
		row->setContentsMargins(0, 0, 0, 0);
		row->setSpacing(0);
		live_ = new StateButton(TR("Stream", "● Live"), group_);
		live_->setObjectName("live");
		live_->setCheckable(true);
		liveTip_ = TR("Stream", "Live: start / stop all platforms marked «Go live».\n▾ or a right click — the platforms window (state of every platform).");
		live_->setToolTip(liveTip_);
		live_->setContextMenuPolicy(Qt::CustomContextMenu);
		bondMode_ = LiveBondFlag();
		LiveBusy() = [this]() { return AnyOn() || BondRunning(); };
		connect(live_, &QPushButton::clicked, this, [this](bool on) {
			if (bondMode_) { /* through the bonding server: the whole chain, this computer → server → platforms */
				if (on) {
					QString error;
					if (!bond.start || !bond.start(&error)) {
						QMessageBox::warning(parent_, TR("Stream", "Live through bonding"),
								     error.isEmpty() ? TR("Stream", "The bonding server is not ready: install it in Settings → Bonding.") : error);
						if (onBondSettings)
							onBondSettings();
					}
				} else if (bond.stop) {
					bond.stop();
				}
				Refresh();
				return;
			}
			if (on)
				StartAll();
			else
				StopAll();
		});
		connect(live_, &QPushButton::customContextMenuRequested, this, [this]() { ShowWindow(); });
		panel_ = new QPushButton(QString::fromUtf8("▾"), group_);
		panel_->setObjectName("liveArrow");
		panel_->setStyleSheet("QPushButton#liveArrow { padding: 5px 6px; border-left: none; }");
		panel_->setToolTip(TR("Stream", "Live platforms: state, bitrate, losses, reconnects; start and stop of each"));
		panel_->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(panel_, &QPushButton::clicked, this, [this]() {
			if (bondMode_ && onBondSettings)
				onBondSettings();
			else
				ShowWindow();
		});
		connect(panel_, &QPushButton::customContextMenuRequested, this, [this]() { ShowWindow(); });
		/* ⚙: how the show goes live (directly / through the bonding server) and the settings of each */
		gear_ = new QPushButton(QString::fromUtf8("\u2699"), group_);
		gear_->setObjectName("liveGear");
		gear_->setStyleSheet("QPushButton#liveGear { padding: 5px 7px; margin-left: 4px; }");
		gear_->setToolTip(TR("Stream", "How to go live: directly from MyOBS or through the bonding server; their settings"));
		connect(gear_, &QPushButton::clicked, this, [this]() { GearMenu(); });
		row->addWidget(live_);
		row->addWidget(panel_);
		row->addWidget(gear_);
		timer_ = new QTimer(this);
		connect(timer_, &QTimer::timeout, this, [this]() { Refresh(); });
		timer_->start(250);
		Refresh();
	}

	~StreamControl() override
	{
		LiveBusy() = nullptr;
		timer_->stop();
		streamer_.reset();
	}

	QWidget *LiveGroup() const { return group_; } /* «● Эфир» and its «▾» side by side */
	/* «Через бондинг»: the chain through the bonding server, filled by main.cpp from the bonding control */
	struct BondLive {
		std::function<bool(QString *error)> start; /* this computer's sending, then the platforms on the server */
		std::function<void()> stop;                /* the platforms, then the sending */
		std::function<bool()> running;             /* sending or broadcasting (also started in Settings → Bonding) */
		/* state: "" off, "connecting", "on", "trouble"; tail: the small text on the button; tip: every line */
		std::function<void(QString &state, QString &tail, QString &tip)> status;
	};
	BondLive bond;
	std::function<void()> onBondSettings; // «Настройки» → «Бондинг»
	bool BondMode() const { return bondMode_; }
	bool BondRunning() const { return bond.running && bond.running(); }
	/* the way of going live; refused while either way is on air */
	bool SetBondMode(bool on)
	{
		if (on == bondMode_)
			return true;
		if (AnyOn() || BondRunning())
			return false;
		bondMode_ = on;
		SetLiveBondFlag(on);
		Refresh();
		return true;
	}
	StateButton *LiveButton() const { return live_; }
	QPushButton *PanelButton() const { return panel_; } /* «▾»: the platforms window */
	bool AnyOn() const { return streamer_ && streamer_->AnyOn(); }
	/* every platform switched on («Аналитика») */
	std::vector<myobs::StreamStatus> StatusList() { return streamer_ ? streamer_->Status() : std::vector<myobs::StreamStatus>(); }
	std::function<void()> onSettings; // «Настройки» → «Стрим»

	/* all platforms marked «В эфир» */
	void StartAll()
	{
		if (BondRunning()) { /* one way at a time: the same platform key must not get two streams */
			QMessageBox::information(parent_, TR("Stream", "Live"), TR("Stream", "The live goes through the bonding server now. Stop it first (● Live · bonding)."));
			return;
		}
		const std::vector<PlatformCfg> list = LoadPlatforms();
		QStringList errors;
		int started = 0;
		streamer_->SetSettings(LoadStreamSettings());
		for (const PlatformCfg &p : list) {
			if (!p.enabled)
				continue;
			if (Start(p, errors))
				started++;
		}
		if (!started && errors.isEmpty()) {
			QMessageBox::information(parent_, TR("Stream", "Live"),
						 TR("Stream", "No platforms to go live. Add a platform (YouTube, Telegram, …) and mark «Go live»: File → Settings → Stream."));
			if (onSettings)
				onSettings();
		}
		if (!errors.isEmpty())
			QMessageBox::warning(parent_, TR("Stream", "Live"), TR("Stream", "Did not start:\n") + errors.join("\n"));
		Refresh();
	}

	void StopAll()
	{
		streamer_->StopAll();
		Refresh();
	}

	void ToggleAll()
	{
		if (AnyOn())
			StopAll();
		else
			StartAll();
	}

	void StartOne(const QString &id)
	{
		QStringList errors;
		streamer_->SetSettings(LoadStreamSettings());
		for (const PlatformCfg &p : LoadPlatforms())
			if (p.id == id)
				Start(p, errors);
		if (!errors.isEmpty())
			QMessageBox::warning(parent_, TR("Stream", "Live"), errors.join("\n"));
		Refresh();
	}

	void StopOne(const QString &id)
	{
		streamer_->Stop(id.toStdString());
		Refresh();
	}

	void ShowWindow()
	{
		if (!window_) {
			window_ = new QDialog(parent_, Qt::Tool);
			window_->setAttribute(Qt::WA_DeleteOnClose);
			window_->setWindowTitle(TR("Stream", "Stream — live platforms"));
			window_->setObjectName("streamsWindow");
			window_->setStyleSheet(
				"QDialog#streamsWindow { background: #1b1d21; color: #d8dade; }"
				"QDialog#streamsWindow QLabel { color: #d8dade; }"
				"QDialog#streamsWindow QLabel#dim { color: #8a8f97; }"
				"QDialog#streamsWindow QPushButton { background: #22252a; color: #d8dade; border: 1px solid #33373e; "
				"padding: 5px 12px; }"
				"QDialog#streamsWindow QPushButton:hover { background: #2a2e34; }");
			BuildWindow();
			window_->resize(760, 260);
		}
		window_->show();
		window_->raise();
		window_->activateWindow();
	}

	QDialog *Window() const { return window_; }

	/* demo screenshots: platforms that show every state, a local server for the working one */
	void DemoStart()
	{
		demoSink_ = std::make_unique<myobs::RtmpSink>();
		if (myobs::RtmpSink::Available())
			demoSink_->Start(19360);
		std::vector<PlatformCfg> list;
		PlatformCfg a;
		a.id = "demo-studio";
		a.preset = "custom";
		a.name = TR("Stream", "Studio server");
		a.server = "rtmp://127.0.0.1:19360/live";
		a.key = "demo";
		list.push_back(a);
		PlatformCfg b;
		b.id = "demo-telegram";
		b.preset = "telegram";
		b.name = "Telegram";
		b.server = "rtmps://127.0.0.1:1/s/";
		b.key = "1234567890:demo-key";
		list.push_back(b);
		PlatformCfg c;
		c.id = "demo-youtube";
		c.preset = "youtube";
		c.name = "YouTube";
		c.server = FindPreset("youtube").server;
		c.key = "abcd-efgh-ijkl-mnop";
		c.enabled = false;
		list.push_back(c);
		SavePlatforms(list);
		QSettings().setValue("stream/keyintSec", 2);
		StartAll();
	}

private:
	bool Start(const PlatformCfg &p, QStringList &errors)
	{
		const QString name = p.name.isEmpty() ? TR("Stream", FindPreset(p.preset).name) : p.name;
		if (p.IsSrt()) {
			const int n = p.key.trimmed().size();
			if (n && (n < 10 || n > 79)) {
				errors << name + TR("Stream", ": the SRT passphrase must be 10–79 characters");
				return false;
			}
			if (p.srtMode != "listener" && p.srtHost.trimmed().isEmpty()) {
				errors << name + TR("Stream", ": no receiver address");
				return false;
			}
		} else if (p.server.trimmed().isEmpty()) {
			errors << name + TR("Stream", ": no server address");
			return false;
		}
		if (p.key.trimmed().isEmpty() && !p.IsSrt() && !p.server.startsWith("srt://") && !p.server.startsWith("rist://")) {
			errors << name + TR("Stream", ": no stream key");
			return false;
		}
		if (!streamer_->Start(Target(p))) {
			errors << name + ": " + i18n::TrCore(streamer_->Error());
			return false;
		}
		return true;
	}

	struct Row {
		QString id;
		QLabel *name = nullptr, *state = nullptr, *rate = nullptr, *dropped = nullptr, *congestion = nullptr;
		QPushButton *button = nullptr;
	};

	void BuildWindow()
	{
		auto *v = new QVBoxLayout(window_);
		auto *top = new QHBoxLayout();
		auto *startAll = new QPushButton(TR("Stream", "▶ Start all"), window_);
		auto *stopAll = new QPushButton(TR("Stream", "■ Stop all"), window_);
		auto *settings = new QPushButton(TR("Stream", "Settings…"), window_);
		for (QPushButton *b : {startAll, stopAll, settings})
			b->setAutoDefault(false);
		startAll->setToolTip(TR("Stream", "Start all platforms marked «Go live»"));
		connect(startAll, &QPushButton::clicked, this, [this]() { StartAll(); });
		connect(stopAll, &QPushButton::clicked, this, [this]() { StopAll(); });
		connect(settings, &QPushButton::clicked, this, [this]() {
			if (onSettings)
				onSettings();
			RebuildRows();
		});
		top->addWidget(startAll);
		top->addWidget(stopAll);
		top->addWidget(settings);
		top->addStretch(1);
		v->addLayout(top);
		summary_ = new QLabel(window_);
		summary_->setObjectName("dim");
		summary_->setWordWrap(true);
		v->addWidget(summary_);
		rowsHost_ = new QWidget(window_);
		v->addWidget(rowsHost_);
		v->addStretch(1);
		RebuildRows();
	}

	void RebuildRows()
	{
		if (!window_)
			return;
		delete rowsHost_->layout();
		for (QWidget *w : rowsHost_->findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
			delete w;
		rows_.clear();
		auto *g = new QGridLayout(rowsHost_);
		g->setContentsMargins(0, 4, 0, 0);
		g->setHorizontalSpacing(14);
		g->setColumnStretch(1, 1);
		const QString heads[] = {TR("Stream", "Platform"), TR("Stream", "State"), TR("Stream", "Bitrate"), TR("Stream", "Lost frames"), TR("Stream", "Congestion"), ""};
		for (int i = 0; i < 6; i++) {
			auto *h = new QLabel(heads[i], rowsHost_);
			h->setObjectName("dim");
			g->addWidget(h, 0, i);
		}
		const std::vector<PlatformCfg> list = LoadPlatforms();
		int r = 1;
		for (const PlatformCfg &p : list) {
			Row row;
			row.id = p.id;
			const QString host = AddressText(p);
			row.name = new QLabel(QString("<b>%1</b><br><span style='color:#8a8f97'>%2%3</span>")
						      .arg((p.name.isEmpty() ? TR("Stream", FindPreset(p.preset).name) : p.name).toHtmlEscaped(),
							   host.isEmpty() ? TR("Stream", "no address") : host.toHtmlEscaped(),
							   p.enabled ? QString() : TR("Stream", " · not in «Live»")),
					      rowsHost_);
			row.name->setWordWrap(true);
			row.state = new QLabel(rowsHost_);
			row.state->setWordWrap(true);
			row.state->setMinimumWidth(220);
			row.rate = new QLabel(rowsHost_);
			row.dropped = new QLabel(rowsHost_);
			row.congestion = new QLabel(rowsHost_);
			row.button = new QPushButton(TR("Stream", "Start"), rowsHost_);
			row.button->setAutoDefault(false);
			const QString id = p.id;
			connect(row.button, &QPushButton::clicked, this, [this, id]() {
				if (streamer_->IsOn(id.toStdString()))
					StopOne(id);
				else
					StartOne(id);
			});
			g->addWidget(row.name, r, 0);
			g->addWidget(row.state, r, 1);
			g->addWidget(row.rate, r, 2);
			g->addWidget(row.dropped, r, 3);
			g->addWidget(row.congestion, r, 4);
			g->addWidget(row.button, r, 5);
			rows_.push_back(row);
			r++;
		}
		if (list.empty()) {
			auto *none = new QLabel(TR("Stream", "No platforms. «Settings…» → «+ Add a platform»."), rowsHost_);
			none->setWordWrap(true);
			g->addWidget(none, 1, 0, 1, 6);
		}
		Refresh();
	}

	void GearMenu()
	{
		QMenu m(parent_);
		const bool direct = AnyOn(), bonded = BondRunning();
		QAction *d = m.addAction(TR("Stream", "Live directly from MyOBS (Settings → Stream)"));
		QAction *b = m.addAction(TR("Stream", "Live through the bonding server (Settings → Bonding)"));
		d->setCheckable(true);
		b->setCheckable(true);
		d->setChecked(!bondMode_);
		b->setChecked(bondMode_);
		if (bonded) {
			d->setEnabled(false);
			d->setText(d->text() + TR("Stream", " — first stop the live through bonding"));
		}
		if (direct) {
			b->setEnabled(false);
			b->setText(b->text() + TR("Stream", " — first stop the direct live"));
		}
		m.addSeparator();
		QAction *ds = m.addAction(TR("Stream", "Settings of the direct live…"));
		QAction *bs = m.addAction(TR("Stream", "Settings of the bonding…"));
		QAction *w = m.addAction(TR("Stream", "The platforms window (direct live)…"));
		QAction *got = m.exec(gear_->mapToGlobal(QPoint(0, gear_->height())));
		if (got == d)
			SetBondMode(false);
		else if (got == b)
			SetBondMode(true);
		else if (got == ds && onSettings)
			onSettings();
		else if (got == bs && onBondSettings)
			onBondSettings();
		else if (got == w)
			ShowWindow();
	}

	void Refresh()
	{
		if (!streamer_)
			return;
		/* what is on air decides the way shown: a live started elsewhere (Settings → Bonding, the platforms window,
		 * a command) switches the button to it */
		if (!bondMode_ && BondRunning() && !AnyOn()) {
			bondMode_ = true;
			SetLiveBondFlag(true);
		} else if (bondMode_ && AnyOn() && !BondRunning()) {
			bondMode_ = false;
			SetLiveBondFlag(false);
		} else if (bondMode_ != LiveBondFlag() && !AnyOn() && !BondRunning()) {
			bondMode_ = LiveBondFlag(); /* chosen on the «Стрим» tab */
		}
		const QString word = bondMode_ ? TR("Stream", "● Live · bonding") : TR("Stream", "● Live · direct");
		if (live_->text() != word) {
			live_->setText(word);
			live_->updateGeometry();
		}
		if (bondMode_) {
			QString state, tail, tip;
			if (bond.status)
				bond.status(state, tail, tip);
			const bool on = !state.isEmpty();
			{
				const QSignalBlocker block(live_);
				live_->setChecked(on);
			}
			const QByteArray sb = (state == "connecting" ? QString("trouble") : state).toLatin1();
			live_->SetState(sb.constData(), tail);
			if (arrowState_ != state) {
				arrowState_ = state;
				const QString colours = state == "on" ? "background: #5a1714; border-color: #e0312b; color: #d8dade;"
						       : on	   ? "background: #4a2c0c; border-color: #f28c1e; color: #d8dade;"
								   : QString();
				panel_->setStyleSheet("QPushButton#liveArrow { padding: 5px 6px; border-left: none; " + colours + " }");
			}
			const QString full = (tip.isEmpty() ? QString() : tip + "\n") +
					     TR("Stream", "Live through the bonding server: this computer → your server → the platforms.\n▾ — Settings → Bonding. ⚙ — the way of going live.");
			if (live_->toolTip() != full)
				live_->setToolTip(full);
			return;
		}
		const std::vector<myobs::StreamStatus> st = streamer_->Status();
		int live = 0, trouble = 0;
		double longest = 0;
		for (const myobs::StreamStatus &s : st) {
			if (s.state == myobs::StreamState::Live) {
				live++;
				longest = std::max(longest, s.liveSec);
			} else {
				trouble++;
			}
		}
		const bool on = !st.empty();
		{
			const QSignalBlocker block(live_);
			live_->setChecked(on);
		}
		/* one word; the state by colour (CUT's red: live; FADE's amber: a platform reconnects), the time
		 * (or «live of all») small beside it, everything in the tooltip */
		const char *state = !on ? "" : trouble == 0 ? "on" : "trouble";
		const QString tail = !on ? QString() : trouble == 0 ? Hms(longest) : QString("%1/%2").arg(live).arg((int)st.size());
		live_->SetState(state, tail);
		if (arrowState_ != state) { /* the arrow in the colours of its word */
			arrowState_ = state;
			const QString colours = !on ? QString() : trouble == 0 ? "background: #5a1714; border-color: #e0312b; color: #d8dade;"
										: "background: #4a2c0c; border-color: #f28c1e; color: #d8dade;";
			panel_->setStyleSheet("QPushButton#liveArrow { padding: 5px 6px; border-left: none; " + colours + " }");
		}
		const QString tip = !on ? liveTip_
				 : trouble == 0 ? TR("Stream", "Live for %1 on %2 platform(s).").arg(Hms(longest)).arg(live) + "\n" + liveTip_
						: TR("Stream", "Live on %1 of %2 platforms, the others reconnect.").arg(live).arg((int)st.size()) + "\n" + liveTip_;
		if (live_->toolTip() != tip)
			live_->setToolTip(tip);
		if (!window_)
			return;
		if (rows_.empty() && !st.empty())
			RebuildRows();
		QString enc;
		bool shared = false;
		for (const myobs::StreamStatus &s : st) {
			const myobs::EncoderInfo *e = myobs::FindEncoder(s.encoder);
			enc = e ? i18n::TrCore(std::string(e->name)) : QString::fromStdString(s.encoder);
			shared = shared || s.sharedVideo;
		}
		if (st.size() > 1 || shared)
			enc += TR("Stream", " — one encoder for all platforms") + QString(AnyRecordingShares(st) ? TR("Stream", " and the recording") : "");
		summary_->setText(on ? TR("Stream", "Platforms live: %1 of %2. Video encoder: %3.").arg(live).arg((int)st.size()).arg(enc)
				     : TR("Stream", "Live is off."));
		for (Row &row : rows_) {
			const myobs::StreamStatus *s = nullptr;
			for (const myobs::StreamStatus &x : st)
				if (QString::fromStdString(x.id) == row.id)
					s = &x;
			if (!s) {
				row.state->setText(TR("Stream", "<span style='color:#8a8f97'>off</span>"));
				row.rate->setText("—");
				row.dropped->setText("—");
				row.congestion->setText("—");
				row.button->setText(TR("Stream", "Start"));
				continue;
			}
			row.button->setText(TR("Stream", "Stop"));
			QString text;
			switch (s->state) {
			case myobs::StreamState::Live:
				text = TR("Stream", "<span style='color:#3ec46d'><b>● live</b></span> ") + Hms(s->liveSec);
				break;
			case myobs::StreamState::Connecting:
				if (s->listener) {
					text = TR("Stream", "<span style='color:#e0b31e'>waiting for the receiver to call in…</span>");
					break;
				}
				text = s->reconnects ? TR("Stream", "<span style='color:#e0b31e'>connecting… (attempt %1)</span>").arg(s->reconnects + 1)
						     : TR("Stream", "<span style='color:#e0b31e'>connecting…</span>");
				break;
			case myobs::StreamState::Waiting:
				text = TR("Stream", "<span style='color:#e07b1e'><b>reconnect %1</b> in %2 s</span>")
					       .arg(s->reconnects)
					       .arg((int)std::ceil(s->retryInSec));
				break;
			default:
				text = TR("Stream", "off");
			}
			if (!s->error.empty() && s->state != myobs::StreamState::Live)
				text += "<br><span style='color:#8a8f97'>" + i18n::TrCore(s->error).toHtmlEscaped() + "</span>";
			text += AdaptiveHtml(*s); /* adaptive bitrate: the bitrate now */
			text += BondLinksHtml(*s); /* bonding: every connection, its rate */
			row.state->setText(text);
			const bool isLive = s->state == myobs::StreamState::Live;
			row.rate->setText(isLive ? TR("Stream", "%1 kbps").arg((int)(s->kbps + 0.5)) : "—");
			row.dropped->setText(isLive ? QString("%1 (%2%)")
							      .arg(s->dropped)
							      .arg(s->total ? 100.0 * s->dropped / s->total : 0.0, 0, 'f', 1)
						    : "—");
			const int cong = (int)(s->congestion * 100 + 0.5);
			row.congestion->setText(isLive ? QString("<span style='color:%1'>%2%</span>")
								 .arg(cong < 20 ? "#3ec46d" : cong < 60 ? "#e0b31e" : "#e0312b")
								 .arg(cong)
						       : "—");
		}
	}

	/* a platform got an encoder that already existed and no other platform made it: the recording's */
	static bool AnyRecordingShares(const std::vector<myobs::StreamStatus> &st)
	{
		return !st.empty() && st.front().sharedVideo;
	}

	QWidget *parent_ = nullptr;
	std::unique_ptr<myobs::Streamer> streamer_ = std::make_unique<myobs::Streamer>();
	std::unique_ptr<myobs::RtmpSink> demoSink_;
	QWidget *group_ = nullptr;
	StateButton *live_ = nullptr;
	QPushButton *panel_ = nullptr, *gear_ = nullptr;
	bool bondMode_ = false;
	QString liveTip_, arrowState_;
	QTimer *timer_ = nullptr;
	QPointer<QDialog> window_;
	QLabel *summary_ = nullptr;
	QWidget *rowsHost_ = nullptr;
	std::vector<Row> rows_;
};

} // namespace appstreams
