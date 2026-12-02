/* Zoom in the program (vMix 27-like): the «Zoom» window (the app's credentials, sign-in to Zoom,
 * join / host a meeting, the return feed, participants, chat), the Zoom input's tile status and
 * menu (participant picker, sound, resolution), commands (category «Zoom») and trigger events.
 * Engine side: core/zoombridge.hpp, the bridge client: core/zoomclient.hpp, the bridge program and its
 * protocol: bridges/zoom (MIT). Setup for the operator: docs/ZOOM_SETUP.md.
 *
 * Kept on this computer only (QSettings, never in a project): the Meeting SDK app's Client ID and
 * Client Secret, the Zoom sign-in (refresh token) and meeting passwords - encrypted with Windows DPAPI
 * for the current Windows user. The project keeps the meeting number, display name, mode and the
 * return feed choice («zoom/...»). */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "audiobus.hpp"
#include "commands.hpp"
#include "project.hpp"
#include "switcher.hpp"
#include "titles.hpp"
#include "triggers.hpp"
#include "zoombridge.hpp"
#include "zoomclient.hpp"
#include "myobs_zoom_ipc.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>

#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#endif

#include <functional>
#include <memory>
#include <vector>

namespace zoomui {

namespace z = myobs::zoom;

/* ---------------------------------------------------------------------------------------------
 * Secrets on this computer (DPAPI)
 * ------------------------------------------------------------------------------------------- */

inline QByteArray Protect(const QByteArray &plain)
{
	if (plain.isEmpty())
		return {};
#ifdef _WIN32
	DATA_BLOB in{(DWORD)plain.size(), (BYTE *)plain.data()}, out{};
	if (!CryptProtectData(&in, L"MyOBS Zoom", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
		return {};
	QByteArray r((const char *)out.pbData, (int)out.cbData);
	LocalFree(out.pbData);
	return "dpapi:" + r.toBase64();
#else
	return "plain:" + plain.toBase64();
#endif
}

inline QByteArray Unprotect(const QByteArray &stored)
{
#ifdef _WIN32
	if (!stored.startsWith("dpapi:"))
		return {};
	const QByteArray data = QByteArray::fromBase64(stored.mid(6));
	DATA_BLOB in{(DWORD)data.size(), (BYTE *)data.data()}, out{};
	if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
		return {};
	QByteArray r((const char *)out.pbData, (int)out.cbData);
	LocalFree(out.pbData);
	return r;
#else
	return stored.startsWith("plain:") ? QByteArray::fromBase64(stored.mid(6)) : QByteArray();
#endif
}

inline QString Secret(const QString &key)
{
	return QString::fromUtf8(Unprotect(QSettings().value(key).toByteArray()));
}

inline void SetSecret(const QString &key, const QString &value)
{
	if (value.isEmpty())
		QSettings().remove(key);
	else
		QSettings().setValue(key, Protect(value.toUtf8()));
}

inline QString ClientId() { return Secret("zoom/clientId"); }
inline QString ClientSecret() { return Secret("zoom/clientSecret"); }

/* ---------------------------------------------------------------------------------------------
 * The bridge program
 * ------------------------------------------------------------------------------------------- */

inline QString RealBridge() { return QCoreApplication::applicationDirPath() + "/zoom/myobs-zoom-bridge.exe"; }
inline QString MockBridge() { return QCoreApplication::applicationDirPath() + "/myobs-zoom-bridge-mock.exe"; }
inline bool RealInstalled() { return QFileInfo::exists(RealBridge()); }
/* any bridge at all: the public build has none (the Zoom SDK's licence), «+ Zoom» is not offered there */
inline bool BridgeAvailable() { return RealInstalled() || QFileInfo::exists(MockBridge()); }
/* the test meeting (mock bridge): when the real bridge is not installed, or chosen */
inline bool UseMock() { return !RealInstalled() || QSettings().value("zoom/mock", false).toBool(); }

inline void Configure()
{
	const bool mock = UseMock();
	const QString exe = mock && !RealInstalled() ? MockBridge() : mock ? MockBridge() : RealBridge();
	const QString logDir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/logs";
	QDir().mkpath(logDir);
	z::Client::Get().Configure(QDir::toNativeSeparators(exe).toStdString(), mock,
				   QDir::toNativeSeparators(logDir + "/zoom-bridge.txt").toStdString());
}

inline void EnsureStarted()
{
	z::Client &c = z::Client::Get();
	if (c.Started())
		return;
	static bool logHooked = false;
	if (!logHooked) {
		logHooked = true;
		c.SetLog([](bool warning, const std::string &t) { blog(warning ? LOG_WARNING : LOG_INFO, "%s", t.c_str()); });
	}
	Configure();
	c.SetCredentials(ClientId().toStdString(), ClientSecret().toStdString());
	c.Start();
}

/* restart with another bridge (real / test meeting) */
inline void Restart()
{
	z::Client &c = z::Client::Get();
	const bool wanted = c.WantsMeeting();
	const z::JoinSettings j = c.LastJoin();
	c.Stop();
	EnsureStarted();
	if (wanted)
		c.Join(j);
}

/* ---------------------------------------------------------------------------------------------
 * Texts
 * ------------------------------------------------------------------------------------------- */

inline QString MeetingText(z::Meeting m)
{
	switch (m) {
	case z::Meeting::Idle: return TR("Zoom", "not in a meeting");
	case z::Meeting::Auth: return TR("Zoom", "authorising the app…");
	case z::Meeting::Joining: return TR("Zoom", "connecting…");
	case z::Meeting::WaitingHost: return TR("Zoom", "waiting for the host");
	case z::Meeting::WaitingRoom: return TR("Zoom", "in the waiting room");
	case z::Meeting::InMeeting: return TR("Zoom", "in the meeting");
	case z::Meeting::Ended: return TR("Zoom", "the meeting has ended");
	case z::Meeting::Failed: return TR("Zoom", "could not join");
	}
	return {};
}

inline QString LinkText(const z::Status &st)
{
	switch (st.link) {
	case z::Link::Off: return TR("Zoom", "Zoom is off");
	case z::Link::Starting: return TR("Zoom", "starting the Zoom bridge…");
	case z::Link::Connected:
		return st.backend == "mock" ? TR("Zoom", "test meeting (no Zoom)") : TR("Zoom", "Zoom bridge, SDK %1").arg(QString::fromStdString(st.sdkVersion));
	case z::Link::Lost: return TR("Zoom", "no link with Zoom");
	}
	return {};
}

inline QString RawText(const z::Status &st)
{
	if (st.raw == "ok")
		return TR("Zoom", "pictures and sound allowed");
	if (st.raw == "requesting")
		return TR("Zoom", "waiting for the host to allow recording / streaming");
	if (st.raw == "denied")
		return TR("Zoom", "the host does not allow taking pictures and sound: %1").arg(QString::fromStdString(st.rawNote));
	return {};
}

/* the tile: what a Zoom input shows now */
inline QString StatusText(obs_source_t *source, QString *tip = nullptr, QColor *color = nullptr)
{
	const myobs::ZoomInputStatus st = myobs::ZoomStatus(source);
	const z::Status cs = z::Client::Get().GetStatus();
	QString text, t;
	QColor c(150, 150, 150);
	const QString target = QString::fromStdString(st.target);
	const QString who = target == z::kSpeaker ? TR("Zoom", "active speaker") : target.isEmpty() ? TR("Zoom", "first free participant") : target;
	if (!st.linked) {
		text = TR("Zoom", "no link with Zoom");
		t = cs.linkError.empty() ? LinkText(cs) : QString::fromStdString(cs.linkError);
		c = QColor(224, 80, 70);
	} else if (!st.inMeeting) {
		text = MeetingText(cs.meeting);
		t = QString::fromStdString(cs.error);
		c = cs.meeting == z::Meeting::Failed ? QColor(224, 80, 70) : QColor(170, 170, 170);
	} else if (!st.user) {
		text = TR("Zoom", "waiting for «%1»").arg(who);
		t = TR("Zoom", "The participant is not in the meeting (yet). Right click → Zoom participant.");
		c = QColor(230, 160, 60);
	} else {
		text = QString::fromStdString(st.participant);
		if (target == z::kSpeaker)
			text = TR("Zoom", "speaker: %1").arg(text);
		if (st.state == "no_video" || !st.video)
			text += TR("Zoom", " · no video");
		if (st.talking)
			text += QString::fromUtf8(" · 🎤");
		if (st.hand)
			text += QString::fromUtf8(" · ✋");
		c = st.talking ? QColor(90, 210, 110) : QColor(200, 200, 200);
		t = TR("Zoom", "%1 · %2 · sound: %3 · up to %4p%5")
			    .arg(QString::fromStdString(st.participant))
			    .arg(st.width ? QString("%1×%2").arg(st.width).arg(st.height) : TR("Zoom", "no picture yet"))
			    .arg(st.audio == z::AudioMode::Mixed ? TR("Zoom", "meeting mix")
				 : st.audio == z::AudioMode::None ? TR("Zoom", "none")
								   : TR("Zoom", "own (isolated)"))
			    .arg(st.resolution)
			    .arg(cs.raw != "ok" ? "\n" + RawText(cs) : QString());
		if (cs.raw != "ok")
			c = QColor(230, 160, 60);
	}
	if (tip)
		*tip = t;
	if (color)
		*color = c;
	return text;
}

/* ---------------------------------------------------------------------------------------------
 * Sign in to Zoom (OAuth, for hosting and for meetings of other accounts: ZAK / On-Behalf token)
 *
 * The Meeting SDK app (a «General app» of the Zoom Marketplace) also has OAuth: redirect URL
 * http://localhost:47821/zoom, scopes user:read:user, user:read:zak, user:read:token. The browser
 * signs in, Zoom sends the code to MyOBS on this computer, MyOBS takes the tokens (PKCE + the app's
 * secret). Before each meeting: a fresh ZAK (join / host as this user) or an On-Behalf token.
 * ------------------------------------------------------------------------------------------- */

constexpr quint16 kOAuthPort = 47821;
inline QString RedirectUri() { return QString("http://localhost:%1/zoom").arg(kOAuthPort); }

class OAuth : public QObject {
public:
	static OAuth &Get()
	{
		static OAuth *o = new OAuth(qApp);
		return *o;
	}

	bool SignedIn() const { return !Secret("zoom/refresh").isEmpty(); }
	QString User() const { return QSettings().value("zoom/user").toString(); }
	QString LastError() const { return error_; }
	std::function<void()> changed;

	void SignOut()
	{
		SetSecret("zoom/refresh", {});
		QSettings().remove("zoom/user");
		access_.clear();
		Changed();
	}

	void SignIn()
	{
		const QString id = ClientId(), secret = ClientSecret();
		if (id.isEmpty() || secret.isEmpty()) {
			Fail(TR("Zoom", "Enter the Client ID and Client Secret of your Zoom app first."));
			return;
		}
		if (!server_) {
			server_ = new QTcpServer(this);
			connect(server_, &QTcpServer::newConnection, this, [this]() {
				while (QTcpSocket *s = server_->nextPendingConnection())
					connect(s, &QTcpSocket::readyRead, this, [this, s]() { OnRedirect(s); });
			});
		}
		if (!server_->isListening() && !server_->listen(QHostAddress::LocalHost, kOAuthPort)) {
			Fail(TR("Zoom", "Port %1 on this computer is busy: close the program that uses it and try again.").arg(kOAuthPort));
			return;
		}
		QByteArray v;
		for (int i = 0; i < 48; i++)
			v += "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"[QRandomGenerator::system()->bounded(66)];
		verifier_ = v;
		state_ = QString::number(QRandomGenerator::system()->generate64(), 16);
		const QByteArray challenge =
			QCryptographicHash::hash(verifier_, QCryptographicHash::Sha256).toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
		QUrl url("https://zoom.us/oauth/authorize");
		QUrlQuery q;
		q.addQueryItem("response_type", "code");
		q.addQueryItem("client_id", id);
		q.addQueryItem("redirect_uri", RedirectUri());
		q.addQueryItem("state", state_);
		q.addQueryItem("code_challenge", QString::fromLatin1(challenge));
		q.addQueryItem("code_challenge_method", "S256");
		url.setQuery(q);
		error_.clear();
		busy_ = true;
		Changed();
		QDesktopServices::openUrl(url);
	}

	bool Busy() const { return busy_; }

	/* a fresh token: kind "zak" or "onbehalf" (meeting number needed); done(token, error) */
	void Token(const QString &kind, const QString &meeting, std::function<void(QString, QString)> done)
	{
		WithAccess([this, kind, meeting, done](const QString &error) {
			if (!error.isEmpty()) {
				done({}, error);
				return;
			}
			QUrl url("https://api.zoom.us/v2/users/me/token");
			QUrlQuery q;
			q.addQueryItem("type", kind);
			if (kind == "onbehalf" && !meeting.isEmpty())
				q.addQueryItem("meeting_id", meeting);
			url.setQuery(q);
			Get(url, [done, kind](const QJsonObject &o, const QString &err) {
				const QString t = o["token"].toString();
				done(t, t.isEmpty() ? (err.isEmpty() ? TR("Zoom", "Zoom gave no %1 token").arg(kind) : err) : QString());
			});
		});
	}

private:
	explicit OAuth(QObject *parent) : QObject(parent) {}

	void Changed()
	{
		if (changed)
			changed();
	}

	void Fail(const QString &e)
	{
		error_ = e;
		busy_ = false;
		blog(LOG_WARNING, "zoom sign-in: %s", e.toUtf8().constData());
		Changed();
	}

	void OnRedirect(QTcpSocket *s)
	{
		const QByteArray req = s->readAll();
		const QList<QByteArray> line = req.split('\n').value(0).split(' ');
		const QUrl url("http://localhost" + QString::fromLatin1(line.value(1)));
		const QUrlQuery q(url);
		const QString page = TR("Zoom", "MyOBS: you can close this page and go back to MyOBS.");
		s->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n<html><body style='font:16px sans-serif'>" +
			 page.toHtmlEscaped().toUtf8() + "</body></html>");
		s->disconnectFromHost();
		connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
		if (url.path() != "/zoom")
			return;
		if (q.queryItemValue("state") != state_ || q.queryItemValue("code").isEmpty()) {
			Fail(TR("Zoom", "Zoom did not sign in: %1").arg(q.queryItemValue("error").isEmpty() ? TR("Zoom", "no code") : q.queryItemValue("error")));
			return;
		}
		QUrlQuery body;
		body.addQueryItem("grant_type", "authorization_code");
		body.addQueryItem("code", q.queryItemValue("code"));
		body.addQueryItem("redirect_uri", RedirectUri());
		body.addQueryItem("code_verifier", QString::fromLatin1(verifier_));
		TokenRequest(body, [this](const QString &err) {
			if (!err.isEmpty()) {
				Fail(err);
				return;
			}
			Get(QUrl("https://api.zoom.us/v2/users/me"), [this](const QJsonObject &o, const QString &e) {
				const QString who = (o["first_name"].toString() + " " + o["last_name"].toString()).trimmed();
				QSettings().setValue("zoom/user", who.isEmpty() ? o["email"].toString() : who + " <" + o["email"].toString() + ">");
				busy_ = false;
				error_ = e;
				Changed();
			});
		});
		server_->close();
	}

	/* the token endpoint: authorization_code or refresh_token; keeps the new tokens */
	void TokenRequest(const QUrlQuery &body, std::function<void(QString)> done)
	{
		QNetworkRequest r(QUrl("https://zoom.us/oauth/token"));
		r.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
		r.setRawHeader("Authorization", "Basic " + (ClientId() + ":" + ClientSecret()).toUtf8().toBase64());
		QNetworkReply *reply = net_.post(r, body.toString(QUrl::FullyEncoded).toUtf8());
		connect(reply, &QNetworkReply::finished, this, [this, reply, done]() {
			reply->deleteLater();
			const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
			const QString token = o["access_token"].toString();
			if (token.isEmpty()) {
				const QString why = o["reason"].toString().isEmpty() ? o["error"].toString() : o["reason"].toString();
				done(TR("Zoom", "Zoom refused the sign-in: %1").arg(why.isEmpty() ? reply->errorString() : why));
				return;
			}
			access_ = token;
			accessUntil_ = QDateTime::currentDateTimeUtc().addSecs(std::max(60, o["expires_in"].toInt(3600)) - 60);
			if (!o["refresh_token"].toString().isEmpty())
				SetSecret("zoom/refresh", o["refresh_token"].toString());
			done({});
		});
	}

	void WithAccess(std::function<void(QString)> then)
	{
		if (!access_.isEmpty() && QDateTime::currentDateTimeUtc() < accessUntil_) {
			then({});
			return;
		}
		const QString refresh = Secret("zoom/refresh");
		if (refresh.isEmpty()) {
			then(TR("Zoom", "Not signed in to Zoom."));
			return;
		}
		QUrlQuery body;
		body.addQueryItem("grant_type", "refresh_token");
		body.addQueryItem("refresh_token", refresh);
		TokenRequest(body, then);
	}

	void Get(const QUrl &url, std::function<void(QJsonObject, QString)> done)
	{
		QNetworkRequest r(url);
		r.setRawHeader("Authorization", "Bearer " + access_.toUtf8());
		QNetworkReply *reply = net_.get(r);
		connect(reply, &QNetworkReply::finished, this, [reply, done]() {
			reply->deleteLater();
			const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
			QString err;
			if (reply->error() != QNetworkReply::NoError)
				err = o["message"].toString().isEmpty() ? reply->errorString() : o["message"].toString();
			done(o, err);
		});
	}

	QNetworkAccessManager net_;
	QTcpServer *server_ = nullptr;
	QByteArray verifier_;
	QString state_, access_, error_;
	QDateTime accessUntil_;
	bool busy_ = false;
};

/* ---------------------------------------------------------------------------------------------
 * The meeting: what the project keeps, joining with the tokens it needs
 * ------------------------------------------------------------------------------------------- */

struct Form {
	QString meeting, password, name = "MyOBS";
	bool host = false;     // start my meeting (ZAK)
	bool asUser = true;    // join as the signed-in Zoom user (ZAK) when signed in
	bool onBehalf = false; // On-Behalf token (I am in the meeting with my own Zoom app)
	QString capture = "recording";
	QString manualZak, manualObf; // pasted by hand (not kept)
};

inline Form LoadForm()
{
	Form f;
	proj::Model &p = proj::Store();
	f.meeting = p.value("zoom/meeting").toString();
	f.name = p.value("zoom/name", "MyOBS").toString();
	f.host = p.value("zoom/host", false).toBool();
	f.asUser = p.value("zoom/asUser", true).toBool();
	f.onBehalf = p.value("zoom/onBehalf", false).toBool();
	f.capture = p.value("zoom/capture", "recording").toString();
	std::string number, pw;
	if (myobs_zoom::ParseMeetingLink(f.meeting.toStdString(), number, pw))
		f.password = Secret("zoom/passwords/" + QString::fromStdString(number));
	return f;
}

inline void SaveForm(const Form &f)
{
	proj::Model &p = proj::Store();
	p.setValue("zoom/meeting", f.meeting);
	p.setValue("zoom/name", f.name);
	p.setValue("zoom/host", f.host);
	p.setValue("zoom/asUser", f.asUser);
	p.setValue("zoom/onBehalf", f.onBehalf);
	p.setValue("zoom/capture", f.capture);
	std::string number, pw;
	if (myobs_zoom::ParseMeetingLink(f.meeting.toStdString(), number, pw))
		SetSecret("zoom/passwords/" + QString::fromStdString(number), f.password);
}

/* joins (or starts) with the tokens the 2026 rules ask for; done(error) when sent */
inline void Join(const Form &f, std::function<void(QString)> done = {})
{
	EnsureStarted();
	z::JoinSettings j;
	j.meeting = f.meeting.trimmed().toStdString();
	j.password = f.password.toStdString();
	j.name = f.name.trimmed().isEmpty() ? "MyOBS" : f.name.trimmed().toStdString();
	j.host = f.host;
	j.capture = f.capture.toStdString();
	j.zak = f.manualZak.trimmed().toStdString();
	j.obf = f.manualObf.trimmed().toStdString();
	std::string number, pw;
	myobs_zoom::ParseMeetingLink(j.meeting, number, pw);
	OAuth &o = OAuth::Get();
	const bool mock = z::Client::Get().GetStatus().backend == "mock" || UseMock();
	const bool needZak = (f.host || f.asUser) && j.zak.empty() && o.SignedIn() && !mock;
	const bool needObf = f.onBehalf && !f.host && j.obf.empty() && o.SignedIn() && !mock;
	if (!needZak && !needObf) {
		z::Client::Get().Join(j);
		if (done)
			done(f.host && j.zak.empty() && !mock ? TR("Zoom", "To host a meeting sign in to Zoom first.") : QString());
		return;
	}
	o.Token(needObf ? "onbehalf" : "zak", QString::fromStdString(number), [j, needObf, done](QString token, QString error) mutable {
		if (needObf)
			j.obf = token.toStdString();
		else
			j.zak = token.toStdString();
		blog(error.isEmpty() ? LOG_INFO : LOG_WARNING, "zoom: %s token %s", needObf ? "on-behalf" : "ZAK",
		     error.isEmpty() ? "taken" : error.toUtf8().constData());
		z::Client::Get().Join(j);
		if (done)
			done(error);
	});
}

/* ---------------------------------------------------------------------------------------------
 * The return feed (project: zoom/returnVideo = myobs::ReturnVideo or -1, zoom/returnInput, zoom/returnBus)
 * ------------------------------------------------------------------------------------------- */

inline QString BusName(int b)
{
	return b == 0 ? TR("Zoom", "Master") : TR("Zoom", "Bus %1").arg(QChar('A' + b - 1));
}

inline void ApplyReturn(myobs::Switcher *sw)
{
	proj::Model &p = proj::Store();
	myobs::ZoomReturnSpec spec;
	const int v = p.value("zoom/returnVideo", (int)myobs::ReturnVideo::Program).toInt();
	spec.video = v >= 0 && v != (int)myobs::ReturnVideo::None;
	spec.source = v < 0 ? myobs::ReturnVideo::None : (myobs::ReturnVideo)v;
	const QString inputName = p.value("zoom/returnInput").toString();
	for (int i = 0; sw && i < sw->InputCount(); i++)
		if (QString::fromStdString(sw->InputName(i)) == inputName)
			spec.input = sw->InputSource(i);
	myobs::ZoomSetReturnSpec(spec);
	if (!sw)
		return;
	bool zoomInputs = false;
	for (int i = 0; i < sw->InputCount(); i++)
		zoomInputs = zoomInputs || myobs::IsZoom(sw->InputSource(i));
	const int bus = p.value("zoom/returnBus", -1).toInt();
	if (!zoomInputs && bus < 0)
		return; /* no Zoom in this project: no «Zoom» destination in the mixer */
	myobs::ZoomAttachAudio(&sw->Audio());
	for (int b = 0; b < myobs::kMaxBuses; b++)
		sw->Audio().SetBusToSink(b, myobs::kZoomSinkId, b == bus);
}

/* ---------------------------------------------------------------------------------------------
 * The program's hooks: triggers, mix-minus, adding inputs
 * ------------------------------------------------------------------------------------------- */

struct Hooks {
	myobs::Switcher *sw = nullptr;
	std::function<void(int bus)> mixMinus;             // take every Zoom input off this bus
	std::function<void(const QString &participant)> addInput; // a new Zoom input for a participant
};

inline Hooks &TheHooks()
{
	static Hooks h;
	return h;
}

/* inputs whose participant an event is about: by user id, or by the input's chosen name */
inline std::vector<int> ZoomInputsFor(myobs::Switcher *sw, uint32_t user, const std::string &name)
{
	std::vector<int> out;
	for (int i = 0; sw && i < sw->InputCount(); i++) {
		obs_source_t *s = sw->InputSource(i);
		if (!myobs::IsZoom(s))
			continue;
		const myobs::ZoomInputStatus st = myobs::ZoomStatus(s);
		if ((user && st.user == user) || (!name.empty() && st.target == name))
			out.push_back(i);
	}
	return out;
}

inline void Init(const Hooks &h)
{
	TheHooks() = h;
	static bool done = false;
	if (done)
		return;
	done = true;
	z::Client::Get().AddListener([](const z::Event &e) {
		using K = z::Event::Kind;
		if (e.kind != K::Speaker && e.kind != K::Hand && e.kind != K::Joined && e.kind != K::Left)
			return;
		QMetaObject::invokeMethod(qApp, [e]() {
			myobs::Switcher *sw = TheHooks().sw;
			if (!sw)
				return;
			myobs::TriggerEvent ev = myobs::TriggerEvent::ZoomSpeaker;
			if (e.kind == K::Hand) {
				if (!e.raised)
					return;
				ev = myobs::TriggerEvent::ZoomHand;
			} else if (e.kind == K::Joined) {
				ev = myobs::TriggerEvent::ZoomJoined;
			} else if (e.kind == K::Left) {
				ev = myobs::TriggerEvent::ZoomLeft;
			}
			/* joined / left: the inputs that wait for this name (their user id changes) */
			const bool byName = e.kind == K::Joined || e.kind == K::Left;
			for (int i : ZoomInputsFor(sw, byName ? 0 : e.user, byName ? e.name : std::string()))
				sw->FireInputTriggers(i, ev);
		}, Qt::QueuedConnection);
	});
}

/* ---------------------------------------------------------------------------------------------
 * Tile menu of a Zoom input: participant, sound, resolution
 * ------------------------------------------------------------------------------------------- */

void OpenWindow(QWidget *parent);

struct InputMenu {
	obs_source_t *source = nullptr;
	std::vector<std::pair<QAction *, std::string>> targets;
	std::vector<std::pair<QAction *, z::AudioMode>> audio;
	std::vector<std::pair<QAction *, int>> res;
	QAction *window = nullptr, *join = nullptr, *leave = nullptr;

	void Build(QMenu *menu, obs_source_t *src)
	{
		source = src;
		const myobs::ZoomInputStatus st = myobs::ZoomStatus(src);
		const z::Status cs = z::Client::Get().GetStatus();
		menu->addSection("Zoom");
		QMenu *who = menu->addMenu(TR("Zoom", "Zoom participant"));
		auto add = [&](const QString &text, const std::string &target) {
			QAction *a = who->addAction(text);
			a->setCheckable(true);
			a->setChecked(st.target == target);
			targets.push_back({a, target});
		};
		add(TR("Zoom", "First free participant"), "");
		add(TR("Zoom", "Active speaker"), z::kSpeaker);
		who->addSeparator();
		bool listed = st.target.empty() || st.target == z::kSpeaker;
		for (const z::Participant &p : z::Client::Get().Participants()) {
			if (p.self)
				continue;
			QString text = QString::fromStdString(p.name);
			if (p.hand)
				text += QString::fromUtf8("  ✋");
			if (p.talking)
				text += QString::fromUtf8("  🎤");
			if (!p.video)
				text += TR("Zoom", "  (no video)");
			add(text, p.name);
			listed = listed || p.name == st.target;
		}
		if (!listed)
			add(TR("Zoom", "%1 (not in the meeting)").arg(QString::fromStdString(st.target)), st.target);
		if (z::Client::Get().Participants().empty())
			who->addAction(TR("Zoom", "nobody in the meeting yet"))->setEnabled(false);
		QMenu *snd = menu->addMenu(TR("Zoom", "Zoom sound"));
		for (auto [mode, text] : {std::pair{z::AudioMode::Isolated, TR("Zoom", "Own sound (isolated)")},
					  std::pair{z::AudioMode::Mixed, TR("Zoom", "Meeting mix (everyone)")},
					  std::pair{z::AudioMode::None, TR("Zoom", "No sound")}}) {
			QAction *a = snd->addAction(text);
			a->setCheckable(true);
			a->setChecked(st.audio == mode);
			audio.push_back({a, mode});
		}
		QMenu *size = menu->addMenu(TR("Zoom", "Largest picture"));
		for (int lines : {360, 720, 1080}) {
			QAction *a = size->addAction(QString("%1p").arg(lines));
			a->setCheckable(true);
			a->setChecked(st.resolution == lines);
			res.push_back({a, lines});
		}
		if (cs.meeting == z::Meeting::InMeeting)
			leave = menu->addAction(TR("Zoom", "Leave the meeting"));
		else
			join = menu->addAction(TR("Zoom", "Connect to the meeting"));
		window = menu->addAction(TR("Zoom", "Zoom window…"));
	}

	/* true when the action was one of these */
	bool Handle(QAction *chosen, QWidget *parent)
	{
		if (!chosen || !source)
			return false;
		for (auto &[a, t] : targets)
			if (a == chosen) {
				myobs::ZoomSetTarget(source, t);
				return true;
			}
		for (auto &[a, m] : audio)
			if (a == chosen) {
				myobs::ZoomSetAudio(source, m);
				return true;
			}
		for (auto &[a, l] : res)
			if (a == chosen) {
				myobs::ZoomSetResolution(source, l);
				return true;
			}
		if (chosen == join) {
			Form f = LoadForm();
			if (f.meeting.isEmpty())
				OpenWindow(parent);
			else
				Join(f);
			return true;
		}
		if (chosen == leave) {
			z::Client::Get().Leave();
			return true;
		}
		if (chosen == window) {
			OpenWindow(parent);
			return true;
		}
		return false;
	}
};

/* ---------------------------------------------------------------------------------------------
 * The Zoom window
 * ------------------------------------------------------------------------------------------- */

class ZoomWindow : public QDialog {
public:
	explicit ZoomWindow(QWidget *parent) : QDialog(parent)
	{
		setWindowTitle(TR("Zoom", "Zoom"));
		setAttribute(Qt::WA_DeleteOnClose);
		resize(760, 860);
		auto *outer = new QVBoxLayout(this);
		status_ = new QLabel(this);
		status_->setWordWrap(true);
		status_->setTextFormat(Qt::RichText);
		status_->setStyleSheet("font-size: 14px; padding: 6px;");
		outer->addWidget(status_);
		auto *scroll = new QScrollArea(this);
		scroll->setWidgetResizable(true);
		auto *host = new QWidget(scroll);
		scroll->setWidget(host);
		outer->addWidget(scroll, 1);
		auto *root = new QVBoxLayout(host);

		/* the app (Meeting SDK credentials) */
		auto *app = new QGroupBox(TR("Zoom", "Zoom app (Meeting SDK) — on this computer only"), host);
		auto *af = new QFormLayout(app);
		af->setRowWrapPolicy(QFormLayout::WrapLongRows);
		clientId_ = new QLineEdit(ClientId(), app);
		clientSecret_ = new QLineEdit(ClientSecret(), app);
		clientSecret_->setEchoMode(QLineEdit::Password);
		af->addRow(TR("Zoom", "Client ID"), clientId_);
		af->addRow(TR("Zoom", "Client Secret"), clientSecret_);
		auto *appRow = new QHBoxLayout();
		auto *saveApp = new QPushButton(TR("Zoom", "Save"), app);
		auto *help = new QPushButton(TR("Zoom", "How to get them (step by step)"), app);
		appRow->addWidget(saveApp);
		appRow->addWidget(help);
		appRow->addStretch(1);
		af->addRow(appRow);
		mock_ = new QCheckBox(TR("Zoom", "Test meeting without Zoom (synthetic participants)"), app);
		mock_->setChecked(UseMock());
		mock_->setEnabled(RealInstalled());
		mock_->setToolTip(RealInstalled() ? TR("Zoom", "Try MyOBS's Zoom inputs without a real meeting")
						  : TR("Zoom", "The Zoom bridge is not installed in this build (it needs the Zoom SDK, see the guide): only the test meeting works."));
		af->addRow(mock_);
		root->addWidget(app);
		connect(saveApp, &QPushButton::clicked, this, [this]() {
			SetSecret("zoom/clientId", clientId_->text().trimmed());
			SetSecret("zoom/clientSecret", clientSecret_->text().trimmed());
			z::Client::Get().SetCredentials(ClientId().toStdString(), ClientSecret().toStdString());
			Refresh();
		});
		connect(help, &QPushButton::clicked, this, []() {
			QDesktopServices::openUrl(QUrl("https://github.com/ushtozhish/myobs/blob/main/docs/ZOOM_SETUP.md"));
		});
		connect(mock_, &QCheckBox::toggled, this, [](bool on) {
			QSettings().setValue("zoom/mock", on);
			Restart();
		});

		/* sign in */
		auto *sign = new QGroupBox(TR("Zoom", "Sign in to Zoom (to host, and for meetings of other accounts)"), host);
		auto *sl = new QVBoxLayout(sign);
		user_ = new QLabel(sign);
		user_->setWordWrap(true);
		sl->addWidget(user_);
		auto *signRow = new QHBoxLayout();
		signIn_ = new QPushButton(TR("Zoom", "Sign in through the browser"), sign);
		signOut_ = new QPushButton(TR("Zoom", "Sign out"), sign);
		signRow->addWidget(signIn_);
		signRow->addWidget(signOut_);
		signRow->addStretch(1);
		sl->addLayout(signRow);
		auto *manual = new QFormLayout();
		zak_ = new QLineEdit(sign);
		zak_->setPlaceholderText(TR("Zoom", "optional: a ZAK pasted by hand"));
		obf_ = new QLineEdit(sign);
		obf_->setPlaceholderText(TR("Zoom", "optional: an On-Behalf token pasted by hand"));
		manual->addRow("ZAK", zak_);
		manual->addRow("OBF", obf_);
		sl->addLayout(manual);
		root->addWidget(sign);
		connect(signIn_, &QPushButton::clicked, this, []() { OAuth::Get().SignIn(); });
		connect(signOut_, &QPushButton::clicked, this, []() { OAuth::Get().SignOut(); });
		OAuth::Get().changed = [self = QPointer<ZoomWindow>(this)]() {
			if (self)
				self->Refresh();
		};

		/* the meeting */
		const Form f = LoadForm();
		auto *mt = new QGroupBox(TR("Zoom", "Meeting"), host);
		auto *mf = new QFormLayout(mt);
		mf->setRowWrapPolicy(QFormLayout::WrapLongRows);
		auto *joinMode = new QRadioButton(TR("Zoom", "Join a meeting"), mt);
		hostMode_ = new QRadioButton(TR("Zoom", "Host my meeting (signed in)"), mt);
		(f.host ? hostMode_ : joinMode)->setChecked(true);
		auto *modeRow = new QHBoxLayout();
		modeRow->addWidget(joinMode);
		modeRow->addWidget(hostMode_);
		modeRow->addStretch(1);
		mf->addRow(modeRow);
		meeting_ = new QLineEdit(f.meeting, mt);
		meeting_->setPlaceholderText(TR("Zoom", "invite link or meeting ID"));
		auto *paste = new QPushButton(TR("Zoom", "Paste the invite"), mt);
		auto *mrow = new QHBoxLayout();
		mrow->addWidget(meeting_, 1);
		mrow->addWidget(paste);
		mf->addRow(TR("Zoom", "Meeting"), mrow);
		password_ = new QLineEdit(f.password, mt);
		password_->setEchoMode(QLineEdit::Password);
		mf->addRow(TR("Zoom", "Password"), password_);
		name_ = new QLineEdit(f.name, mt);
		mf->addRow(TR("Zoom", "Display name"), name_);
		asUser_ = new QCheckBox(TR("Zoom", "Join as my signed-in Zoom user (ZAK)"), mt);
		asUser_->setChecked(f.asUser);
		onBehalf_ = new QCheckBox(TR("Zoom", "On behalf of me (On-Behalf token: I am in this meeting with my own Zoom app)"), mt);
		onBehalf_->setChecked(f.onBehalf);
		mf->addRow(asUser_);
		mf->addRow(onBehalf_);
		capture_ = new QComboBox(mt);
		capture_->addItem(TR("Zoom", "Recording permission (the host allows local recording)"), "recording");
		capture_->addItem(TR("Zoom", "Live stream permission (the host allows live streaming)"), "streaming");
		capture_->setCurrentIndex(std::max(0, capture_->findData(f.capture)));
		capture_->setToolTip(TR("Zoom", "How MyOBS asks the host for the participants' clean pictures and sound. Nothing is recorded or streamed by Zoom."));
		mf->addRow(TR("Zoom", "Pictures and sound by"), capture_);
		auto *brow = new QHBoxLayout();
		connect_ = new QPushButton(TR("Zoom", "Connect"), mt);
		leave_ = new QPushButton(TR("Zoom", "Leave"), mt);
		brow->addWidget(connect_);
		brow->addWidget(leave_);
		brow->addStretch(1);
		mf->addRow(brow);
		root->addWidget(mt);
		connect(paste, &QPushButton::clicked, this, [this]() {
			const QString text = QGuiApplication::clipboard()->text();
			std::string number, pw;
			if (myobs_zoom::ParseMeetingLink(text.toStdString(), number, pw)) {
				meeting_->setText(QString::fromStdString(number));
				if (!pw.empty())
					password_->setText(QString::fromStdString(pw));
			} else {
				QMessageBox::information(this, TR("Zoom", "Zoom"), TR("Zoom", "No Zoom invite in the clipboard."));
			}
		});
		connect(connect_, &QPushButton::clicked, this, [this]() {
			const Form form = CurrentForm();
			SaveForm(form);
			Join(form, [self = QPointer<ZoomWindow>(this)](QString error) {
				if (self && !error.isEmpty())
					self->note_ = error;
			});
			Refresh();
		});
		connect(leave_, &QPushButton::clicked, this, [this]() {
			z::Client::Get().Leave();
			Refresh();
		});

		/* the return feed */
		auto *rt = new QGroupBox(TR("Zoom", "Return feed into the meeting (one per meeting)"), host);
		auto *rf = new QFormLayout(rt);
		rf->setRowWrapPolicy(QFormLayout::WrapLongRows);
		retVideo_ = new QComboBox(rt);
		retVideo_->addItem(TR("Zoom", "Program"), (int)myobs::ReturnVideo::Program);
		retVideo_->addItem(TR("Zoom", "Program without overlays"), (int)myobs::ReturnVideo::Clean);
		retVideo_->addItem(TR("Zoom", "Preview"), (int)myobs::ReturnVideo::Preview);
		retVideo_->addItem(TR("Zoom", "Multiview"), (int)myobs::ReturnVideo::Multiview);
		myobs::Switcher *sw = TheHooks().sw;
		for (int i = 0; sw && i < sw->InputCount(); i++)
			if (!myobs::IsZoom(sw->InputSource(i)))
				retVideo_->addItem(TR("Zoom", "Input: %1").arg(QString::fromStdString(sw->InputName(i))),
						   1000 + i);
		retVideo_->addItem(TR("Zoom", "No picture"), -1);
		retBus_ = new QComboBox(rt);
		retBus_->addItem(TR("Zoom", "No sound"), -1);
		for (int b = 0; b < myobs::kMaxBuses; b++)
			retBus_->addItem(BusName(b), b);
		rf->addRow(TR("Zoom", "Picture"), retVideo_);
		rf->addRow(TR("Zoom", "Sound (a bus)"), retBus_);
		auto *mm = new QLabel(TR("Zoom", "Mix-minus: the chosen bus loses every Zoom input, so the participants do not hear themselves. The bus is also listed as «Zoom» among the calls in the mixer's destinations."), rt);
		mm->setWordWrap(true);
		rf->addRow(mm);
		retState_ = new QLabel(rt);
		retState_->setWordWrap(true);
		rf->addRow(retState_);
		root->addWidget(rt);
		LoadReturn();
		connect(retVideo_, &QComboBox::activated, this, [this]() { SaveReturn(); });
		connect(retBus_, &QComboBox::activated, this, [this]() { SaveReturn(); });

		/* participants */
		auto *pt = new QGroupBox(TR("Zoom", "Participants"), host);
		auto *pl = new QVBoxLayout(pt);
		people_ = new QTreeWidget(pt);
		people_->setHeaderLabels({TR("Zoom", "Participant"), TR("Zoom", "Now"), TR("Zoom", "Shown in")});
		people_->setRootIsDecorated(false);
		people_->setMinimumHeight(150);
		people_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
		people_->setContextMenuPolicy(Qt::CustomContextMenu);
		pl->addWidget(people_);
		auto *newInput = new QPushButton(TR("Zoom", "New Zoom input for the chosen participant"), pt);
		pl->addWidget(newInput, 0, Qt::AlignLeft);
		root->addWidget(pt);
		connect(newInput, &QPushButton::clicked, this, [this]() {
			if (QTreeWidgetItem *it = people_->currentItem())
				if (TheHooks().addInput)
					TheHooks().addInput(it->data(0, Qt::UserRole).toString());
		});

		/* chat */
		auto *ct = new QGroupBox(TR("Zoom", "Chat"), host);
		auto *cl = new QVBoxLayout(ct);
		chat_ = new QListWidget(ct);
		chat_->setWordWrap(true);
		chat_->setMinimumHeight(140);
		cl->addWidget(chat_);
		auto *toTitle = new QHBoxLayout();
		titles_ = new QComboBox(ct);
		auto *put = new QPushButton(TR("Zoom", "Chosen message → title"), ct);
		put->setToolTip(TR("Zoom", "The message becomes the title's text, its author the second line (the title changes smoothly on air)"));
		toTitle->addWidget(new QLabel(TR("Zoom", "Title input"), ct));
		toTitle->addWidget(titles_, 1);
		toTitle->addWidget(put);
		cl->addLayout(toTitle);
		auto *sendRow = new QHBoxLayout();
		say_ = new QLineEdit(ct);
		say_->setPlaceholderText(TR("Zoom", "a message to everyone in the meeting"));
		auto *send = new QPushButton(TR("Zoom", "Send"), ct);
		sendRow->addWidget(say_, 1);
		sendRow->addWidget(send);
		cl->addLayout(sendRow);
		root->addWidget(ct);
		root->addStretch(1);
		connect(put, &QPushButton::clicked, this, [this]() {
			const int row = chat_->currentRow() >= 0 ? chat_->currentRow() : chat_->count() - 1;
			const int input = titles_->currentData().toInt();
			if (row < 0 || input < 0)
				return;
			myobs::Commands().Run("zoom/chat", {input + 1, row + 1});
		});
		auto sendText = [this]() {
			if (say_->text().trimmed().isEmpty())
				return;
			z::Client::Get().SendChat(say_->text().trimmed().toStdString());
			say_->clear();
		};
		connect(send, &QPushButton::clicked, this, sendText);
		connect(say_, &QLineEdit::returnPressed, this, sendText);

		auto *close = new QPushButton(TR("Zoom", "Close"), this);
		connect(close, &QPushButton::clicked, this, &QDialog::close);
		outer->addWidget(close, 0, Qt::AlignRight);

		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this]() { Refresh(); });
		timer->start(500);
		EnsureStarted();
		Refresh();
	}

