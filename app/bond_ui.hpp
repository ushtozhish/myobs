/* Settings → «Бондинг»: the MyOBS bonding server on a rented Linux server (VPS).
 *
 * The field computer sends the program over all its internet connections at once (SRTLA: an SRT output in
 * the mode «bond», outputs_ui.hpp) to the server; the server puts the connections together and sends the
 * stream on to the platforms (YouTube, Twitch, Telegram, …) without encoding it again; the studio can take
 * the stream from the server (an SRT input). The server is installed and driven over SSH by bondctl
 * (bondctl/bondctl.hpp). Every bondctl call blocks: they run on two worker threads (one for install / apply /
 * remove, one for the state every 2 s) and their results come back to the interface thread.
 *
 * Kept on this computer (QSettings «bond/config»; the stream keys «bondKeys/<id>» and the SRT passphrase
 * «bond/passphrase» apart, like the keys of «Стрим»), never in the project file. The server's root password
 * is used for the first install only and never saved: MyOBS then signs in with its own key
 * (<AppData>/MyOBS/bond/myobs_ed25519).
 *
 * Commands (category «Выходы»): bond/start, bond/stop (the broadcast to the platforms), bond/platform. */
#pragma once

#include "i18n.hpp"

#include <obs.h>
#include <obs.hpp>

#include "bondctl.hpp"
#include "commands.hpp"
#include "outputs_ui.hpp"
#include "projectformat.hpp"
#include "streams.hpp"

#include <QBuffer>
#include <QCryptographicHash>
#include <QImage>
#include <QPainter>
#include <QPixmap>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QFile>
#include <QFileDialog>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace bondui {

namespace bond = myobs::bond;

/* ---- the platforms the server sends to ---- */

struct Preset {
	const char *id;
	const char *name;
	const char *server;      // filled in when the preset is chosen (empty: the platform gives it)
	const char *placeholder; // what the address looks like
	const char *hint;        // where to take the address and the key
};

inline const std::vector<Preset> &Presets()
{
	static const std::vector<Preset> list = {
		{"youtube", "YouTube", "rtmp://a.rtmp.youtube.com/live2", "rtmp://a.rtmp.youtube.com/live2",
		 QT_TRANSLATE_NOOP("Bond", "YouTube Studio → «Create» → «Go live» → «Stream key». The server address is already filled in.")},
		{"twitch", "Twitch", "rtmp://live.twitch.tv/app", "rtmp://live.twitch.tv/app",
		 QT_TRANSLATE_NOOP("Bond", "Twitch: «Creator Dashboard» → «Settings» → «Stream» → «Primary Stream key».")},
		{"facebook", "Facebook", "rtmps://live-api-s.facebook.com:443/rtmp", "rtmps://live-api-s.facebook.com:443/rtmp",
		 QT_TRANSLATE_NOOP("Bond", "Facebook: «Live video» → «Streaming software» → «Stream key».")},
		{"telegram", "Telegram", "", "rtmps://dc4-1.rtmp.t.me/s/",
		 QT_TRANSLATE_NOOP("Bond", "Telegram: channel or group → «Live stream» → «Start with…»: paste «Server URL» and «Stream key».")},
		{"tiktok", "TikTok", "", "rtmp://push-rtmp-….tiktokcdn.com/…",
		 QT_TRANSLATE_NOOP("Bond", "Paste the server address and the key. TikTok and Instagram give a key only to some accounts, usually a new one for every broadcast, and want a vertical picture.")},
		{"instagram", "Instagram", "", "rtmps://edgetee-upload-….fbcdn.net:443/rtmp/",
		 QT_TRANSLATE_NOOP("Bond", "Paste the server address and the key. TikTok and Instagram give a key only to some accounts, usually a new one for every broadcast, and want a vertical picture.")},
		{"custom", QT_TRANSLATE_NOOP("Bond", "Other server"), "", "rtmp://…   rtmps://…   srt://…",
		 QT_TRANSLATE_NOOP("Bond", "Any server: RTMP, RTMPS or SRT. For SRT the key may stay empty.")},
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

/* the full address the server sends to: server + "/" + key (one slash between them); SRT: the key, when
 * there is one, is the stream id */
inline QString FullUrl(const QString &server, const QString &key)
{
	QString s = server.trimmed();
	QString k = key.trimmed();
	if (k.isEmpty())
		return s;
	if (s.startsWith("srt://", Qt::CaseInsensitive)) {
		if (s.contains("streamid=", Qt::CaseInsensitive))
			return s;
		return s + (s.contains('?') ? "&" : "?") + "streamid=" + QString::fromUtf8(QUrl::toPercentEncoding(k));
	}
	while (s.endsWith('/'))
		s.chop(1);
	while (k.startsWith('/'))
		k.remove(0, 1);
	return s + "/" + k;
}

/* ---- settings (this computer) ---- */

struct PlatformCfg {
	QString id;     // stable id: the key is kept under it
	QString preset; // Presets() id
	QString name;
	QString server;
	QString key; // «bondKeys/<id>», not in the list
	bool enabled = true;
};

struct Cfg {
	QString host;
	int sshPort = 22;
	QString user = "root";
	QString fingerprint; // the server's host key, remembered on the first contact
	bool installed = false;
	QString version; // of the server program this MyOBS installed
	QString os;
	int bondPort = 5000;
	int srtPort = 8890;
	QString passphrase; // «bond/passphrase»
	int latency = 2000; // ms: the field output and the studio input
	bool broadcast = false;
	bool hold = true;   // the server keeps the platforms on through drops (the last frame, silence)
	/* the slate after a few seconds of the frozen frame: MyOBS's own picture with these two lines, or a picture of
	 * the operator's (slateFile); slateHash: the one on the server now (uploaded again only when it changes) */
	bool slate = true;
	QString slateTitle, slateLine, slateFile, slateHash;
	std::vector<PlatformCfg> platforms;
	QStringList bondIps; // the connections of this computer to send over (empty = every one with internet)
	myobs::projfmt::StartMode fieldStart = myobs::projfmt::StartMode::Manual;
};

inline Cfg LoadCfg()
{
	QSettings s;
	Cfg c;
	const QJsonObject o = QJsonDocument::fromJson(s.value("bond/config").toByteArray()).object();
	c.host = o["host"].toString();
	c.sshPort = std::clamp(o["ssh_port"].toInt(22), 1, 65535);
	c.user = o["user"].toString("root").trimmed();
	if (c.user.isEmpty())
		c.user = "root";
	c.fingerprint = o["fingerprint"].toString();
	c.installed = o["installed"].toBool(false);
	c.version = o["version"].toString();
	c.os = o["os"].toString();
	c.bondPort = std::clamp(o["bond_port"].toInt(5000), 1, 65535);
	c.srtPort = std::clamp(o["srt_port"].toInt(8890), 1, 65535);
	c.latency = std::clamp(o["latency"].toInt(2000), 120, 20000);
	c.broadcast = o["broadcast"].toBool(false);
	c.hold = o["hold"].toBool(true);
	c.slate = o["slate"].toBool(true);
	c.slateTitle = o["slate_title"].toString();
	c.slateLine = o["slate_line"].toString();
	c.slateFile = o["slate_file"].toString();
	c.slateHash = o["slate_hash"].toString();
	for (const QJsonValue &ip : o["bond_ips"].toArray())
		c.bondIps << ip.toString();
	c.fieldStart = myobs::projfmt::StartModeFrom(o["field_start"].toString().toStdString(), false);
	c.passphrase = s.value("bond/passphrase").toString();
	for (const QJsonValue &v : o["platforms"].toArray()) {
		const QJsonObject po = v.toObject();
		PlatformCfg p;
		p.id = po["id"].toString();
		if (p.id.isEmpty())
			continue;
		p.preset = po["preset"].toString("custom");
		p.name = po["name"].toString();
		p.server = po["server"].toString();
		p.enabled = po["enabled"].toBool(true);
		p.key = s.value("bondKeys/" + p.id).toString();
		c.platforms.push_back(p);
	}
	return c;
}

inline void SaveCfg(const Cfg &c)
{
	QSettings s;
	QJsonObject o;
	o["host"] = c.host.trimmed();
	o["ssh_port"] = c.sshPort;
	o["user"] = c.user.trimmed();
	o["fingerprint"] = c.fingerprint;
	o["installed"] = c.installed;
	o["version"] = c.version;
	o["os"] = c.os;
	o["bond_port"] = c.bondPort;
	o["srt_port"] = c.srtPort;
	o["latency"] = c.latency;
	o["broadcast"] = c.broadcast;
	o["hold"] = c.hold;
	o["slate"] = c.slate;
	o["slate_title"] = c.slateTitle;
	o["slate_line"] = c.slateLine;
	o["slate_file"] = c.slateFile;
	o["slate_hash"] = c.slateHash;
	if (!c.bondIps.isEmpty())
		o["bond_ips"] = QJsonArray::fromStringList(c.bondIps);
	o["field_start"] = myobs::projfmt::StartModeKey(c.fieldStart);
	QJsonArray arr;
	QStringList ids;
	for (const PlatformCfg &p : c.platforms) {
		QJsonObject po;
		po["id"] = p.id;
		po["preset"] = p.preset;
		po["name"] = p.name;
		po["server"] = p.server;
		po["enabled"] = p.enabled;
		arr.append(po);
		s.setValue("bondKeys/" + p.id, p.key);
		ids << p.id;
	}
	o["platforms"] = arr;
	s.setValue("bond/config", QJsonDocument(o).toJson(QJsonDocument::Compact));
	s.setValue("bond/passphrase", c.passphrase);
	s.beginGroup("bondKeys"); /* keys of removed platforms go away too */
	for (const QString &k : s.childKeys())
		if (!ids.contains(k))
			s.remove(k);
	s.endGroup();
}

inline QString PlatformName(const PlatformCfg &p)
{
	return p.name.trimmed().isEmpty() ? TR("Bond", FindPreset(p.preset).name) : p.name.trimmed();
}

/* this MyOBS's key for the server (made by bondctl when missing) */
inline QString KeyFile()
{
	const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/bond";
	QDir().mkpath(dir);
	return dir + "/myobs_ed25519";
}

inline bond::Access ToAccess(const Cfg &c, const QString &password = {})
{
	bond::Access a;
	a.host = c.host.trimmed().toStdString();
	a.port = c.sshPort;
	a.user = c.user.trimmed().isEmpty() ? std::string("root") : c.user.trimmed().toStdString();
	a.password = password.toStdString();
	a.keyFile = QDir::toNativeSeparators(KeyFile()).toStdString();
	a.knownFingerprint = c.fingerprint.toStdString();
	return a;
}

/* the platforms the server sends to: those of «Стрим» - one list for both ways of going live (directly or
 * through the bonding server), «В эфир» = ticked. An «SRT (own server)» platform goes as a caller only (the
 * server calls the receiver; a listener or bonded one is this computer's own output). */
inline std::vector<PlatformCfg> StreamPlatforms()
{
	std::vector<PlatformCfg> out;
	for (const appstreams::PlatformCfg &sp : appstreams::LoadPlatforms()) {
		PlatformCfg p;
		p.id = sp.id;
		p.preset = "custom";
		p.name = sp.name.trimmed().isEmpty() ? TR("Stream", appstreams::FindPreset(sp.preset).name) : sp.name.trimmed();
		p.enabled = sp.enabled;
		if (sp.IsSrt()) {
			if (sp.srtMode != "caller" || sp.srtHost.trimmed().isEmpty())
				continue;
			QString u = appstreams::SrtUrl(sp);
			if (!sp.key.trimmed().isEmpty())
				u += (u.contains('?') ? "&" : "?") + QString("passphrase=") + QString::fromUtf8(QUrl::toPercentEncoding(sp.key.trimmed()));
			p.server = u;
			p.key = sp.srtStreamId.trimmed();
		} else {
			p.server = sp.server.trimmed();
			p.key = sp.key.trimmed();
		}
		out.push_back(p);
	}
	return out;
}

/* once: the platforms typed on «Бондинг» before (0.18.5) join «Стрим» - the same address and key only once */
inline void MovePlatformsToStream(const std::vector<PlatformCfg> &old)
{
	QSettings s;
	if (s.value("bond/platformsMoved", false).toBool())
		return;
	s.setValue("bond/platformsMoved", true);
	if (old.empty())
		return;
	std::vector<appstreams::PlatformCfg> list = appstreams::LoadPlatforms();
	bool added = false;
	for (const PlatformCfg &b : old) {
		if (b.server.trimmed().isEmpty())
			continue;
		const QString full = FullUrl(b.server, b.key);
		bool there = false;
		for (const appstreams::PlatformCfg &x : list)
			there = there || (!x.IsSrt() && FullUrl(x.server, x.key) == full);
		if (there)
			continue;
		appstreams::PlatformCfg n;
		n.id = appstreams::NewPlatformId();
		const QString pid = b.preset;
		n.preset = appstreams::FindPreset(pid).id == pid && pid != "srt" ? pid : QString("custom");
		n.name = PlatformName(b);
		n.server = b.server.trimmed();
		n.key = b.key.trimmed();
		n.enabled = b.enabled;
		list.push_back(n);
		added = true;
	}
	if (added)
		appstreams::SavePlatforms(list);
}

/* the slate: calm, no advertising - the viewer is asked to stay («we will be right back»), not told that something
 * broke. The operator's own picture when given (filled to the frame), else a dark blue picture with two lines. */
inline QString SlateTitle(const Cfg &c)
{
	return c.slateTitle.trimmed().isEmpty() ? TR("Bond", "We'll be right back") : c.slateTitle.trimmed();
}
inline QString SlateLine(const Cfg &c)
{
	return c.slateLine.trimmed().isEmpty() ? TR("Bond", "The broadcast will continue in a moment — stay with us") : c.slateLine.trimmed();
}
inline QImage SlateImage(const Cfg &c, int w, int h)
{
	QImage img(w, h, QImage::Format_RGB32);
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	QImage own;
	if (!c.slateFile.isEmpty() && own.load(c.slateFile) && !own.isNull()) {
		p.fillRect(img.rect(), Qt::black);
		const QImage sc = own.scaled(w, h, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
		p.drawImage((w - sc.width()) / 2, (h - sc.height()) / 2, sc);
		return img;
	}
	QLinearGradient g(0, 0, 0, h);
	g.setColorAt(0.0, QColor("#0d1626"));
	g.setColorAt(1.0, QColor("#05080f"));
	p.fillRect(img.rect(), g);
	QRadialGradient glow(QPointF(w * 0.5, h * 0.45), w * 0.45);
	glow.setColorAt(0.0, QColor(60, 110, 190, 70));
	glow.setColorAt(1.0, QColor(60, 110, 190, 0));
	p.fillRect(img.rect(), glow);
	/* three soft dots under the words: «a moment» */
	for (int i = 0; i < 3; i++) {
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(255, 255, 255, 90 + i * 50));
		const double r = h * 0.009;
		p.drawEllipse(QPointF(w * 0.5 + (i - 1) * r * 4.0, h * 0.66), r, r);
	}
	QFont big("Segoe UI");
	big.setPixelSize(std::max(12, h / 12));
	big.setWeight(QFont::DemiBold);
	p.setFont(big);
	p.setPen(QColor("#f2f4f7"));
	p.drawText(QRect(w / 12, (int)(h * 0.34), w * 10 / 12, h / 7), Qt::AlignCenter | Qt::TextWordWrap, SlateTitle(c));
	QFont sub("Segoe UI"); /* (not «small»: a macro of Windows' headers) */
	sub.setPixelSize(std::max(10, h / 30));
	p.setFont(sub);
	p.setPen(QColor("#aeb8c8"));
	p.drawText(QRect(w / 10, (int)(h * 0.50), w * 8 / 10, h / 8), Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, SlateLine(c));
	return img;
}
inline QByteArray SlatePng(const Cfg &c, int w, int h)
{
	QByteArray png;
	QBuffer b(&png);
	b.open(QIODevice::WriteOnly);
	SlateImage(c, w, h).save(&b, "PNG");
	return png;
}

inline bond::Settings ToSettings(const Cfg &c)
{
	bond::Settings s;
	s.bondPort = c.bondPort;
	s.srtPort = c.srtPort;
	s.passphrase = c.passphrase.toStdString();
	s.broadcast = c.broadcast;
	/* the held stream: the project's picture at the stream's bitrate (Settings → Stream) */
	s.hold = c.hold;
	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi) && ovi.output_width && ovi.output_height && ovi.fps_num && ovi.fps_den) {
		s.holdW = (int)ovi.output_width & ~1;
		s.holdH = (int)ovi.output_height & ~1;
		s.holdFpsNum = (int)ovi.fps_num;
		s.holdFpsDen = (int)ovi.fps_den;
	}
	s.holdKbps = (int)std::clamp<uint32_t>(appstreams::LoadStreamSettings().video.kbps, 500, 20000);
	s.slate = c.hold && c.slate;
	for (const PlatformCfg &p : c.platforms) {
		if (p.server.trimmed().isEmpty())
			continue;
		bond::Platform bp;
		bp.id = p.id.toStdString();
		bp.name = PlatformName(p).toStdString();
		bp.url = FullUrl(p.server, p.key).toStdString();
		bp.enabled = p.enabled;
		s.platforms.push_back(bp);
	}
	return s;
}

/* ---- bondctl's English texts (install steps, errors) in the interface language ---- */

/* the fixed texts (lupdate sees them here) */
inline const std::vector<const char *> &BondFixedTexts()
{
	static const std::vector<const char *> t = {
		QT_TRANSLATE_NOOP("Bond", "Connecting"),
		QT_TRANSLATE_NOOP("Bond", "Checking the server"),
		QT_TRANSLATE_NOOP("Bond", "Waiting for the server's own updates to finish"),
		QT_TRANSLATE_NOOP("Bond", "Installing FFmpeg"),
		QT_TRANSLATE_NOOP("Bond", "Downloading MediaMTX"),
		QT_TRANSLATE_NOOP("Bond", "Uploading the bonding program"),
		QT_TRANSLATE_NOOP("Bond", "Starting the services"),
		QT_TRANSLATE_NOOP("Bond", "Checking that it works"),
		QT_TRANSLATE_NOOP("Bond", "Done"),
		QT_TRANSLATE_NOOP("Bond", "Cancelled"),
		QT_TRANSLATE_NOOP("Bond", "Not connected"),
		QT_TRANSLATE_NOOP("Bond", "No server address"),
		QT_TRANSLATE_NOOP("Bond", "Out of memory"),
		QT_TRANSLATE_NOOP("Bond", "The SSH library could not start"),
		QT_TRANSLATE_NOOP("Bond", "The server sent no host key"),
		QT_TRANSLATE_NOOP("Bond", "The server's host key could not be read"),
		QT_TRANSLATE_NOOP("Bond", "The command ended without an exit code"),
		QT_TRANSLATE_NOOP("Bond", "No key file for this MyOBS"),
		QT_TRANSLATE_NOOP("Bond", "A key for this MyOBS could not be made"),
		QT_TRANSLATE_NOOP("Bond", "The key of this MyOBS could not be saved"),
		QT_TRANSLATE_NOOP("Bond", "The public key of this MyOBS could not be read"),
		QT_TRANSLATE_NOOP("Bond", "The bonding server is not installed"),
		QT_TRANSLATE_NOOP("Bond", "The bonding server stopped updating its state"),
		QT_TRANSLATE_NOOP("Bond", "The bonding server's state could not be read"),
		QT_TRANSLATE_NOOP("Bond", "The server does not run systemd; the MyOBS bonding server needs it"),
		QT_TRANSLATE_NOOP("Bond", "The server is still installing its own updates after 15 minutes; try again later"),
		QT_TRANSLATE_NOOP("Bond", "The SRT passphrase must be 10 to 79 characters long"),
		QT_TRANSLATE_NOOP("Bond", "The ports must be between 1 and 65535"),
		QT_TRANSLATE_NOOP("Bond", "The bonding port and the SRT port must differ"),
		QT_TRANSLATE_NOOP("Bond", "Ports 9997 and 8554 are taken by the server's own services"),
	};
	return t;
}

/* texts with a part of the server's own: %1… */
inline const std::vector<const char *> &BondTemplates()
{
	static const std::vector<const char *> t = {
		QT_TRANSLATE_NOOP("Bond", "Cannot connect to %1:%2 (%3)"),
		QT_TRANSLATE_NOOP("Bond", "The server stopped answering (%1)"),
		QT_TRANSLATE_NOOP("Bond", "The bonding server is not running (service %1)"),
		QT_TRANSLATE_NOOP("Bond", "The bonding server is not running (%1)"),
		QT_TRANSLATE_NOOP("Bond", "The server did not finish in %1 s"),
		QT_TRANSLATE_NOOP("Bond", "The user «%1» cannot act as root: give the password of a user with sudo, or sign in as root"),
		QT_TRANSLATE_NOOP("Bond", "The server refused the sign-in of «%1» (wrong password?)"),
		QT_TRANSLATE_NOOP("Bond", "The server refused the key of this MyOBS for «%1»; sign in with the password once"),
		QT_TRANSLATE_NOOP("Bond", "The key file of this MyOBS is damaged (%1)"),
		QT_TRANSLATE_NOOP("Bond", "The key of this MyOBS could not be saved (%1)"),
		QT_TRANSLATE_NOOP("Bond", "The upload arrived damaged (%1 of %2 bytes)"),
		QT_TRANSLATE_NOOP("Bond", "The server's host key has changed (remembered %1, the server now shows %2). If the server was reinstalled, forget its old key in MyOBS; otherwise someone may be in the middle of the connection. Nothing was sent."),
		QT_TRANSLATE_NOOP("Bond", "The server runs %1; the MyOBS bonding server needs Ubuntu 22.04 or newer or Debian 12 or newer"),
		QT_TRANSLATE_NOOP("Bond", "The server's CPU type %1 is not supported (x86-64 and ARM64 are)"),
		QT_TRANSLATE_NOOP("Bond", "The server files of MyOBS are missing (%1)"),
		QT_TRANSLATE_NOOP("Bond", "The server could not be checked: %1"),
		QT_TRANSLATE_NOOP("Bond", "The key of this MyOBS could not be added on the server: %1"),
		QT_TRANSLATE_NOOP("Bond", "The settings could not be written on the server: %1"),
		QT_TRANSLATE_NOOP("Bond", "The bonding program could not be installed: %1"),
		QT_TRANSLATE_NOOP("Bond", "The services could not be started: %1"),
		QT_TRANSLATE_NOOP("Bond", "The bonding server could not be removed: %1"),
	};
	return t;
}

inline QString BondText(const QString &text)
{
	if (text.isEmpty())
		return text;
	const QByteArray utf8 = text.toUtf8();
	const QString direct = QCoreApplication::translate("Bond", utf8.constData());
	if (direct != text || i18n::Current() == "en")
		return direct;
	for (const char *t : BondTemplates()) {
		QString pattern = QRegularExpression::escape(QString::fromUtf8(t));
		pattern.replace(QRegularExpression("%(\\d)"), "(.+?)");
		const QRegularExpressionMatch m = QRegularExpression("^" + pattern + "$", QRegularExpression::DotMatchesEverythingOption).match(text);
		if (!m.hasMatch())
			continue;
		const QString out = QCoreApplication::translate("Bond", t);
		QStringList caps;
		for (int i = 1; i <= m.lastCapturedIndex(); i++)
			caps << BondText(m.captured(i));
		switch (caps.size()) {
		case 1:
			return out.arg(caps[0]);
		case 2:
			return out.arg(caps[0], caps[1]);
		case 3:
			return out.arg(caps[0], caps[1], caps[2]);
		default:
			return out;
		}
	}
	return text;
}

/* ---- the field output: an SRT output in the mode «bond» to the server (outputs_ui.hpp SrtControl) ---- */

inline const char *kFieldId = "bond-server";

/* the SRT output of this computer to the server, from bondctl's FieldAddress; false without a server */
inline bool FieldCfg(const Cfg &c, outputsui::SrtCfg &out)
{
	if (c.host.trimmed().isEmpty() || c.passphrase.isEmpty())
		return false;
	const QUrl u(QString::fromStdString(bond::FieldAddress(c.host.trimmed().toStdString(), ToSettings(c), c.latency)));
	const QUrlQuery q(u);
	out = outputsui::SrtCfg();
	out.id = kFieldId;
	out.name = TR("Bond", "Bonding server");
	out.feed = "program";
	out.bus = 0;
	out.mode = "bond";
	out.host = u.host().isEmpty() ? c.host.trimmed() : u.host();
	out.port = u.port(c.bondPort);
	int latency = c.latency;
	if (q.hasQueryItem("latency")) {
		const qint64 l = q.queryItemValue("latency").toLongLong();
		latency = (int)(l < 100000 ? l : l / 1000); /* ms, or FFmpeg's µs (20 ms = 20000 µs … 20 s = 20000 ms: µs from 100000) */
	}
	out.latency = std::clamp(latency, 20, 20000);
	out.streamId = q.queryItemValue("streamid", QUrl::FullyDecoded);
	out.passphrase = q.hasQueryItem("passphrase") ? q.queryItemValue("passphrase", QUrl::FullyDecoded) : c.passphrase;
	out.bondIps = c.bondIps;
	out.start = c.fieldStart;
	/* the bitrate follows the connections: on for bonding (below what they carry, the picture stays whole) */
	out.adaptive = true;
	return true;
}

/* ---- what the settings tab needs from the main window ---- */

struct Hooks {
	std::function<bool(const QString &name, obs_data_t *settings)> addSrtInput; // «+ SRT» input made here
	std::function<QStringList()> inputNames;
	std::function<std::vector<obs_source_t *>()> inputs; // the project's inputs (not referenced)
};

inline Hooks &Hk()
{
	static Hooks h;
	return h;
}

/* ---- a worker thread: blocking bondctl calls in order ---- */

class Worker {
public:
	Worker() : thread_([this]() { Run(); }) {}
	~Worker() { Stop(); }
	Worker(const Worker &) = delete;
	Worker &operator=(const Worker &) = delete;

	void Post(std::function<void()> job)
	{
		{
			std::lock_guard<std::mutex> l(m_);
			if (stop_)
				return;
			jobs_.push_back(std::move(job));
		}
		cv_.notify_one();
	}

	/* the queued jobs are dropped; the running one ends first */
	void Stop()
	{
		{
			std::lock_guard<std::mutex> l(m_);
			stop_ = true;
			jobs_.clear();
		}
		cv_.notify_all();
		if (thread_.joinable())
			thread_.join();
	}

private:
	void Run()
	{
		for (;;) {
			std::function<void()> job;
			{
				std::unique_lock<std::mutex> l(m_);
				cv_.wait(l, [this]() { return stop_ || !jobs_.empty(); });
				if (stop_)
					return;
				job = std::move(jobs_.front());
				jobs_.pop_front();
			}
			job();
		}
	}