	~ZoomWindow() override { OAuth::Get().changed = nullptr; }

	Form CurrentForm() const
	{
		Form f;
		f.meeting = meeting_->text().trimmed();
		f.password = password_->text();
		f.name = name_->text().trimmed();
		f.host = hostMode_->isChecked();
		f.asUser = asUser_->isChecked();
		f.onBehalf = onBehalf_->isChecked();
		f.capture = capture_->currentData().toString();
		f.manualZak = zak_->text();
		f.manualObf = obf_->text();
		return f;
	}

	void Refresh()
	{
		const z::Status st = z::Client::Get().GetStatus();
		QString s = QString("<b>%1</b> · %2").arg(LinkText(st).toHtmlEscaped(), MeetingText(st.meeting).toHtmlEscaped());
		if (st.meeting == z::Meeting::InMeeting && !st.meetingId.empty())
			s += " " + QString::fromStdString(st.meetingId).toHtmlEscaped();
		if (!st.linkError.empty() && st.link != z::Link::Connected)
			s += "<br><span style='color:#e05046'>" + QString::fromStdString(st.linkError).toHtmlEscaped() + "</span>";
		if (!st.error.empty())
			s += "<br><span style='color:#e05046'>" + QString::fromStdString(st.error).toHtmlEscaped() + "</span>";
		if (!st.authOk && !st.authError.empty() && st.backend != "mock")
			s += "<br><span style='color:#e05046'>" + QString::fromStdString(st.authError).toHtmlEscaped() + "</span>";
		const QString raw = RawText(st);
		if (!raw.isEmpty() && st.meeting == z::Meeting::InMeeting)
			s += "<br>" + raw.toHtmlEscaped();
		if (!note_.isEmpty())
			s += "<br><span style='color:#e6a03c'>" + note_.toHtmlEscaped() + "</span>";
		status_->setText(s);

		OAuth &o = OAuth::Get();
		user_->setText(o.SignedIn() ? TR("Zoom", "Signed in: %1").arg(o.User())
			       : o.Busy()   ? TR("Zoom", "Waiting for the browser… (sign in there and allow MyOBS)")
					    : TR("Zoom", "Not signed in. Without it MyOBS joins meetings of your app's account only (2026 Zoom rules); "
							 "other meetings need the sign-in (ZAK) or an On-Behalf token."));
		if (!o.LastError().isEmpty())
			user_->setText(user_->text() + "\n" + o.LastError());
		signOut_->setEnabled(o.SignedIn());
		const bool live = st.meeting == z::Meeting::InMeeting || st.meeting == z::Meeting::Joining ||
				  st.meeting == z::Meeting::WaitingHost || st.meeting == z::Meeting::WaitingRoom;
		connect_->setEnabled(st.link == z::Link::Connected);
		leave_->setEnabled(live);

		retState_->setText(st.meeting != z::Meeting::InMeeting ? TR("Zoom", "Sent while in the meeting.")
				   : TR("Zoom", "Sending: picture %1, sound %2 · %3 pictures, %4 sound pieces reached the bridge")
					     .arg(myobs::ZoomReturnVideoRunning() ? TR("Zoom", "on") : TR("Zoom", "off"))
					     .arg(myobs::ZoomReturnAudioWanted() ? TR("Zoom", "on") : TR("Zoom", "off"))
					     .arg(st.returnFrames)
					     .arg(st.returnChunks));

		/* participants and the inputs that show them */
		const std::vector<z::Participant> people = z::Client::Get().Participants();
		const QString current = people_->currentItem() ? people_->currentItem()->data(0, Qt::UserRole).toString() : QString();
		people_->clear();
		myobs::Switcher *sw = TheHooks().sw;
		for (const z::Participant &p : people) {
			QStringList now;
			if (p.talking || st.speaker == p.user)
				now << TR("Zoom", "talking");
			if (p.hand)
				now << QString::fromUtf8("✋");
			if (!p.video)
				now << TR("Zoom", "no video");
			if (p.muted)
				now << TR("Zoom", "muted");
			if (p.host)
				now << TR("Zoom", "host");
			QStringList shown;
			for (int i : ZoomInputsFor(sw, p.user, {}))
				shown << QString::fromStdString(sw->InputName(i));
			auto *it = new QTreeWidgetItem(people_, {QString::fromStdString(p.name) + (p.self ? TR("Zoom", " (MyOBS)") : QString()),
							       now.join(", "), shown.join(", ")});
			it->setData(0, Qt::UserRole, QString::fromStdString(p.name));
			if (QString::fromStdString(p.name) == current)
				people_->setCurrentItem(it);
		}

		const std::vector<z::ChatLine> chat = z::Client::Get().Chat();
		if ((int)chat.size() != chat_->count()) {
			const int sel = chat_->currentRow();
			chat_->clear();
			for (const z::ChatLine &c : chat)
				chat_->addItem(QString("%1  %2: %3")
						       .arg(QDateTime::fromSecsSinceEpoch(c.time).toString("HH:mm"))
						       .arg(QString::fromStdString(c.name), QString::fromStdString(c.text)));
			if (sel >= 0 && sel < chat_->count())
				chat_->setCurrentRow(sel);
			else
				chat_->scrollToBottom();
		}
		const int keep = titles_->currentData().toInt();
		QSignalBlocker block(titles_);
		titles_->clear();
		for (int i = 0; sw && i < sw->InputCount(); i++)
			if (myobs::IsTitle(sw->InputSource(i)))
				titles_->addItem(QString::fromStdString(sw->InputName(i)), i);
		if (titles_->count() == 0)
			titles_->addItem(TR("Zoom", "no title inputs (+ Title)"), -1);
		titles_->setCurrentIndex(std::max(0, titles_->findData(keep)));
	}