	std::mutex m_;
	std::condition_variable cv_;
	std::deque<std::function<void()>> jobs_;
	bool stop_ = false;
	std::thread thread_; /* last: starts after the rest is made */
};

/* ---- the server: settings, state, install / apply / remove, the state every 2 s ---- */

class Control {
public:
	enum class Action { None, Installing, Removing, Checking };

	Control() : obj_(new QObject())
	{
		bond::SetServerFilesDir(QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + "/bond-server").toStdString());
		cfg_ = LoadCfg();
		MovePlatformsToStream(cfg_.platforms);
		cfg_.platforms = StreamPlatforms();
		timer_ = new QTimer(obj_.get());
		QObject::connect(timer_, &QTimer::timeout, obj_.get(), [this]() { Tick(); });
		timer_->start(2000);
	}

	~Control()
	{
		cancel_ = true;
		timer_->stop();
		cmd_.Stop();
		poll_.Stop();
		/* obj_ goes after the workers: results still queued to it are dropped with it */
	}

	Control(const Control &) = delete;
	Control &operator=(const Control &) = delete;

	const Cfg &Config() const { return cfg_; }
	/* the settings changed on the page: kept; the platforms reach an installed server a moment later */
	void SetConfig(const Cfg &c0, bool applyToServer)
	{
		Cfg c = c0;
		if (!demo_)
			c.platforms = StreamPlatforms(); /* the list is «Стрим»'s */
		const bool hostChanged = c.host.trimmed() != cfg_.host.trimmed() || c.sshPort != cfg_.sshPort || c.user.trimmed() != cfg_.user.trimmed();
		cfg_ = c;
		if (hostChanged) { /* another server: its key, its state */
			cfg_.fingerprint.clear();
			cfg_.slateHash.clear();
			cfg_.installed = false;
			cfg_.version.clear();
			cfg_.os.clear();
			state_ = bond::ServerState();
			haveState_ = false;
		}
		Store();
		if (applyToServer)
			ApplySoon();
		Notify();
	}

	const bond::ServerState &State() const { return state_; }
	bool HaveState() const { return haveState_; }
	Action Busy() const { return action_; }
	QString Step() const { return step_; }
	double Progress() const { return progress_; }
	QString Message() const { return message_; }
	bool MessageIsError() const { return messageError_; }
	QString Log() const { return log_; }
	bool Demo() const { return demo_; }

	/* the server runs another version than this MyOBS brings */
	bool NeedsUpdate() const
	{
		const QString shipped = QString::fromUtf8(bond::ShippedVersion());
		if (haveState_ && state_.running && !state_.version.empty())
			return QString::fromStdString(state_.version) != shipped;
		return cfg_.installed && !cfg_.version.isEmpty() && cfg_.version != shipped;
	}

	/* a function called (interface thread) whenever something changed; gone with its owner */
	void Watch(QObject *owner, std::function<void()> f) { watchers_.push_back({QPointer<QObject>(owner), std::move(f)}); }

	/* the tab is in sight: the state every 2 s */
	void SetPageVisible(bool visible)
	{
		pageVisible_ = std::max(0, pageVisible_ + (visible ? 1 : -1));
		if (visible)
			Poll();
	}

	void Install(const QString &password)
	{
		if (action_ != Action::None || demo_)
			return;
		if (cfg_.host.trimmed().isEmpty()) {
			Say(TR("Bond", "Type the server address first."), true);
			return;
		}
		if (cfg_.passphrase.isEmpty())
			cfg_.passphrase = QString::fromStdString(bond::NewPassphrase());
		Store();
		cancel_ = false;
		action_ = Action::Installing;
		step_ = TR("Bond", "Connecting to the server…");
		progress_ = 0;
		log_.clear();
		Say({}, false);
		retryPassword_ = password; /* in memory only: «a new server on the same address» installs again with it */
		keyChanged_ = false;
		const bond::Access a = ToAccess(cfg_, password);
		const bond::Settings s = ToSettings(cfg_);
		cmd_.Post([this, a, s]() {
			const bond::InstallResult r = bond::Install(
				a, s,
				[this](const std::string &step, double f) {
					const QString text = QString::fromStdString(step);
					QMetaObject::invokeMethod(obj_.get(), [this, text, f]() {
						step_ = BondText(text);
						progress_ = std::clamp(f, 0.0, 1.0);
						Notify();
					}, Qt::QueuedConnection);
				},
				&cancel_);
			QMetaObject::invokeMethod(obj_.get(), [this, r]() { Installed(r); }, Qt::QueuedConnection);
		});
		Notify();
	}

	void CancelInstall()
	{
		if (action_ == Action::Installing) {
			cancel_ = true;
			step_ = TR("Bond", "Stopping…");
			Notify();
		}
	}

	void Remove()
	{
		if (action_ != Action::None || demo_ || cfg_.host.trimmed().isEmpty())
			return;
		action_ = Action::Removing;
		step_ = TR("Bond", "Removing MyOBS from the server…");
		Say({}, false);
		const bond::Access a = ToAccess(cfg_);
		cmd_.Post([this, a]() {
			std::string error;
			const bool ok = bond::Uninstall(a, &error);
			const QString e = QString::fromStdString(error);
			QMetaObject::invokeMethod(obj_.get(), [this, ok, e]() {
				action_ = Action::None;
				step_.clear();
				if (ok) {
					cfg_.installed = false;
					cfg_.version.clear();
					cfg_.broadcast = false;
					state_ = bond::ServerState();
					haveState_ = false;
					Store();
					Say(TR("Bond", "MyOBS is removed from the server."), false);
				} else {
					Say(TR("Bond", "Could not remove: %1").arg(BondText(e)), true);
				}
				Notify();
			}, Qt::QueuedConnection);
		});
		Notify();
	}

	/* «Save the server journal…»: the server's journal (a line a minute, every event), its status and the
	 * services' last messages into a text file on this computer */
	void SaveJournal(const QString &path)
	{
		if (demo_ || cfg_.host.trimmed().isEmpty())
			return;
		Say(TR("Bond", "Reading the server journal…"), false);
		Notify();
		const bond::Access a = ToAccess(cfg_);
		const QString host = cfg_.host.trimmed();
		cmd_.Post([this, a, path, host]() {
			std::string text, error;
			const bool ok = bond::FetchJournal(a, &text, &error);
			bool written = false;
			if (ok) {
				QFile f(path);
				if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
					const QByteArray head = QString("MyOBS %1 - bonding server %2 - journal saved %3\n\n")
									.arg(QCoreApplication::applicationVersion(), host,
									     QDateTime::currentDateTime().toString(Qt::ISODate))
									.toUtf8();
					written = f.write(head) == head.size() && f.write(text.data(), (qint64)text.size()) == (qint64)text.size();
				}
			}
			const QString e = QString::fromStdString(error);
			QMetaObject::invokeMethod(obj_.get(), [this, ok, written, e, path]() {
				if (!ok)
					Say(TR("Bond", "Could not read the journal: %1").arg(BondText(e)), true);
				else if (!written)
					Say(TR("Bond", "Could not write the file %1").arg(QDir::toNativeSeparators(path)), true);
				else
					Say(TR("Bond", "The server journal is saved: %1").arg(QDir::toNativeSeparators(path)), false);
				Notify();
			}, Qt::QueuedConnection);
		});
	}

	/* «Проверить»: the state now, also of a server not installed from here (with the password typed) */
	void Check(const QString &password = {})
	{
		if (action_ != Action::None || demo_ || cfg_.host.trimmed().isEmpty())
			return;
		checking_ = true;
		Say(TR("Bond", "Checking…"), false);
		Notify();
		Poll(true, password);
	}

	/* the platforms and «on air» to the server now */
	void Apply()
	{
		if (applyTimer_)
			applyTimer_->stop();
		if (demo_ || !cfg_.installed || cfg_.host.trimmed().isEmpty())
			return;
		const bond::Access a = ToAccess(cfg_);
		bond::Settings s = ToSettings(cfg_);
		/* the slate goes to the server only when it is new there (its text, picture or the project's size changed) */
		QString slateHash;
		if (s.slate) {
			const QByteArray png = SlatePng(cfg_, s.holdW, s.holdH);
			slateHash = QString::fromLatin1(QCryptographicHash::hash(png, QCryptographicHash::Sha1).toHex());
			if (slateHash != cfg_.slateHash)
				s.slatePng = png.toStdString();
		}
		applying_++;
		cmd_.Post([this, a, s, slateHash]() {
			std::string error;
			const bool ok = bond::Apply(a, s, &error);
			const QString e = QString::fromStdString(error);
			QMetaObject::invokeMethod(obj_.get(), [this, ok, e, slateHash, sent = !s.slatePng.empty()]() {
				applying_ = std::max(0, applying_ - 1);
				if (ok && sent) {
					cfg_.slateHash = slateHash;
					Store();
				}
				if (!ok)
					Say(TR("Bond", "The server did not take the settings: %1").arg(BondText(e)), true);
				else if (messageError_)
					Say({}, false);
				Poll();
				Notify();
			}, Qt::QueuedConnection);
		});
	}

	/* the install met another key on this address (keyChanged): «it is a new server» - forget the old key and
	 * install again with the password typed for that install; false if there is none to retry with */
	bool KeyChanged() const { return keyChanged_; }
	void DismissKeyChanged() { keyChanged_ = false; }
	bool InstallAsNewServer()
	{
		if (!keyChanged_)
			return false;
		keyChanged_ = false;
		cfg_.fingerprint.clear(); /* the new server's key is remembered by the next install */
		cfg_.installed = false;
		cfg_.version.clear();
		Store();
		if (retryPassword_.isEmpty()) { /* the install went with the key: a new server needs its password */
			Notify();
			return false;
		}
		Install(retryPassword_);
		return true;
	}

	/* the studio inputs taking the stream from the bonding server (made with «Take the stream into this
	 * MyOBS», marked bond_studio; older ones known by the passphrase) follow a new server address */
	int UpdateStudioInputs()
	{
		if (!Hk().inputs || cfg_.host.trimmed().isEmpty() || cfg_.passphrase.isEmpty())
			return 0;
		const QUrl u(QString::fromStdString(bond::StudioAddress(cfg_.host.trimmed().toStdString(), ToSettings(cfg_), cfg_.latency)));
		const QUrlQuery q(u);
		const QByteArray host = (u.host().isEmpty() ? cfg_.host.trimmed() : u.host()).toUtf8();
		const QByteArray pass = cfg_.passphrase.toUtf8();
		int n = 0;
		for (obs_source_t *src : Hk().inputs()) {
			if (!src || std::string(obs_source_get_unversioned_id(src)) != "myobs_net")
				continue;
			OBSDataAutoRelease cur = obs_source_get_settings(src);
			const bool ours = obs_data_get_bool(cur, "bond_studio") ||
					  (QByteArray(obs_data_get_string(cur, "passphrase")) == pass && pass.size() >= 10);
			if (!ours)
				continue;
			if (QByteArray(obs_data_get_string(cur, "host")) == host && obs_data_get_int(cur, "port") == u.port(cfg_.srtPort))
				continue;
			OBSDataAutoRelease upd = obs_data_create();
			obs_data_set_string(upd, "host", host.constData());
			obs_data_set_int(upd, "port", u.port(cfg_.srtPort));
			obs_data_set_string(upd, "passphrase", pass.constData());
			obs_data_set_string(upd, "streamid", q.queryItemValue("streamid", QUrl::FullyDecoded).toUtf8().constData());
			obs_data_set_bool(upd, "bond_studio", true);
			obs_source_update(src, upd);
			blog(LOG_INFO, "[MyOBS Bond] the studio input «%s» follows the new server", obs_source_get_name(src));
			n++;
		}
		return n;
	}

	/* the server was set up again (a new host key): the next contact remembers the new key */
	void ForgetKey()
	{
		if (demo_)
			return;
		cfg_.fingerprint.clear();
		Store();
		Say(TR("Bond", "The old server key is forgotten. Press «Check» or «Update server»."), false);
		Notify();
	}

	/* «Начать трансляцию на платформы» / «Остановить»; false without an installed server */
	bool SetBroadcast(bool on)
	{
		if (!cfg_.installed && !demo_)
			return false;
		cfg_.broadcast = on;
		Store();
		Apply();
		Notify();
		return true;
	}
	bool Broadcast() const { return cfg_.broadcast; }

	/* one platform on / off by its id or name (1 on, 0 off, 2 toggle); false when there is none */
	bool SetPlatform(const QString &idOrName, int state)
	{
		/* the list is «Стрим»'s: its «В эфир» */
		std::vector<appstreams::PlatformCfg> list = appstreams::LoadPlatforms();
		for (appstreams::PlatformCfg &p : list) {
			const QString name = p.name.trimmed().isEmpty() ? TR("Stream", appstreams::FindPreset(p.preset).name) : p.name.trimmed();
			if (p.id == idOrName || name.compare(idOrName.trimmed(), Qt::CaseInsensitive) == 0) {
				p.enabled = state == 2 ? !p.enabled : state == 1;
				appstreams::SavePlatforms(list);
				SyncPlatforms();
				Apply();
				return true;
			}
		}
		return false;
	}

	/* ---- the field output (this computer → the server) ---- */

	bool FieldOn() const { return outputsui::Srt() && outputsui::Srt()->IsOn(kFieldId); }

	bool StartField(QString *error)
	{
		outputsui::SrtCfg c;
		if (!FieldCfg(cfg_, c)) {
			if (error)
				*error = TR("Bond", "Install the server first.");
			return false;
		}
		if (!outputsui::Srt()) {
			if (error)
				*error = TR("Bond", "The SRT outputs are not ready yet.");
			return false;
		}
		const bool ok = outputsui::Srt()->StartCfg(c, error);
		Poll();
		Notify();
		return ok;
	}

	void StopField()
	{
		if (outputsui::Srt())
			outputsui::Srt()->Stop(kFieldId);
		Notify();
	}

	const myobs::StreamStatus *FieldStatus()
	{
		fieldStatus_ = outputsui::Srt() ? outputsui::Srt()->Status() : std::vector<myobs::StreamStatus>();
		return outputsui::FindStream(fieldStatus_, kFieldId);
	}

	/* ---- demo (screenshots): a live server without any network ---- */
	void InjectDemo(const Cfg &c, const bond::ServerState &s)
	{
		demo_ = true;
		cfg_ = c;
		state_ = s;
		haveState_ = true;
		Notify();
	}

private:
	struct Watcher {
		QPointer<QObject> owner;
		std::function<void()> f;
	};

	void Store()
	{
		if (!demo_)
			SaveCfg(cfg_);
	}

	void Say(const QString &text, bool error)
	{
		message_ = text;
		messageError_ = error;
	}

	void Notify()
	{
		watchers_.erase(std::remove_if(watchers_.begin(), watchers_.end(), [](const Watcher &w) { return !w.owner; }), watchers_.end());
		const std::vector<Watcher> now = watchers_; /* a watcher may add another */
		for (const Watcher &w : now)
			if (w.owner && w.f)
				w.f();
	}

	/* edits of the platforms: to the server a moment after the last one */
	void ApplySoon()
	{
		if (demo_ || !cfg_.installed)
			return;
		if (!applyTimer_) {
			applyTimer_ = std::make_unique<QTimer>();
			applyTimer_->setSingleShot(true);
			QObject::connect(applyTimer_.get(), &QTimer::timeout, obj_.get(), [this]() { Apply(); });
		}
		applyTimer_->start(1200);
	}

	void Installed(const bond::InstallResult &r)
	{
		action_ = Action::None;
		step_.clear();
		log_ = QString::fromStdString(r.log);
		/* the server's key is remembered only from an install that went through: a refused one (another key on
		 * this address) must not replace the remembered key by itself */
		if (r.ok && !r.fingerprint.empty())
			cfg_.fingerprint = QString::fromStdString(r.fingerprint);
		keyChanged_ = !r.ok && !cancel_ && r.error.rfind("The server's host key has changed", 0) == 0;
		if (r.ok) {
			retryPassword_.clear();
			cfg_.slateHash.clear(); /* a new server (or files): the slate goes there with the next settings */
			cfg_.installed = true;
			ApplySoon();
			cfg_.version = QString::fromUtf8(bond::ShippedVersion());
			cfg_.os = QString::fromStdString(r.os);
			progress_ = 1;
			const int moved = UpdateStudioInputs();
			Say(moved ? TR("Bond", "The server is ready. The studio input now takes the stream from the new server.")
				  : TR("Bond", "The server is ready."),
			    false);
		} else {
			Say(cancel_ ? TR("Bond", "The install was stopped.") : TR("Bond", "The install did not finish: %1").arg(BondText(QString::fromStdString(r.error))), true);
		}
		Store();
		Poll();
		Notify();
	}

	bool Wanted() const { return pageVisible_ > 0 || cfg_.broadcast || FieldOn(); }

	void Tick()
	{
		SyncPlatforms();
		if (Wanted())
			Poll();
	}

	/* «Стрим» is the list: an edit there (a platform added, its key, «В эфир») reaches the server a moment later */
	void SyncPlatforms()
	{
		if (demo_)
			return;
		std::vector<PlatformCfg> now = StreamPlatforms();
		auto sig = [](const std::vector<PlatformCfg> &v) {
			QString t;
			for (const PlatformCfg &p : v)
				t += p.id + '\x1f' + p.name + '\x1f' + p.server + '\x1f' + p.key + '\x1f' + (p.enabled ? "1" : "0") + '\x1e';
			return t;
		};
		if (sig(now) == sig(cfg_.platforms))
			return;
		cfg_.platforms = std::move(now);
		ApplySoon();
		Notify();
	}

	void Poll(bool force = false, const QString &password = {})
	{
		if (demo_ || polling_ || action_ != Action::None || cfg_.host.trimmed().isEmpty())
			return;
		if (!force && !cfg_.installed)
			return;
		polling_ = true;
		const bond::Access a = ToAccess(cfg_, password);
		poll_.Post([this, a]() {
			const bond::ServerState st = session_.Status(a);
			QMetaObject::invokeMethod(obj_.get(), [this, st]() {
				polling_ = false;
				if (action_ == Action::Removing)
					return;
				state_ = st;
				haveState_ = true;
				if (st.running && !cfg_.installed) { /* installed before (another start, another computer with this key) */
					cfg_.installed = true;
					cfg_.version = QString::fromStdString(st.version);
					Store();
				}
				if (checking_) {
					checking_ = false;
					Say(st.running ? TR("Bond", "The server answers.") : st.reachable ? TR("Bond", "The server answers, but MyOBS does not run on it.")
										: TR("Bond", "No answer from the server."),
					    !st.running);
				}
				Notify();
			}, Qt::QueuedConnection);
		});
	}

	std::unique_ptr<QObject> obj_; /* results come back to it (interface thread) */
	QTimer *timer_ = nullptr;
	std::unique_ptr<QTimer> applyTimer_;
	Cfg cfg_;
	bond::ServerState state_;
	bool haveState_ = false;
	Action action_ = Action::None;
	QString step_, message_, log_;
	bool messageError_ = false;
	double progress_ = 0;
	bool cancel_ = false; /* read by bondctl::Install on the worker */
	bool keyChanged_ = false;   /* the last install met another key on this address */
	QString retryPassword_;     /* the password of the last install, in memory only, until it succeeds */
	bool polling_ = false, checking_ = false, demo_ = false;
	int applying_ = 0, pageVisible_ = 0;
	std::vector<Watcher> watchers_;
	std::vector<myobs::StreamStatus> fieldStatus_;
	bond::Session session_; /* used on the poll worker only */
	Worker poll_, cmd_;     /* stopped in ~Control before the rest */
};

inline Control *&Ptr()
{
	static Control *p = nullptr;
	return p;
}


/* ---- texts ---- */

inline QString Duration(long long sec)
{
	sec = std::max(0LL, sec);
	if (sec >= 3600)
		return QString("%1:%2:%3").arg(sec / 3600).arg((sec / 60) % 60, 2, 10, QChar('0')).arg(sec % 60, 2, 10, QChar('0'));
	return QString("%1:%2").arg(sec / 60, 2, 10, QChar('0')).arg(sec % 60, 2, 10, QChar('0'));
}

inline QString Uptime(long long sec)
{
	if (sec >= 86400)
		return TR("Bond", "%1 d %2 h").arg(sec / 86400).arg((sec / 3600) % 24);
	if (sec >= 3600)
		return TR("Bond", "%1 h %2 min").arg(sec / 3600).arg((sec / 60) % 60);
	return TR("Bond", "%1 min").arg(std::max(0LL, sec / 60));
}

/* the server sends the platforms a stream, but hardly anything of it came whole through the connections: the
 * platform gets a broken picture or nothing (the connections cannot carry the bitrate) - not «live» */
inline bool Starved(const bond::ServerState &st)
{
	return st.streamKbps < 300 || (st.bondKbps > 0 && st.streamKbps * 2 < st.bondKbps);
}

/* the state of one platform on the server, with its colour; starved: see Starved */
inline QString PlatformStateText(const bond::PlatformState *s, bool enabled, QString *color, bool starved = false)
{
	QString c = "#8a8f97", t;
	if (!enabled || !s || s->state == "off")
		t = enabled ? TR("Bond", "ready") : TR("Bond", "off");
	else if (s->state == "waiting")
		t = TR("Bond", "waiting for the stream"), c = "#e0b31e";
	else if (s->state == "connecting")
		t = TR("Bond", "connecting…"), c = "#e0b31e";
	else if (s->state == "live" && starved)
		t = TR("Bond", "the stream hardly reaches the server — lower the bitrate (Settings → Stream)"), c = "#e07b1e";
	else if (s->state == "live")
		t = TR("Bond", "● live %1").arg(Duration(s->liveSeconds)), c = "#3ec46d";
	else if (s->state == "retrying") {
		t = TR("Bond", "trying again");
		if (!s->error.empty())
			t += " — " + BondText(QString::fromStdString(s->error));
		c = "#e07b1e";
	} else
		t = QString::fromStdString(s->state);
	if (color)
		*color = c;
	return t;
}

/* ---- «● Эфир · бондинг» on the main window: the whole chain with one button ---- */

/* start: this computer's sending to the server, then the platforms (the server starts them once the stream is
 * there); false with the reason when there is no installed server or the sending did not start */
inline bool LiveStart(QString *error)
{
	Control *c = Ptr();
	if (!c || (!c->Config().installed && !c->Demo())) {
		if (error)
			*error = TR("Bond", "Install the server first: Settings → Bonding → «Install server».");
		return false;
	}
	bool anyPlatform = false;
	for (const PlatformCfg &p : c->Config().platforms)
		anyPlatform = anyPlatform || p.enabled;
	if (!anyPlatform) {
		if (error)
			*error = TR("Bond", "No platform is marked «Go live»: add YouTube and the others in Settings → Stream.");
		return false;
	}
	if (!c->FieldOn() && !c->StartField(error))
		return false;
	return c->SetBroadcast(true);
}

inline void LiveStop()
{
	if (Control *c = Ptr()) {
		c->SetBroadcast(false);
		c->StopField();
	}
}

inline bool LiveRunning()
{
	const Control *c = Ptr();
	return c && (c->Broadcast() || const_cast<Control *>(c)->FieldOn());
}

/* the button: "" off, "connecting" (sending, the platforms not live yet), "on" (every ticked platform gets the
 * stream), "trouble" (a platform retries, the stream hardly reaches the server, a connection is silent) */
inline void LiveStatus(QString &state, QString &tail, QString &tip)
{
	state.clear();
	tail.clear();
	tip.clear();
	Control *c = Ptr();
	if (!c || !LiveRunning())
		return;
	const bond::ServerState &st = c->State();
	QStringList lines;
	if (const myobs::StreamStatus *f = c->FieldStatus())
		lines << TR("Bond", "This computer sends %1 kbit/s").arg((int)f->kbps);
	else if (c->FieldOn())
		lines << TR("Bond", "This computer: starting to send…");
	else
		lines << TR("Bond", "This computer does not send (another one may)");
	int enabled = 0, live = 0, bad = 0, longest = 0;
	QStringList names;
	const bool starved = c->HaveState() && Starved(st);
	if (c->HaveState()) {
		lines << (st.streamReady ? TR("Bond", "Server: %1 kbit/s over %2 connection(s)").arg(st.streamKbps).arg((int)st.links.size())
					 : TR("Bond", "Server: no stream yet"));
		if (starved && st.streamReady)
			lines << TR("Bond", "The stream hardly reaches the server whole — lower the bitrate (Settings → Stream)");
	}
	for (const PlatformCfg &p : c->Config().platforms) {
		if (!p.enabled)
			continue;
		enabled++;
		const bond::PlatformState *ps = nullptr;
		for (const bond::PlatformState &x : st.platforms)
			if (QString::fromStdString(x.id) == p.id)
				ps = &x;
		const bool ok = ps && ps->state == "live" && !starved;
		live += ok ? 1 : 0;
		bad += ps && ps->state == "retrying" ? 1 : 0;
		if (ok)
			longest = std::max(longest, ps->liveSeconds);
		names << PlatformName(p) + (ok ? QString::fromUtf8(" \u2713") : ps && ps->state == "retrying" ? QString::fromUtf8(" \u26A0") : QString(" …"));
	}
	if (!names.isEmpty())
		lines << names.join(" · ");
	const bool held = c->HaveState() && st.holdOn && st.holdRunning && !st.holdLive && st.holdCount > 0;
	if (held)
		lines << TR("Bond", "The stream is away: the platforms get the last frame for %1 s").arg(st.holdHeldMs / 1000);
	if (held)
		state = "trouble", tail = TR("Bond", "frozen %1 s").arg(st.holdHeldMs / 1000);
	else if (!c->Broadcast())
		state = "connecting", tail = TR("Bond", "to the server");
	else if (enabled > 0 && live == enabled)
		state = "on", tail = Duration(longest);
	else if (bad > 0 || (starved && st.streamReady))
		state = "trouble", tail = QString("%1/%2").arg(live).arg(enabled);
	else
		state = "connecting", tail = TR("Bond", "connecting");
	tip = lines.join("\n");
}

/* «Аналитика»: the bonding chain, a row each (this computer's sending and its connections, the server, the held
 * stream, every platform): what the Bonding tab shows, without opening the settings */