	QString note_;

private:
	void LoadReturn()
	{
		proj::Model &p = proj::Store();
		const int v = p.value("zoom/returnVideo", (int)myobs::ReturnVideo::Program).toInt();
		int data = v < 0 || v == (int)myobs::ReturnVideo::None ? -1 : v;
		if (v == (int)myobs::ReturnVideo::Input) {
			myobs::Switcher *sw = TheHooks().sw;
			const QString name = p.value("zoom/returnInput").toString();
			for (int i = 0; sw && i < sw->InputCount(); i++)
				if (QString::fromStdString(sw->InputName(i)) == name)
					data = 1000 + i;
		}
		retVideo_->setCurrentIndex(std::max(0, retVideo_->findData(data)));
		retBus_->setCurrentIndex(std::max(0, retBus_->findData(p.value("zoom/returnBus", -1).toInt())));
	}

	void SaveReturn()
	{
		proj::Model &p = proj::Store();
		const int data = retVideo_->currentData().toInt();
		myobs::Switcher *sw = TheHooks().sw;
		if (data >= 1000 && sw) {
			p.setValue("zoom/returnVideo", (int)myobs::ReturnVideo::Input);
			p.setValue("zoom/returnInput", QString::fromStdString(sw->InputName(data - 1000)));
		} else {
			p.setValue("zoom/returnVideo", data);
		}
		const int bus = retBus_->currentData().toInt();
		p.setValue("zoom/returnBus", bus);
		if (bus >= 0 && TheHooks().mixMinus)
			TheHooks().mixMinus(bus);
		ApplyReturn(sw);
		myobs::ZoomUpdate();
	}