struct AnalyticsRow {
	QString name, state, frames, missed, detail;
	QColor color;
};
inline std::vector<AnalyticsRow> AnalyticsRows()
{
	std::vector<AnalyticsRow> rows;
	Control *c = Ptr();
	if (!c || (!c->Config().installed && !c->Demo()))
		return rows;
	const QColor good("#3ec46d"), warn("#e0b31e"), bad("#e0312b");
	const bool sending = c->FieldOn();
	if (const myobs::StreamStatus *f = c->FieldStatus()) {
		QString d = TR("Bond", "%1 kbit/s").arg((int)f->kbps);
		if (f->adaptive && f->targetKbps)
			d += TR("Bond", " · bitrate now %1 (%2…%3)").arg(f->targetKbps).arg(f->minKbps).arg(f->maxKbps);
		d += TR("Bond", " · delay (buffer) %1 ms").arg(c->Config().latency);
		rows.push_back({TR("Bond", "Bonding: sending to the server"), i18n::TrCore(std::string(myobs::StreamStateText(f->state))), "—", "—", d,
				f->state == myobs::StreamState::Live ? good : warn});
		for (const myobs::BondLinkStatus &l : f->links) {
			const QString name = QString::fromStdString(l.name.empty() ? l.ip : l.name);
			QString st, det;
			QColor col = good;
			if (!l.error.empty())
				st = TR("Stream", "not connected"), col = bad;
			else if (!l.up)
				st = TR("Stream", "no answer from the server"), col = warn;
			else if (l.stalled)
				st = TR("Bond", "silent"), col = warn;
			else
				st = TR("Stream", "%1 Mbit/s").arg(l.kbps / 1000.0, 0, 'f', 1);
			const double pct = appstreams::LostPercent(name.toStdString(), l.lost, l.kbps);
			if (l.rttMs >= 0)
				det += TR("Bond", "round trip %1 ms").arg(l.rttMs);
			if (pct >= 0)
				det += (det.isEmpty() ? QString() : " · ") + TR("Bond", "lost %1% (last seconds)").arg(pct, 0, 'f', 1);
			if (l.stalls)
				det += (det.isEmpty() ? QString() : " · ") + TR("Stream", " · went silent %1×").arg(l.stalls).mid(3);
			if (pct >= 10 && col == good)
				col = warn;
			rows.push_back({"   " + name, st, "—", pct >= 0 ? QString("%1%").arg(pct, 0, 'f', 1) : QString("—"), det, col});
		}
	} else if (!sending) {
		rows.push_back({TR("Bond", "Bonding: sending to the server"), TR("Outputs", "stopped"), "—", "—", QString(), QColor()});
	}
	if (!c->HaveState())
		return rows;
	const bond::ServerState &st = c->State();
	if (!st.running) {
		rows.push_back({TR("Bond", "Bonding server"), TR("Bond", "Not reachable"), "—", "—", BondText(QString::fromStdString(st.error)), bad});
		return rows;
	}
	const bool starved = Starved(st);
	rows.push_back({TR("Bond", "Bonding server"), st.streamReady ? TR("Bond", "%1 kbit/s").arg(st.streamKbps) : TR("Bond", "Server: no stream yet"), "—", "—",
			TR("Bond", "%1 connection(s), %2 kbit/s arriving with the repeats").arg((int)st.links.size()).arg(st.bondKbps) +
				(starved && st.streamReady ? " · " + TR("Bond", "the stream hardly reaches the server — lower the bitrate (Settings → Stream)") : QString()),
			!st.streamReady ? warn : starved ? bad : good});
	if (st.holdOn && st.holdRunning) {
		const bool held = !st.holdLive && st.holdCount > 0;
		rows.push_back({TR("Bond", "Bonding: keep through drops"),
				held ? TR("Bond", "frozen %1 s").arg(st.holdHeldMs / 1000) : st.holdSlow ? TR("Bond", "too slow") : TR("Bond", "holds"), "—",
				QString::number(st.holdCount),
				st.holdSlow ? TR("Bond", "The server cannot encode fast enough (%1 ms behind): take a server with more CPU or lower the bitrate").arg(st.holdLagMs)
					    : TR("Bond", "The server holds the broadcast (drops so far: %1)").arg(st.holdCount),
				held || st.holdSlow ? warn : good});
	}
	for (const PlatformCfg &p : c->Config().platforms) {
		if (!p.enabled)
			continue;
		const bond::PlatformState *ps = nullptr;
		for (const bond::PlatformState &x : st.platforms)
			if (QString::fromStdString(x.id) == p.id)
				ps = &x;
		QString color;
		const QString t = PlatformStateText(ps, true, &color, starved);
		rows.push_back({TR("Bond", "Bonding → %1").arg(PlatformName(p)), c->Broadcast() ? t : TR("Bond", "ready"), "—",
				ps ? QString::number(ps->restarts) : QString("—"), ps && !ps->error.empty() ? BondText(QString::fromStdString(ps->error)) : QString(),
				c->Broadcast() ? QColor(color) : QColor()});
	}
	return rows;
}

/* ---- the settings tab ---- */

class BondPage : public QWidget {
public:
	explicit BondPage(QWidget *parent) : QWidget(parent)
	{
		setObjectName("bondPage");
		auto *v = new QVBoxLayout(this);
		v->addWidget(Note(TR("Bond", "A rented server on the internet takes the program from this computer over all its connections at once and sends it on to the platforms. The studio can take the stream from it too."), this));
		if (!Ptr()) {
			v->addStretch(1);
			return;
		}
		cfg_ = Ptr()->Config();
		BuildServer(v);
		BuildConnections(v);
		BuildPlatforms(v);
		BuildBroadcast(v);
		BuildField(v);
		BuildStudio(v);
		v->addStretch(1);
		Ptr()->Watch(this, [this]() { Refresh(); });
		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this]() {
			if (bond_ && bond_->Ips() != cfg_.bondIps) { /* a connection ticked */
				cfg_.bondIps = bond_->Ips();
				Push(false);
			}
			Refresh();
		});
		timer->start(1000);
		Refresh();
	}

	~BondPage() override
	{
		if (Ptr() && shown_)
			Ptr()->SetPageVisible(false);
	}

	/* «ОК» / «Применить» of the settings window: what is typed is kept */
	void Save()
	{
		if (Ptr() && !Ptr()->Demo())
			Push(false);
	}

	int LivePlatformRows() const
	{
		int n = 0;
		for (const Row &r : rows_)
			n += r.frame && r.state->property("live").toBool() ? 1 : 0;
		return n;
	}
	int ServerLinkCount() const { return links_ ? links_->property("count").toInt() : 0; }

protected:
	void showEvent(QShowEvent *e) override
	{
		QWidget::showEvent(e);
		if (Ptr() && !shown_) {
			shown_ = true;
			Ptr()->SetPageVisible(true);
		}
	}
	void hideEvent(QHideEvent *e) override
	{
		QWidget::hideEvent(e);
		if (Ptr() && shown_) {
			shown_ = false;
			Ptr()->SetPageVisible(false);
		}
	}

private:
	struct Row {
		QString id, preset;
		QPointer<QFrame> frame;
		QCheckBox *on = nullptr;
		QLineEdit *name = nullptr, *server = nullptr, *key = nullptr;
		QLabel *state = nullptr;
	};

	static QLabel *Note(const QString &text, QWidget *parent)
	{
		auto *l = new QLabel(text, parent);
		l->setWordWrap(true);
		l->setObjectName("settingsNote");
		return l;
	}
	static QLabel *Text(const QString &text, QWidget *parent)
	{
		auto *l = new QLabel(text, parent);
		l->setWordWrap(true);
		l->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
		return l;
	}
	static QPushButton *Button(const QString &text, const char *object, QWidget *parent)
	{
		auto *b = new QPushButton(text, parent);
		b->setObjectName(object);
		b->setAutoDefault(false);
		return b;
	}
	/* a card: a frame with its title */
	QGridLayout *Card(QVBoxLayout *v, const char *object, const QString &title)
	{
		auto *frame = new QFrame(this);
		frame->setObjectName(object);
		frame->setStyleSheet(QString("QFrame#%1 { border: 1px solid #33373e; background: #202328; }").arg(object));
		auto *g = new QGridLayout(frame);
		g->setColumnStretch(1, 1);
		auto *t = new QLabel("<b>" + title.toHtmlEscaped() + "</b>", frame);
		t->setWordWrap(true);
		g->addWidget(t, 0, 0, 1, 3);
		v->addWidget(frame);
		return g;
	}
	/* a row of buttons that wraps onto a second line instead of cutting a text */
	static QWidget *ButtonRow(const std::vector<QPushButton *> &buttons, QWidget *parent)
	{
		auto *w = new QWidget(parent);
		auto *g = new QGridLayout(w);
		g->setContentsMargins(0, 0, 0, 0);
		int col = 0;
		for (QPushButton *b : buttons) {
			b->setParent(w);
			b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
			g->addWidget(b, 0, col++);
		}
		g->setColumnStretch(col, 1);
		return w;
	}

	/* ---- 1. the server ---- */
	void BuildServer(QVBoxLayout *v)
	{
		QGridLayout *g = Card(v, "bondServerCard", TR("Bond", "Server"));
		QWidget *f = g->parentWidget();
		int r = 1;
		host_ = new QLineEdit(cfg_.host, f);
		host_->setObjectName("bondHost");
		host_->setPlaceholderText(TR("Bond", "the IP address the hosting company sent, e.g. 203.0.113.10"));
		g->addWidget(Text(TR("Bond", "Server address"), f), r, 0);
		g->addWidget(host_, r++, 1, 1, 2);

		auto *loginRow = new QWidget(f);
		auto *ll = new QHBoxLayout(loginRow);
		ll->setContentsMargins(0, 0, 0, 0);
		user_ = new QLineEdit(cfg_.user, loginRow);
		user_->setObjectName("bondUser");
		sshPort_ = new QSpinBox(loginRow);
		sshPort_->setObjectName("bondSshPort");
		sshPort_->setRange(1, 65535);
		sshPort_->setValue(cfg_.sshPort);
		ll->addWidget(user_, 2);
		ll->addWidget(new QLabel(TR("Bond", "SSH port"), loginRow));
		ll->addWidget(sshPort_, 1);
		g->addWidget(Text(TR("Bond", "User"), f), r, 0);
		g->addWidget(loginRow, r++, 1, 1, 2);

		password_ = new QLineEdit(f);
		password_->setObjectName("bondPassword");
		password_->setEchoMode(QLineEdit::Password);
		password_->setPlaceholderText(TR("Bond", "only for the first install"));
		g->addWidget(Text(TR("Bond", "Password"), f), r, 0);
		g->addWidget(password_, r++, 1, 1, 2);
		g->addWidget(Note(TR("Bond", "The password is used only to install: then MyOBS signs in with its own key. The password is not saved."), f), r++, 1, 1, 2);
		g->addWidget(Note(TR("Bond", "A server for one broadcast: rent it by the hour before the show, delete it in the hosting panel after "
					     "(delete, not stop: a stopped server is usually still paid for). Next time type the new address and "
					     "password and press «Install server» — the old server's key is forgotten by itself, the platforms and "
					     "the studio input move to the new server."),
				  f),
			      r++, 1, 1, 2);

		install_ = Button(TR("Bond", "Install server"), "bondInstall", f);
		check_ = Button(TR("Bond", "Check"), "bondCheck", f);
		remove_ = Button(TR("Bond", "Remove from server"), "bondRemove", f);
		journal_ = Button(TR("Bond", "Save the server journal…"), "bondJournal", f);
		journal_->setToolTip(TR("Bond", "The server writes a line a minute and every event (platforms, connections, the stream, memory). "
						 "Saved to a text file on this computer - send it after a long broadcast."));
		g->addWidget(ButtonRow({install_, check_, remove_, journal_}, f), r++, 0, 1, 3);

		progressRow_ = new QWidget(f);
		auto *pl = new QGridLayout(progressRow_);
		pl->setContentsMargins(0, 0, 0, 0);
		progress_ = new QProgressBar(progressRow_);
		progress_->setRange(0, 1000);
		progress_->setTextVisible(false);
		cancel_ = Button(TR("Bond", "Cancel"), "bondCancel", progressRow_);
		step_ = Text(QString(), progressRow_);
		pl->addWidget(progress_, 0, 0);
		pl->addWidget(cancel_, 0, 1);
		pl->addWidget(step_, 1, 0, 1, 2);
		pl->setColumnStretch(0, 1);
		g->addWidget(progressRow_, r++, 0, 1, 3);
		progressRow_->hide();

		status_ = Text(QString(), f);
		status_->setObjectName("bondStatus");
		status_->setTextFormat(Qt::RichText);
		g->addWidget(status_, r++, 0, 1, 3);
		message_ = Text(QString(), f);
		message_->setObjectName("bondMessage");
		g->addWidget(message_, r++, 0, 1, 3);
		fingerprint_ = Note(QString(), f);
		fingerprint_->setObjectName("bondFingerprint");
		fingerprint_->setTextInteractionFlags(Qt::TextSelectableByMouse);
		forget_ = Button(TR("Bond", "Forget the key"), "bondForgetKey", f);
		forget_->setToolTip(TR("Bond", "Only when the server was set up again by the hosting company"));
		g->addWidget(fingerprint_, r, 0, 1, 2);
		g->addWidget(forget_, r++, 2, Qt::AlignTop);

		details_ = Button(TR("Bond", "Details ▸"), "bondDetails", f);
		details_->setCheckable(true);
		g->addWidget(ButtonRow({details_}, f), r++, 0, 1, 3);
		log_ = new QPlainTextEdit(f);
		log_->setObjectName("bondLog");
		log_->setReadOnly(true);
		log_->setMinimumHeight(140);
		log_->setStyleSheet("QPlainTextEdit { background: #15171a; color: #c9ccd1; border: 1px solid #33373e; font-family: Consolas, monospace; font-size: 11px; }");
		log_->hide();
		g->addWidget(log_, r++, 0, 1, 3);

		connect(host_, &QLineEdit::editingFinished, this, [this]() { ReadServer(); });
		connect(user_, &QLineEdit::editingFinished, this, [this]() { ReadServer(); });
		connect(sshPort_, &QSpinBox::editingFinished, this, [this]() { ReadServer(); });
		connect(install_, &QPushButton::clicked, this, [this]() {
			ReadServer();
			Ptr()->Install(password_->text());
			password_->clear(); /* never kept */
		});
		connect(cancel_, &QPushButton::clicked, this, []() { Ptr()->CancelInstall(); });
		connect(check_, &QPushButton::clicked, this, [this]() {
			ReadServer();
			Ptr()->Check(password_->text());
		});
		connect(journal_, &QPushButton::clicked, this, [this]() {
			ReadServer();
			const QString def = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
						    .filePath(QString("MyOBS-bonding-journal-%1.txt").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd_HH-mm")));
			const QString path = QFileDialog::getSaveFileName(this, TR("Bond", "Save the server journal"), def, "Text (*.txt)");
			if (!path.isEmpty())
				Ptr()->SaveJournal(path);
		});
		connect(remove_, &QPushButton::clicked, this, [this]() {
			ReadServer();
			if (QMessageBox::question(this, TR("Bond", "Remove from server"),
						  TR("Bond", "Remove the MyOBS bonding server from %1? The broadcast to the platforms stops; the server itself stays yours.").arg(cfg_.host.trimmed())) !=
			    QMessageBox::Yes)
				return;
			Ptr()->Remove();
		});
		connect(forget_, &QPushButton::clicked, this, [this]() {
			if (QMessageBox::question(this, TR("Bond", "Forget the key"),
						  TR("Bond", "Forget the remembered key of the server? Do it only when the server was set up again; otherwise a changed key may mean someone in the middle of the connection.")) ==
			    QMessageBox::Yes)
				Ptr()->ForgetKey();
		});
		connect(details_, &QPushButton::toggled, this, [this](bool on) {
			log_->setVisible(on);
			details_->setText(on ? TR("Bond", "Details ▾") : TR("Bond", "Details ▸"));
		});
	}

	/* the server fields typed: kept (another address forgets the old server's key and state) */
	void ReadServer()
	{
		Cfg c = Ptr()->Config();
		c.host = host_->text().trimmed();
		c.user = user_->text().trimmed().isEmpty() ? QString("root") : user_->text().trimmed();
		c.sshPort = sshPort_->value();
		ReadPlatforms(c);
		cfg_ = c;
		Ptr()->SetConfig(c, false);
		cfg_ = Ptr()->Config();
	}

	/* ---- 2. the connections of this computer, and those the server sees ---- */
	void BuildConnections(QVBoxLayout *v)
	{
		QGridLayout *g = Card(v, "bondLinksCard", TR("Bond", "Connections of this computer"));
		QWidget *f = g->parentWidget();
		bond_ = new appstreams::BondPicker(cfg_.bondIps, f);
		bond_->setObjectName("bondPicker");
		g->addWidget(bond_, 1, 0, 1, 3);
		g->addWidget(Text(TR("Bond", "The server receives now:"), f), 2, 0, 1, 3);
		links_ = Text(QString(), f);
		links_->setObjectName("bondServerLinks");
		links_->setTextFormat(Qt::RichText);
		g->addWidget(links_, 3, 0, 1, 3);
	}

	/* ---- 3. the platforms ---- */
	void BuildPlatforms(QVBoxLayout *v)
	{
		QGridLayout *g = Card(v, "bondPlatformsCard", TR("Bond", "Platforms"));
		QWidget *f = g->parentWidget();
		g->addWidget(Note(TR("Bond", "The platforms are those of the «Stream» tab marked «Go live» - one list for going live directly and through "
					     "the bonding server. The server sends the stream to each of them; the keys stay on this computer and on your server."),
				  f),
			     1, 0, 1, 3);
		auto *host = new QWidget(f);
		rowsBox_ = new QVBoxLayout(host);
		rowsBox_->setContentsMargins(0, 0, 0, 0);
		rowsBox_->setSpacing(6);
		g->addWidget(host, 2, 0, 1, 3);
		auto *add = Button(TR("Bond", "Platforms: the «Stream» tab…"), "bondAddPlatform", f);
		add->setToolTip(TR("Bond", "Add, remove and tick the platforms on the «Stream» tab"));
		connect(add, &QPushButton::clicked, this, [this]() {
			if (onOpenStream)
				onOpenStream();
		});
		g->addWidget(ButtonRow({add}, f), 3, 0, 1, 3);
		RebuildRows();
	}

	/* the rows: the platforms of «Стрим» (read only here), rebuilt when that list changes */
	void RebuildRows()
	{
		for (Row &x : rows_)
			if (x.frame)
				x.frame->deleteLater();
		rows_.clear();
		rowsFor_.clear();
		for (const PlatformCfg &p : cfg_.platforms) {
			AddRow(p);
			rowsFor_ += p.id + (p.enabled ? "1" : "0") + p.name + ";";
		}
		if (!noPlatforms_) {
			noPlatforms_ = Note(TR("Bond", "No platforms yet: add YouTube and the others on the «Stream» tab."), rowsBox_->parentWidget());
			rowsBox_->addWidget(noPlatforms_);
		}
		noPlatforms_->setVisible(cfg_.platforms.empty());
	}

	void AddRow(const PlatformCfg &p)
	{
		Row r;
		r.id = p.id;
		r.preset = p.preset;
		r.frame = new QFrame(rowsBox_->parentWidget());
		r.frame->setObjectName("bondPlatform");
		r.frame->setStyleSheet("QFrame#bondPlatform { border: 1px solid #2c3036; background: #1b1e22; }");
		auto *g = new QGridLayout(r.frame);
		g->setColumnStretch(1, 1);
		const Preset &pr = FindPreset(p.preset);
		r.on = new QCheckBox(r.frame);
		r.on->setChecked(p.enabled);
		r.on->setToolTip(TR("Bond", "Send to this platform"));
		r.name = new QLineEdit(PlatformName(p), r.frame);
		r.name->setObjectName("bondPlatformName");
		auto *del = Button(TR("Bond", "Delete"), "bondPlatformDelete", r.frame);
		/* read only: the list is «Стрим»'s */
		r.on->setEnabled(false);
		r.on->setToolTip(TR("Bond", "«Go live» of this platform on the «Stream» tab"));
		r.name->setReadOnly(true);
		del->setVisible(false);
		auto *top = new QHBoxLayout();
		top->addWidget(r.on);
		top->addWidget(r.name, 1);
		top->addWidget(del);
		g->addLayout(top, 0, 0, 1, 3);
		r.state = Text(QString(), r.frame);
		r.state->setObjectName("bondPlatformState");
		g->addWidget(r.state, 1, 0, 1, 3);
		r.server = new QLineEdit(p.server, r.frame);
		r.server->setObjectName("bondPlatformServer");
		r.server->setPlaceholderText(pr.placeholder);
		g->addWidget(Text(TR("Bond", "Server"), r.frame), 2, 0);
		g->addWidget(r.server, 2, 1, 1, 2);
		r.key = new QLineEdit(p.key, r.frame);
		r.key->setObjectName("bondPlatformKey");
		r.key->setEchoMode(QLineEdit::Password);
		r.key->setPlaceholderText(p.preset == "custom" ? TR("Bond", "may stay empty for SRT") : QString());
		auto *show = Button(TR("Bond", "Show"), "bondKeyShow", r.frame);
		show->setCheckable(true);
		g->addWidget(Text(TR("Bond", "Stream key"), r.frame), 3, 0);
		g->addWidget(r.key, 3, 1);
		g->addWidget(show, 3, 2);
		for (QWidget *w : std::initializer_list<QWidget *>{r.server, r.key, show})
			w->setVisible(false);
		for (int row = 2; row <= 3; row++)
			if (QLayoutItem *it = g->itemAtPosition(row, 0))
				if (it->widget())
					it->widget()->setVisible(false);
		rowsBox_->addWidget(r.frame);

		QLineEdit *key = r.key;
		connect(show, &QPushButton::toggled, this, [key, show](bool on) {
			key->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password);
			show->setText(on ? TR("Bond", "Hide") : TR("Bond", "Show"));
		});
		connect(r.on, &QCheckBox::clicked, this, [this]() { Push(true); });
		for (QLineEdit *e : {r.name, r.server, r.key})
			connect(e, &QLineEdit::editingFinished, this, [this]() { Push(true); });
		QPointer<QFrame> frame = r.frame;
		connect(del, &QPushButton::clicked, this, [this, frame]() {
			if (!frame)
				return;
			frame->hide();
			frame->deleteLater();
			for (Row &x : rows_)
				if (x.frame == frame)
					x.frame = nullptr;
			Push(true);
		});
		rows_.push_back(r);
	}

	void ReadPlatforms(Cfg &c) const
	{
		c.platforms.clear();
		for (const Row &r : rows_) {
			if (!r.frame)
				continue;
			PlatformCfg p;
			p.id = r.id;
			p.preset = r.preset;
			p.name = r.name->text().trimmed();
			p.server = r.server->text().trimmed();
			p.key = r.key->text().trimmed();
			p.enabled = r.on->isChecked();
			c.platforms.push_back(p);
		}
	}

	/* what is on the page → the settings (and to the server when it changed what it sends) */
	void Push(bool apply)
	{
		Cfg c = Ptr()->Config();
		c.host = host_->text().trimmed();
		c.user = user_->text().trimmed().isEmpty() ? QString("root") : user_->text().trimmed();
		c.sshPort = sshPort_->value();
		ReadPlatforms(c);
		if (bond_)
			c.bondIps = bond_->Ips();
		if (fieldStart_)
			c.fieldStart = (myobs::projfmt::StartMode)fieldStart_->currentData().toInt();
		if (latency_)
			c.latency = latency_->value();
		if (hold_)
			c.hold = hold_->isChecked();
		if (slate_) {
			c.slate = slate_->isChecked();
			c.slateTitle = slateTitle_->text().trimmed();
			c.slateLine = slateLine_->text().trimmed();
			c.slateFile = slateFile_;
		}
		Ptr()->SetConfig(c, apply);
		cfg_ = Ptr()->Config();
	}

	/* ---- 4. the broadcast to the platforms ---- */
	void BuildBroadcast(QVBoxLayout *v)
	{
		QGridLayout *g = Card(v, "bondBroadcastCard", TR("Bond", "Broadcast"));
		QWidget *f = g->parentWidget();
		broadcast_ = Button(TR("Bond", "Start broadcast to platforms"), "bondBroadcast", f);
		broadcast_->setMinimumHeight(40);
		broadcast_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		g->addWidget(broadcast_, 1, 0, 1, 3);
		stream_ = Text(QString(), f);
		stream_->setObjectName("bondStream");
		stream_->setTextFormat(Qt::RichText);
		g->addWidget(stream_, 2, 0, 1, 3);
		/* the platforms never lose the signal: the server encodes, a drop is the last frame with silence */
		hold_ = new QCheckBox(TR("Bond", "Keep the broadcast through drops: while the stream is away the platforms get the last frame and silence"), f);
		hold_->setObjectName("bondHold");
		hold_->setChecked(cfg_.hold);
		hold_->setToolTip(TR("Bond", "The platform's link stays the same however long the connections are silent; the live picture comes back by itself. "
					     "The server encodes the picture again: about one processor core at 1080p. "
					     "Off: the stream is copied as it comes, a drop breaks it on the platforms."));
		g->addWidget(hold_, 3, 0, 1, 3);
		holdState_ = Text(QString(), f);
		holdState_->setObjectName("bondHoldState");
		holdState_->setTextFormat(Qt::RichText);
		g->addWidget(holdState_, 4, 0, 1, 3);
		connect(hold_, &QCheckBox::toggled, this, [this]() {
			Push(true);
			if (slate_)
				SlatePreview();
		});
		/* the slate: after 3 s of the frozen frame, until the stream is back */
		slate_ = new QCheckBox(TR("Bond", "After 3 s a slate instead of the frozen frame"), f);
		slate_->setObjectName("bondSlate");
		slate_->setChecked(cfg_.slate);
		g->addWidget(slate_, 5, 0, 1, 3);
		slateTitle_ = new QLineEdit(cfg_.slateTitle, f);
		slateTitle_->setObjectName("bondSlateTitle");
		slateTitle_->setPlaceholderText(TR("Bond", "We'll be right back"));
		slateLine_ = new QLineEdit(cfg_.slateLine, f);
		slateLine_->setObjectName("bondSlateLine");
		slateLine_->setPlaceholderText(TR("Bond", "The broadcast will continue in a moment — stay with us"));
		g->addWidget(Text(TR("Bond", "Slate title"), f), 6, 0);
		g->addWidget(slateTitle_, 6, 1, 1, 2);
		g->addWidget(Text(TR("Bond", "Slate line"), f), 7, 0);
		g->addWidget(slateLine_, 7, 1, 1, 2);
		slatePreview_ = new QLabel(f);
		slatePreview_->setObjectName("bondSlatePreview");
		slatePreview_->setFixedSize(256, 144);
		slatePreview_->setStyleSheet("border: 1px solid #2c3036;");
		auto *own = Button(TR("Bond", "Own picture…"), "bondSlateOwn", f);
		own->setToolTip(TR("Bond", "A picture of your own (PNG or JPEG: your design, the show's logo); it fills the frame"));
		auto *plain = Button(TR("Bond", "The text slate"), "bondSlatePlain", f);
		plain->setToolTip(TR("Bond", "Back to the dark slate with the two lines above"));
		auto *side = new QVBoxLayout();
		side->addWidget(own);
		side->addWidget(plain);
		side->addStretch(1);
		g->addWidget(slatePreview_, 8, 0, 1, 2);
		g->addLayout(side, 8, 2);
		g->addWidget(Note(TR("Bond", "No advertising and no «error»: the viewers are asked to stay. The slate goes to the server with the settings; "
					     "the sound is silence."),
				  f),
			     9, 0, 1, 3);
		connect(slate_, &QCheckBox::toggled, this, [this]() {
			Push(true);
			SlatePreview();
		});
		for (QLineEdit *e : {slateTitle_, slateLine_})
			connect(e, &QLineEdit::editingFinished, this, [this]() {
				Push(true);
				SlatePreview();
			});
		connect(own, &QPushButton::clicked, this, [this]() {
			const QString file = QFileDialog::getOpenFileName(this, TR("Bond", "The slate picture"), QString(), TR("Bond", "Pictures (*.png *.jpg *.jpeg)"));
			if (file.isEmpty())
				return;
			slateFile_ = file;
			Push(true);
			SlatePreview();
		});
		connect(plain, &QPushButton::clicked, this, [this]() {
			slateFile_.clear();
			Push(true);
			SlatePreview();
		});
		slateFile_ = cfg_.slateFile;
		SlatePreview();
		connect(broadcast_, &QPushButton::clicked, this, [this]() {
			Push(false);
			Ptr()->SetBroadcast(!Ptr()->Broadcast());
		});
	}

	/* ---- 5. this computer → the server ---- */
	void BuildField(QVBoxLayout *v)
	{
		QGridLayout *g = Card(v, "bondFieldCard", TR("Bond", "Send the program to the server"));
		QWidget *f = g->parentWidget();
		field_ = Button(TR("Bond", "Start sending"), "bondField", f);
		fieldStart_ = new QComboBox(f);
		fieldStart_->setObjectName("bondFieldStart");
		fieldStart_->addItem(TR("Outputs", "By hand — the Start / Stop button"), (int)myobs::projfmt::StartMode::Manual);
		fieldStart_->addItem(TR("Outputs", "When MyOBS starts"), (int)myobs::projfmt::StartMode::WithProgram);
		fieldStart_->addItem(TR("Outputs", "Together with «● Live» (starts and stops with it)"), (int)myobs::projfmt::StartMode::WithLive);
		fieldStart_->addItem(TR("Outputs", "Together with «● Record» (starts and stops with it)"), (int)myobs::projfmt::StartMode::WithRecord);
		fieldStart_->setCurrentIndex(std::max(0, fieldStart_->findData((int)cfg_.fieldStart)));
		fieldStart_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		fieldStart_->setMinimumContentsLength(14);
		fieldStart_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		g->addWidget(ButtonRow({field_}, f), 1, 0, 1, 3);
		g->addWidget(Text(TR("Bond", "Start"), f), 2, 0);
		g->addWidget(fieldStart_, 2, 1, 1, 2);
		/* the buffer: how long a lost packet may take to come again over any connection */
		latency_ = new QSpinBox(f);
		latency_->setObjectName("bondLatency");
		latency_->setRange(120, 20000);
		latency_->setSingleStep(250);
		latency_->setSuffix(TR("Bond", " ms"));
		latency_->setValue(cfg_.latency);
		latency_->setToolTip(TR("Bond", "The picture comes this much later, but a packet lost on one connection has this long to come again over another. "
						  "Mobile internet: 3000–4000 ms; a bad one with drops of a few seconds: 8000–10000 ms (up to 20000). A total silence of all connections longer than about 4 s still breaks the stream. It applies at the next «Start sending»."));
		g->addWidget(Text(TR("Bond", "Delay (buffer)"), f), 3, 0);
		g->addWidget(latency_, 3, 1);
		latencyHint_ = Note(QString(), f);
		latencyHint_->setObjectName("bondLatencyHint");
		g->addWidget(latencyHint_, 3, 2);
		connect(latency_, &QSpinBox::valueChanged, this, [this]() { Push(false); });
		fieldState_ = Text(QString(), f);
		fieldState_->setObjectName("bondFieldState");
		fieldState_->setTextFormat(Qt::RichText);
		g->addWidget(fieldState_, 4, 0, 1, 3);
		g->addWidget(Note(TR("Bond", "The program in the quality of «Stream», over the connections ticked above. It also shows in «Analytics»."), f), 5, 0, 1, 3);
		connect(fieldStart_, &QComboBox::activated, this, [this]() { Push(false); });
		connect(field_, &QPushButton::clicked, this, [this]() {
			Push(false);
			if (Ptr()->FieldOn()) {
				Ptr()->StopField();
			} else {
				QString e;
				if (!Ptr()->StartField(&e))
					fieldError_ = e;
				else
					fieldError_.clear();
			}
			Refresh();
		});
	}

	/* ---- 6. the studio takes the stream from the server ---- */
	void BuildStudio(QVBoxLayout *v)
	{
		QGridLayout *g = Card(v, "bondStudioCard", TR("Bond", "Studio"));
		QWidget *f = g->parentWidget();
		g->addWidget(Note(TR("Bond", "The studio's MyOBS (with the same server here) or any SRT player takes the stream from the server."), f), 1, 0, 1, 3);
		take_ = Button(TR("Bond", "Take the stream into this MyOBS"), "bondTakeStream", f);
		take_->setToolTip(TR("Bond", "Adds an SRT input that reads the stream from the server"));
		copy_ = Button(TR("Bond", "Copy the address"), "bondCopyAddress", f);
		g->addWidget(ButtonRow({take_, copy_}, f), 2, 0, 1, 3);
		studio_ = Note(QString(), f);
		studio_->setObjectName("bondStudioAddress");
		studio_->setTextInteractionFlags(Qt::TextSelectableByMouse);
		g->addWidget(studio_, 3, 0, 1, 3);
		connect(copy_, &QPushButton::clicked, this, [this]() {
			const Cfg &c = Ptr()->Config();
			if (c.host.trimmed().isEmpty() || c.passphrase.isEmpty())
				return;
			QGuiApplication::clipboard()->setText(QString::fromStdString(bond::StudioAddress(c.host.trimmed().toStdString(), ToSettings(c), c.latency)));
		});
		connect(take_, &QPushButton::clicked, this, [this]() { TakeStream(); });
	}

	void TakeStream()
	{
		Push(false);
		const Cfg &c = Ptr()->Config();
		if (c.host.trimmed().isEmpty() || c.passphrase.isEmpty()) {
			QMessageBox::information(this, "MyOBS", TR("Bond", "Install the server first."));
			return;
		}
		if (!Hk().addSrtInput) {
			QMessageBox::information(this, "MyOBS", TR("Bond", "The inputs are not ready yet."));
			return;
		}
		const QUrl u(QString::fromStdString(bond::StudioAddress(c.host.trimmed().toStdString(), ToSettings(c), c.latency)));
		const QUrlQuery q(u);
		int latency = c.latency;
		if (q.hasQueryItem("latency")) {
			const qint64 l = q.queryItemValue("latency").toLongLong();
			latency = (int)(l < 100000 ? l : l / 1000);
		}
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_string(s, "proto", "srt");
		obs_data_set_string(s, "mode", "caller");
		obs_data_set_string(s, "host", (u.host().isEmpty() ? c.host.trimmed() : u.host()).toUtf8().constData());
		obs_data_set_int(s, "port", u.port(c.srtPort));
		obs_data_set_int(s, "latency", std::clamp(latency, 20, 20000));
		obs_data_set_string(s, "passphrase",
				    (q.hasQueryItem("passphrase") ? q.queryItemValue("passphrase", QUrl::FullyDecoded) : c.passphrase).toUtf8().constData());
		obs_data_set_string(s, "streamid", q.queryItemValue("streamid", QUrl::FullyDecoded).toUtf8().constData());
		obs_data_set_bool(s, "bond_studio", true); /* follows the server when its address changes */
		const QStringList names = Hk().inputNames ? Hk().inputNames() : QStringList();
		const QString base = TR("Bond", "Bonding server");
		QString name = base;
		for (int i = 2; names.contains(name); i++)
			name = QString("%1 %2").arg(base).arg(i);
		if (Hk().addSrtInput(name, s))
			QMessageBox::information(this, "MyOBS", TR("Bond", "The input «%1» is added: it shows the stream from the server.").arg(name));
	}

	/* ---- the state on the page ---- */
	void Refresh()
	{
		Control *ctl = Ptr();
		if (!ctl || !host_)
			return;
		/* the install met another key on the same address: most likely a new server got this address */
		if (ctl->KeyChanged() && isVisible() && !asking_) {
			asking_ = true;
			QTimer::singleShot(0, this, [this]() {
				Control *ctl = Ptr();
				if (!ctl || !ctl->KeyChanged()) {
					asking_ = false;
					return;
				}
				const auto answer = QMessageBox::question(
					this, TR("Bond", "Another server on this address"),
					TR("Bond", "The server at this address has another key than the one MyOBS remembers.\n\n"
						   "If you deleted the old server and the hosting company gave its address to a new one, press «Yes»: "
						   "MyOBS forgets the old key and installs on the new server.\n\n"
						   "If you did not change the server, press «No»: someone may be in the middle of the connection."));
				asking_ = false;
				if (answer == QMessageBox::Yes) {
					if (!ctl->InstallAsNewServer())
						QMessageBox::information(this, "MyOBS", TR("Bond", "Type the server's password and press «Install server»."));
				} else {
					ctl->DismissKeyChanged();
				}
			});
		}
		const Cfg &c = ctl->Config();
		const bond::ServerState &st = ctl->State();
		const bool busy = ctl->Busy() == Control::Action::Installing || ctl->Busy() == Control::Action::Removing;
		const bool hasHost = !c.host.trimmed().isEmpty();

		/* the server */
		install_->setText(c.installed ? TR("Bond", "Update server") : TR("Bond", "Install server"));
		install_->setEnabled(!busy && hasHost && !ctl->Demo());
		check_->setEnabled(!busy && hasHost && !ctl->Demo());
		remove_->setEnabled(!busy && hasHost && c.installed && !ctl->Demo());
		journal_->setEnabled(!busy && hasHost && c.installed && !ctl->Demo());
		for (QWidget *w : std::initializer_list<QWidget *>{host_, user_, sshPort_, password_})
			w->setEnabled(!busy);
		progressRow_->setVisible(busy);
		cancel_->setVisible(ctl->Busy() == Control::Action::Installing);
		progress_->setValue((int)(ctl->Progress() * 1000));
		step_->setText(ctl->Step());
		QString status;
		if (!hasHost)
			status = TR("Bond", "No server yet: type its address and press «Install server».");
		else if (!c.installed && !(ctl->HaveState() && st.running))
			status = TR("Bond", "MyOBS is not installed on this server yet.");
		else if (!ctl->HaveState())
			status = TR("Bond", "Installed (version %1). The state comes in a moment.").arg(c.version.toHtmlEscaped());
		else if (st.running) {
			status = QString("<span style='color:#3ec46d'>●</span> ") +
				 TR("Bond", "Running — version %1, for %2").arg(QString::fromStdString(st.version).toHtmlEscaped(), Uptime(st.uptimeS));
			if (!st.bondOk && !st.bondError.empty())
				status += "<br><span style='color:#e0312b'>" + TR("Bond", "Bonding does not work: %1").arg(BondText(QString::fromStdString(st.bondError)).toHtmlEscaped()) + "</span>";
		} else if (st.reachable)
			status = QString("<span style='color:#e0b31e'>●</span> ") + TR("Bond", "The server answers, but MyOBS does not run on it.") +
				 (st.error.empty() ? QString() : " " + BondText(QString::fromStdString(st.error)).toHtmlEscaped());
		else
			status = QString("<span style='color:#e0312b'>●</span> ") + TR("Bond", "Not reachable") +
				 (st.error.empty() ? QString() : " — " + BondText(QString::fromStdString(st.error)).toHtmlEscaped());
		if (ctl->NeedsUpdate())
			status += "<br><span style='color:#e07b1e'>" + TR("Bond", "This MyOBS brings version %1: press «Update server».").arg(QString::fromUtf8(bond::ShippedVersion()).toHtmlEscaped()) + "</span>";
		SetText(status_, status);
		SetText(message_, ctl->Message());
		message_->setStyleSheet(ctl->MessageIsError() ? "color:#e0312b" : "color:#3ec46d");
		message_->setVisible(!ctl->Message().isEmpty());
		SetText(fingerprint_, c.fingerprint.isEmpty() ? QString() : TR("Bond", "Server key: %1").arg(c.fingerprint) + (c.os.isEmpty() ? QString() : " · " + c.os));
		fingerprint_->setVisible(!c.fingerprint.isEmpty());
		forget_->setVisible(!c.fingerprint.isEmpty());
		forget_->setEnabled(!busy && !ctl->Demo());
		const QString log = ctl->Log();
		details_->setVisible(!log.isEmpty());
		if (log_->toPlainText() != log)
			log_->setPlainText(log);
		if (log.isEmpty())
			log_->hide();

		/* the connections the server sees */
		QString links;
		int count = 0;
		if (ctl->HaveState() && st.running)
			for (const bond::LinkState &l : st.links) {
				const bool idle = l.idleMs > 3000;
				links += QString("%1<span style='color:%2'>●</span> %3 — %4")
						 .arg(links.isEmpty() ? QString() : QString("<br>"), idle ? "#e0b31e" : "#3ec46d",
						      QString::fromStdString(l.address).toHtmlEscaped(), TR("Bond", "%1 kbit/s").arg(l.kbps));
				count++;
			}
		if (links.isEmpty())
			links = "<span style='color:#8a8f97'>" + TR("Bond", "nothing yet") + "</span>";
		links_->setProperty("count", count);
		SetText(links_, links);

		/* the platforms (the list of «Стрим»: rebuilt when it changed there) */
		{
			cfg_ = Ptr()->Config();
			QString sig;
			for (const PlatformCfg &p : cfg_.platforms)
				sig += p.id + (p.enabled ? "1" : "0") + p.name + ";";
			if (sig != rowsFor_)
				RebuildRows();
		}
		for (Row &r : rows_) {
			if (!r.frame)
				continue;
			for (const PlatformCfg &p : c.platforms) /* a command (bond/platform) may have switched it */
				if (p.id == r.id && p.enabled != r.on->isChecked()) {
					const QSignalBlocker block(r.on);
					r.on->setChecked(p.enabled);
				}
			const bond::PlatformState *ps = nullptr;
			if (ctl->HaveState())
				for (const bond::PlatformState &x : st.platforms)
					if (QString::fromStdString(x.id) == r.id)
						ps = &x;
			QString color;
			QString t = PlatformStateText(ps, r.on->isChecked(), &color, ctl->HaveState() && Starved(st));
			if (!c.broadcast && r.on->isChecked() && (!ps || ps->state == "off" || ps->state == "waiting"))
				t = TR("Bond", "ready"), color = "#8a8f97";
			r.state->setProperty("live", ps && ps->state == "live" && !(ctl->HaveState() && Starved(st)));
			r.state->setStyleSheet("color:" + color);
			SetText(r.state, t);
		}

		/* the broadcast */
		const bool on = c.broadcast;
		broadcast_->setText(on ? TR("Bond", "Stop broadcast to platforms") : TR("Bond", "Start broadcast to platforms"));
		broadcast_->setStyleSheet(on ? "QPushButton { background: #7a1d18; border: 1px solid #e0312b; color: #fff; font-weight: bold; }"
					     : "QPushButton { background: #1f3d27; border: 1px solid #3fb950; color: #fff; font-weight: bold; }");
		broadcast_->setEnabled(!busy && (c.installed || ctl->Demo()));
		QString stream;
		if (!c.installed && !ctl->Demo())
			stream = TR("Bond", "Install the server first.");
		else if (!ctl->HaveState() || !st.running)
			stream = TR("Bond", "The state of the server is not known yet.");
		else if (st.streamReady)
			stream = QString("<span style='color:#3ec46d'>●</span> ") + TR("Bond", "The stream is on the server — %1 kbit/s").arg(st.streamKbps);
		else
			stream = QString("<span style='color:#e0b31e'>●</span> ") + TR("Bond", "No stream on the server yet: start «Send the program to the server» below.");
		SetText(stream_, stream);
		if (holdState_) {
			QString h;
			if (ctl->HaveState() && st.running && st.holdOn && st.holdRunning) {
				if (!st.holdLive && st.holdCount > 0)
					h = QString("<span style='color:#e07b1e'>● %1</span>").arg(TR("Bond", "The stream is away: the platforms get the last frame for %1 s").arg(st.holdHeldMs / 1000).toHtmlEscaped());
				else if (st.holdSlow)
					h = QString("<span style='color:#e0312b'>● %1</span>").arg(TR("Bond", "The server cannot encode fast enough (%1 ms behind): take a server with more CPU or lower the bitrate").arg(st.holdLagMs).toHtmlEscaped());
				else
					h = QString("<span style='color:#3ec46d'>●</span> ") + TR("Bond", "The server holds the broadcast (drops so far: %1)").arg(st.holdCount).toHtmlEscaped();
			} else if (ctl->HaveState() && st.running && c.hold && c.broadcast && !st.holdOn) {
				h = QString("<span style='color:#e0b31e'>● %1</span>").arg(TR("Bond", "The server does not hold the broadcast yet: press «Update server»").toHtmlEscaped());
			}
			SetText(holdState_, h);
		}

		/* this computer → the server */
		const bool fieldOn = ctl->FieldOn();
		field_->setText(fieldOn ? TR("Bond", "Stop sending") : TR("Bond", "Start sending"));
		field_->setEnabled(hasHost && !c.passphrase.isEmpty());
		QString fs;
		if (const myobs::StreamStatus *s = ctl->FieldStatus()) {
			QColor col;
			const QString t = outputsui::SrtStateText(s, &col);
			fs = QString("<span style='color:%1'>%2</span>").arg(col.name(), t.toHtmlEscaped()) + appstreams::BondLinksHtml(*s);
		} else {
			fs = "<span style='color:#8a8f97'>" + TR("Outputs", "stopped") + "</span>";
			if (!fieldError_.isEmpty())
				fs += " — <span style='color:#e0312b'>" + fieldError_.toHtmlEscaped() + "</span>";
		}
		SetText(fieldState_, fs);
		/* the buffer the connections need now: 4 round trips of the slowest one (a lost packet is asked for and
		 * sent again within it), at least 2 s for mobile internet */
		if (latencyHint_) {
			int slowest = -1;
			if (const myobs::StreamStatus *s = ctl->FieldStatus())
				for (const myobs::BondLinkStatus &l : s->links)
					if (l.up && l.rttMs > slowest)
						slowest = l.rttMs;
			QString hint;
			if (slowest > 0) {
				const int need = std::clamp(((slowest * 4 + 249) / 250) * 250, 1000, 20000);
				hint = need > latency_->value()
					       ? QString("<span style='color:#e07b1e'>%1</span>").arg(TR("Bond", "needed now: %1 ms (the slowest connection answers in %2 ms) — the picture may break").arg(need).arg(slowest).toHtmlEscaped())
					       : TR("Bond", "enough: the slowest connection answers in %1 ms").arg(slowest).toHtmlEscaped();
			}
			latencyHint_->setTextFormat(Qt::RichText);
			SetText(latencyHint_, hint);
		}

		/* the studio */
		take_->setEnabled(hasHost && !c.passphrase.isEmpty());
		copy_->setEnabled(hasHost && !c.passphrase.isEmpty());
		if (hasHost && !c.passphrase.isEmpty()) {
			QString addr = QString::fromStdString(bond::StudioAddress(c.host.trimmed().toStdString(), ToSettings(c), c.latency));
			addr.replace(c.passphrase, QString(8, QChar(0x2022))); /* the passphrase: «Copy the address» */
			SetText(studio_, addr);
		} else {
			SetText(studio_, QString());
		}
		studio_->setVisible(!studio_->text().isEmpty());
	}

	static void SetText(QLabel *l, const QString &t)
	{
		if (l->text() != t)
			l->setText(t);
	}

	Cfg cfg_;
	bool shown_ = false;
	QLineEdit *host_ = nullptr, *user_ = nullptr, *password_ = nullptr;
	bool asking_ = false; // the «another server on this address» question is open
	QSpinBox *sshPort_ = nullptr;
	QPushButton *forget_ = nullptr;
	QPushButton *install_ = nullptr, *check_ = nullptr, *remove_ = nullptr, *cancel_ = nullptr, *details_ = nullptr;
	QPushButton *journal_ = nullptr;
	QWidget *progressRow_ = nullptr;
	QProgressBar *progress_ = nullptr;
	QLabel *step_ = nullptr, *status_ = nullptr, *message_ = nullptr, *fingerprint_ = nullptr;
	QPlainTextEdit *log_ = nullptr;
	appstreams::BondPicker *bond_ = nullptr;
	QLabel *links_ = nullptr;
	QVBoxLayout *rowsBox_ = nullptr;
	std::vector<Row> rows_;
	QString rowsFor_;
	QLabel *noPlatforms_ = nullptr;