	QLabel *status_, *user_, *retState_;
	QLineEdit *clientId_, *clientSecret_, *zak_, *obf_, *meeting_, *password_, *name_, *say_;
	QCheckBox *mock_, *asUser_, *onBehalf_;
	QRadioButton *hostMode_;
	QComboBox *capture_, *retVideo_, *retBus_, *titles_;
	QPushButton *signIn_, *signOut_, *connect_, *leave_;
	QTreeWidget *people_;
	QListWidget *chat_;
};

inline QPointer<ZoomWindow> &Window()
{
	static QPointer<ZoomWindow> w;
	return w;
}

inline void OpenWindow(QWidget *parent)
{
	if (!Window()) {
		Window() = new ZoomWindow(parent);
		Window()->show();
	}
	Window()->raise();
	Window()->activateWindow();
}

/* ---------------------------------------------------------------------------------------------
 * Commands (category «Zoom»)
 * ------------------------------------------------------------------------------------------- */

inline int FindInput(myobs::Switcher *sw, const myobs::CommandArgs &a, size_t i)
{
	if (i >= a.size())
		return -1;
	if (a[i].isNumber) {
		const int n = (int)a[i].number - 1;
		return n >= 0 && n < sw->InputCount() ? n : -1;
	}
	for (int k = 0; k < sw->InputCount(); k++)
		if (sw->InputName(k) == a[i].text)
			return k;
	return -1;
}