public:
	std::function<void()> onOpenStream; /* «Platforms: the «Stream» tab…» (the settings dialog switches tab) */

private:
	QPushButton *broadcast_ = nullptr;
	QLabel *stream_ = nullptr;
	QPushButton *field_ = nullptr;
	QComboBox *fieldStart_ = nullptr;
	QSpinBox *latency_ = nullptr;
	QCheckBox *hold_ = nullptr, *slate_ = nullptr;
	QLabel *holdState_ = nullptr, *slatePreview_ = nullptr;
	QLineEdit *slateTitle_ = nullptr, *slateLine_ = nullptr;
	QString slateFile_;
	void SlatePreview()
	{
		if (!slatePreview_)
			return;
		Cfg c = Ptr()->Config();
		c.slateTitle = slateTitle_->text();
		c.slateLine = slateLine_->text();
		c.slateFile = slateFile_;
		const QImage img = SlateImage(c, 1280, 720);
		slatePreview_->setPixmap(QPixmap::fromImage(img.scaled(slatePreview_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
		slatePreview_->setEnabled(slate_->isChecked() && hold_->isChecked());
		for (QWidget *w : std::initializer_list<QWidget *>{slate_, slateTitle_, slateLine_})
			w->setEnabled(hold_->isChecked());
	}
	QLabel *latencyHint_ = nullptr;
	QLabel *fieldState_ = nullptr;
	QString fieldError_;
	QPushButton *take_ = nullptr, *copy_ = nullptr;
	QLabel *studio_ = nullptr;
};

/* ---- commands (category «Выходы»): bond/start, bond/stop, bond/platform ---- */

inline int OnOffArg(const myobs::CommandArgs &a, size_t i)
{
	const QString t = QString::fromStdString(myobs::ArgText(a, i, "toggle")).trimmed().toLower();
	if (t == "on" || t == "1" || t == "true" || t == "вкл")
		return 1;
	if (t == "off" || t == "0" || t == "false" || t == "выкл")
		return 0;
	return 2;
}

inline void RegisterCommands()
{
	myobs::CommandBus &bus = myobs::Commands();
	bus.Register("bond/start", [](const myobs::CommandArgs &) { return Ptr() && Ptr()->SetBroadcast(true); });
	bus.Register("bond/stop", [](const myobs::CommandArgs &) { return Ptr() && Ptr()->SetBroadcast(false); });
	bus.Register("bond/platform", [](const myobs::CommandArgs &a) {
		if (!Ptr() || a.empty())
			return false;
		return Ptr()->SetPlatform(QString::fromStdString(a[0].text), OnOffArg(a, 1));
	});
}

/* the field output among the SRT outputs: it starts with MyOBS / «● Эфир» / «● Запись» as its «Start» says
 * (outputsui::AllSrt), without a card on «Выходы» */
inline void Install()
{
	outputsui::ExtraSrt() = []() {
		std::vector<outputsui::SrtCfg> out;
		outputsui::SrtCfg c;
		if (Ptr() && !Ptr()->Demo() && FieldCfg(Ptr()->Config(), c))
			out.push_back(c);
		return out;
	};
	RegisterCommands();
}

/* ---- demo (screenshots): a live server, three connections, two platforms on air; no network ---- */
inline void DemoInject()
{
	if (!Ptr())
		return;
	Cfg c;
	c.host = "203.0.113.10";
	c.fingerprint = "SHA256:q8Yd0n3pX2bQ7mJ1vT9cK4sR6wE5uH8aZ3fL0gN2iBo";
	c.installed = true;
	c.version = QString::fromUtf8(bond::ShippedVersion());
	c.os = "Ubuntu 24.04.1 LTS";
	c.passphrase = "DemoPassphrase0123456789abcdefgh";
	c.broadcast = true;
	auto plat = [](const char *id, const char *preset, const char *name, const char *server, const char *key, bool on) {
		PlatformCfg p;
		p.id = id;
		p.preset = preset;
		p.name = name;
		p.server = server;
		p.key = key;
		p.enabled = on;
		return p;
	};
	c.platforms = {plat("demo-yt", "youtube", "YouTube", "rtmp://a.rtmp.youtube.com/live2", "abcd-efgh-ijkl-mnop-qrst", true),
		       plat("demo-tw", "twitch", "Twitch", "rtmp://live.twitch.tv/app", "live_123456789_AbCdEfGhIjKlMn", true),
		       plat("demo-tg", "telegram", "Telegram", "rtmps://dc4-1.rtmp.t.me/s/", "1234567890:AbCdEfGhIjKl", false)};
	bond::ServerState s;
	s.reachable = s.running = true;
	s.version = bond::ShippedVersion();
	s.uptimeS = 3 * 3600 + 12 * 60;
	s.bondOk = true;
	s.links = {{"37.150.12.40:50211", 2140, 20}, {"95.56.201.7:41877", 1980, 40}, {"178.89.66.15:60312", 1630, 60}};
	s.bondKbps = 5750;
	s.streamReady = true;
	s.streamKbps = 5600;
	s.broadcast = true;
	auto ps = [](const char *id, const char *name, const char *addr, bool on, const char *state, int sec) {
		bond::PlatformState p;
		p.id = id;
		p.name = name;
		p.address = addr;
		p.enabled = on;
		p.state = state;
		p.liveSeconds = sec;
		return p;
	};
	s.platforms = {ps("demo-yt", "YouTube", "rtmp://a.rtmp.youtube.com/live2", true, "live", 12 * 60 + 34),
		       ps("demo-tw", "Twitch", "rtmp://live.twitch.tv/app", true, "live", 12 * 60 + 31),
		       ps("demo-tg", "Telegram", "rtmps://dc4-1.rtmp.t.me/s/", false, "off", 0)};
	Ptr()->InjectDemo(c, s);
}

} // namespace bondui