inline void RegisterCommands(myobs::Switcher *sw)
{
	myobs::CommandBus &bus = myobs::Commands();
	bus.Register("zoom/join", [](const myobs::CommandArgs &a) {
		Form f = LoadForm();
		const std::string link = myobs::ArgText(a, 0);
		if (!link.empty()) {
			f.meeting = QString::fromStdString(link);
			f.password = QString::fromStdString(myobs::ArgText(a, 1));
			f.host = false;
		}
		if (f.meeting.isEmpty() && !f.host)
			return false;
		Join(f);
		return true;
	});
	bus.Register("zoom/leave", [](const myobs::CommandArgs &) {
		z::Client::Get().Leave();
		return true;
	});
	bus.Register("zoom/participant", [sw](const myobs::CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		if (i < 0 || !myobs::IsZoom(sw->InputSource(i)))
			return false;
		const std::string who = myobs::ArgText(a, 1, "first");
		myobs::ZoomSetTarget(sw->InputSource(i), who == "first" ? std::string() : who == "speaker" ? std::string(z::kSpeaker) : who);
		return true;
	});
	bus.Register("zoom/audio", [sw](const myobs::CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		const std::string mode = myobs::ArgText(a, 1, "isolated");
		if (i < 0 || !myobs::IsZoom(sw->InputSource(i)) || (mode != "isolated" && mode != "mixed" && mode != "none"))
			return false;
		myobs::ZoomSetAudio(sw->InputSource(i), z::AudioModeFrom(mode));
		return true;
	});
	bus.Register("zoom/return", [sw](const myobs::CommandArgs &a) {
		const std::string v = myobs::ArgText(a, 0, "program");
		proj::Model &p = proj::Store();
		const std::pair<const char *, myobs::ReturnVideo> kinds[] = {{"program", myobs::ReturnVideo::Program},
									     {"clean", myobs::ReturnVideo::Clean},
									     {"preview", myobs::ReturnVideo::Preview},
									     {"multiview", myobs::ReturnVideo::Multiview}};
		bool known = false;
		for (auto &[name, kind] : kinds)
			if (v == name) {
				p.setValue("zoom/returnVideo", (int)kind);
				known = true;
			}
		if (v == "none") {
			p.setValue("zoom/returnVideo", -1);
			known = true;
		} else if (v == "input") {
			const int i = FindInput(sw, a, 1);
			if (i < 0)
				return false;
			p.setValue("zoom/returnVideo", (int)myobs::ReturnVideo::Input);
			p.setValue("zoom/returnInput", QString::fromStdString(sw->InputName(i)));
			known = true;
		}
		if (!known)
			return false;
		ApplyReturn(sw);
		myobs::ZoomUpdate();
		return true;
	});
	bus.Register("zoom/return/audio", [sw](const myobs::CommandArgs &a) {
		const QString b = QString::fromStdString(myobs::ArgText(a, 0, "none")).trimmed().toUpper();
		int bus = -2;
		if (b == "NONE")
			bus = -1;
		else if (b == "M" || b == "MASTER")
			bus = 0;
		else if (b.size() == 1 && b[0] >= 'A' && b[0] < QChar('A' + myobs::kMaxBuses - 1))
			bus = b[0].unicode() - 'A' + 1;
		if (bus < -1)
			return false;
		proj::Store().setValue("zoom/returnBus", bus);
		if (bus >= 0 && TheHooks().mixMinus)
			TheHooks().mixMinus(bus);
		ApplyReturn(sw);
		myobs::ZoomUpdate();
		return true;
	});
	bus.Register("zoom/chat", [sw](const myobs::CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		const std::vector<z::ChatLine> chat = z::Client::Get().Chat();
		if (i < 0 || !myobs::IsTitle(sw->InputSource(i)) || chat.empty())
			return false;
		const int n = myobs::ArgInt(a, 1, 0); /* 0 = the last message, else its number from 1 */
		const z::ChatLine &c = n >= 1 && n <= (int)chat.size() ? chat[(size_t)n - 1] : chat.back();
		return myobs::Commands().Run("title", {i + 1, "text", c.text, c.name});
	});
	bus.Register("zoom/window", [](const myobs::CommandArgs &) {
		QWidget *w = QApplication::activeWindow();
		OpenWindow(w);
		return true;
	});
}

} // namespace zoomui
