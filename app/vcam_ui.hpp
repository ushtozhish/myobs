/* «Виртуальная камера» «MyOBS Camera» (core/vcam.hpp, plugins/myobs-vcam): its card on Settings → «Выходы»,
 * start / stop and «Запуск» (by hand / when MyOBS starts / with «● Эфир» / with «● Запись»), the commands
 * vcam/start|stop|toggle|source, its sound (a bus minus the calls into VB-CABLE «CABLE Input»; the call
 * program's microphone is «CABLE Output»), the sound's delay against the picture (measured, «Авто», or by
 * hand -500..+500 ms), «Проверка синхрона», and its rows in «Аналитика».
 *
 * Kept on this computer (QSettings «outputs/vcam»), like the NDI / SRT outputs. */
#pragma once

#include "i18n.hpp"
#include "outputs_ui.hpp" /* Ctx(), FillFeeds, FeedKey / FeedFromKey, the feed resolver */

#include "devices.hpp"
#include "projectformat.hpp"
#include "vcam.hpp"
#include "vcam-frames.hpp" /* CameraSize */

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>
#include <functional>
#include <memory>

namespace vcamui {

/* VB-CABLE's official page (free, donationware; its licence does not let other installers carry it) */
inline const char *kCableUrl = "https://vb-audio.com/Cable/";

struct Cfg {
	QString feed = "program"; // program | preview | clean | multiview | bus | input
	int index = 0;            // bus: screen from 0
	QString input;            // input: its name
	int size = 0;             // 0 the project's, 720, 1080
	myobs::projfmt::StartMode start = myobs::projfmt::StartMode::Manual;
	int bus = 0;              // 0 Мастер, 1.. A..G
	QString minus = "calls";  // none | calls | input:<name> - never sent to the camera's sound (no echo in a call)
	QString device;           // "" = VB-CABLE «CABLE Input» found by itself; "none" = no sound; else a device id
	bool autoDelay = true;    // the sound's delay = the measured difference of the two ways
	int delayMs = 0;          // by hand: > 0 the sound waits, < 0 the picture waits
};

inline Cfg Load()
{
	const QJsonObject o = QJsonDocument::fromJson(QSettings().value("outputs/vcam").toByteArray()).object();
	Cfg c;
	c.feed = o["feed"].toString("program");
	c.index = o["index"].toInt(0);
	c.input = o["input"].toString();
	c.size = o["size"].toInt(0);
	c.start = myobs::projfmt::StartModeFrom(o["start"].toString().toStdString(), false);
	c.bus = std::clamp(o["bus"].toInt(0), 0, myobs::kMaxBuses - 1);
	c.minus = o["minus"].toString("calls");
	c.device = o["device"].toString();
	c.autoDelay = o["autoDelay"].toBool(true);
	c.delayMs = std::clamp(o["delayMs"].toInt(0), -500, 500);
	return c;
}

inline void Save(const Cfg &c)
{
	QJsonObject o;
	o["feed"] = c.feed;
	o["index"] = c.index;
	if (!c.input.isEmpty())
		o["input"] = c.input;
	o["size"] = c.size;
	o["start"] = myobs::projfmt::StartModeKey(c.start);
	o["bus"] = c.bus;
	o["minus"] = c.minus;
	o["device"] = c.device;
	o["autoDelay"] = c.autoDelay;
	o["delayMs"] = c.delayMs;
	QSettings().setValue("outputs/vcam", QJsonDocument(o).toJson(QJsonDocument::Compact));
}

/* what the camera needs from the program besides outputsui::Ctx() (set by the main window) */
struct Hooks {
	std::function<QString(int)> inputType; // "call", "zoom", "camera", ...
	std::function<bool()> live, recording; // «● Эфир», «● Запись»
};
inline Hooks &Hk()
{
	static Hooks h;
	return h;
}

/* what the installer registered (HKLM\Software\MyOBS\VirtualCamera) */
inline QString RegisteredKind()
{
#ifdef _WIN32
	QSettings reg("HKEY_LOCAL_MACHINE\\SOFTWARE\\MyOBS\\VirtualCamera", QSettings::Registry64Format);
	return reg.value("Kind").toString();
#else
	return QString();
#endif
}

class Control {
public:
	Control() : sound_(std::make_unique<myobs::VcamSound>(outputsui::Ctx().sw->Audio()))
	{
		cam_.SetResolver(outputsui::SrtControl::Resolver());
		timer_ = new QTimer();
		QObject::connect(timer_, &QTimer::timeout, [this]() { Tick(); });
		timer_->start(1000);
	}
	~Control()
	{
		delete timer_;
		sound_->Stop();
		cam_.Stop();
	}

	myobs::VirtualCam &Cam() { return cam_; }
	myobs::VcamSound &Sound() { return *sound_; }

	bool Start(QString *error = nullptr)
	{
		const Cfg c = Load();
		myobs::VcamConfig v;
		if (!Feed(c, v.feed, v.index, error))
			return false;
		v.size = (uint32_t)c.size;
		v.syncTest = sync_;
		if (!cam_.Start(v)) {
			error_ = i18n::TrCore(cam_.Error(), "Plugins");
			if (error)
				*error = error_;
			return false;
		}
		error_.clear();
		StartSound(c);
		applied_ = std::nan("");
		ApplyDelay(c, true);
		return true;
	}

	void Stop()
	{
		sound_->Stop();
		cam_.Stop();
	}

	bool Running() const { return cam_.Running(); }
	QString LastError() const { return error_; }

	/* the card changed something: taken at once, the camera keeps running */
	void Apply()
	{
		if (!Running())
			return;
		const Cfg c = Load();
		myobs::NdiFeed f;
		int index = 0;
		QString e;
		const myobs::VcamConfig cur = cam_.Config();
		if (Feed(c, f, index, &e) && (f != cur.feed || index != cur.index || (uint32_t)c.size != cur.size)) {
			myobs::VcamConfig v = cur;
			v.feed = f;
			v.index = index;
			v.size = (uint32_t)c.size;
			if (!cam_.Start(v))
				error_ = i18n::TrCore(cam_.Error(), "Plugins");
		}
		if (!e.isEmpty())
			error_ = e;
		StartSound(c);
		ApplyDelay(c, true);
	}

	bool SetSource(myobs::NdiFeed f, int index)
	{
		Cfg c = Load();
		const QStringList names = outputsui::Ctx().inputNames ? outputsui::Ctx().inputNames() : QStringList();
		c.feed = QString::fromUtf8(myobs::NdiFeedKey(f));
		c.index = f == myobs::NdiFeed::Bus ? index : 0;
		if (f == myobs::NdiFeed::Input) {
			if (index < 0 || index >= names.size())
				return false;
			c.input = names[index];
		}
		Save(c);
		return cam_.SetSource(f, index);
	}

	void SetSyncTest(bool on)
	{
		sync_ = on;
		cam_.SetSyncTest(on);
		sound_->SetSyncTest(on);
	}
	bool SyncTest() const { return sync_; }

	myobs::CableInfo Cable(bool refresh = false)
	{
		if (refresh || !cableRead_) {
			cable_ = myobs::FindCable();
			cableRead_ = true;
		}
		return cable_;
	}
	QString CableFormat() const { return cableFormat_; }

	/* the sound's delay now (> 0 sound later, < 0 picture later) and the two measured ways */
	double AppliedOffsetMs() const { return std::isnan(applied_) ? 0.0 : applied_; }
	double MeasuredOffsetMs() const { return measured_; }

	/* «При запуске MyOBS» */
	void Autostart()
	{
		if (Load().start == myobs::projfmt::StartMode::WithProgram) {
			QString e;
			if (!Start(&e))
				blog(LOG_WARNING, "[MyOBS] virtual camera did not start with MyOBS: %s", e.toUtf8().constData());
		}
	}

private:
	bool Feed(const Cfg &c, myobs::NdiFeed &f, int &index, QString *error)
	{
		f = myobs::NdiFeedFromKey(c.feed.toStdString());
		index = c.index;
		if (f == myobs::NdiFeed::Input) {
			const QStringList names = outputsui::Ctx().inputNames ? outputsui::Ctx().inputNames() : QStringList();
			index = (int)names.indexOf(c.input);
			if (index < 0) {
				if (error)
					*error = TR("Outputs", "the input «%1» is not in the project").arg(c.input);
				return false;
			}
		}
		if (f == myobs::NdiFeed::Multiview && !(outputsui::Ctx().multiview && outputsui::Ctx().multiview())) {
			if (error)
				*error = TR("Outputs", "the multiview is not made yet");
			return false;
		}
		return true;
	}

	std::vector<obs_source_t *> Minus(const Cfg &c)
	{
		std::vector<obs_source_t *> out;
		myobs::Switcher *sw = outputsui::Ctx().sw;
		if (!sw)
			return out;
		for (int i = 0; i < sw->InputCount(); i++) {
			const QString name = QString::fromStdString(sw->InputName(i));
			const QString type = Hk().inputType ? Hk().inputType(i) : QString();
			if ((c.minus == "calls" && (type == "call" || type == "zoom")) || c.minus == "input:" + name)
				out.push_back(sw->InputSource(i));
		}
		return out;
	}

	QString DeviceId(const Cfg &c)
	{
		if (c.device == "none")
			return QString();
		if (!c.device.isEmpty())
			return c.device;
		const myobs::CableInfo cable = Cable(!sound_->Running());
		if (cable.found && cableFormat_.isEmpty()) { /* once per session: both ends to 48 kHz stereo */
			cableFormat_ = QString::fromStdString(myobs::EnsureCableFormat(cable));
			blog(LOG_INFO, "[MyOBS] virtual camera: VB-CABLE «%s» / «%s», format: %s", cable.renderName.c_str(), cable.captureName.c_str(),
			     cableFormat_.toUtf8().constData());
		}
		return QString::fromStdString(cable.renderId);
	}

	void StartSound(const Cfg &c)
	{
		const QString id = DeviceId(c);
		if (id.isEmpty()) {
			sound_->Stop();
			return;
		}
		if (sound_->Running() && sound_->Device() != id.toStdString())
			sound_->Stop();
		sound_->Start(id.toStdString(), c.bus, Minus(c));
		sound_->SetSyncTest(sync_);
	}

	/* the alignment: «Авто» = the measured difference (after the first measurements), by hand = the setting */
	void ApplyDelay(const Cfg &c, bool force)
	{
		double want = c.delayMs;
		if (c.autoDelay) {
			const myobs::VcamStatus st = cam_.Status();
			const double a = sound_->AudioLagMs();
			if (!sound_->Running() || a <= 0 || st.videoLagMs <= 0) {
				if (!force)
					return;
				want = std::isnan(applied_) ? 0.0 : applied_;
			} else {
				measured_ = myobs::VcamAutoOffsetMs(st.videoLagMs, a);
				want = std::round(std::clamp(measured_, -500.0, 500.0));
			}
		}
		if (!force && !std::isnan(applied_) && std::fabs(want - applied_) < 8.0)
			return; /* small wobble of the measurement: the sound is not moved for it */
		applied_ = want;
		sound_->SetDelayMs(std::max(0.0, want));
		cam_.SetVideoDelayMs((int)std::max(0.0, -want));
	}

	void Tick()
	{
		/* «Запуск» with «● Эфир» / «● Запись» */
		const bool live = Hk().live && Hk().live(), rec = Hk().recording && Hk().recording();
		const Cfg c = Load();
		for (myobs::projfmt::ShowEvent ev : show_.Update(live, rec)) {
			const int a = myobs::projfmt::StartAction(c.start, ev);
			if (a > 0 && !Running()) {
				QString e;
				if (!Start(&e))
					blog(LOG_WARNING, "[MyOBS] virtual camera did not start with %s: %s", live ? "Live" : "Record", e.toUtf8().constData());
			} else if (a < 0 && Running()) {
				Stop();
			}
		}
		if (Running() && c.autoDelay && ++autoTicks_ % 5 == 0)
			ApplyDelay(c, false);
	}

	myobs::VirtualCam cam_;
	std::unique_ptr<myobs::VcamSound> sound_;
	QTimer *timer_ = nullptr;
	myobs::projfmt::ShowEvents show_;
	QString error_, cableFormat_;
	myobs::CableInfo cable_;
	bool cableRead_ = false, sync_ = false;
	double applied_ = std::nan(""), measured_ = 0;
	int autoTicks_ = 0;
};

inline Control *&Ptr()
{
	static Control *p = nullptr;
	return p;
}

inline void RegisterCommands()
{
	myobs::VcamCommandHooks h;
	h.start = []() { return Ptr() && (Ptr()->Running() || Ptr()->Start()); };
	h.stop = []() {
		if (Ptr())
			Ptr()->Stop();
		return Ptr() != nullptr;
	};
	h.running = []() { return Ptr() && Ptr()->Running(); };
	h.source = [](myobs::NdiFeed f, int i) {
		if (f == myobs::NdiFeed::Multiview && !(outputsui::Ctx().multiview && outputsui::Ctx().multiview()))
			return false;
		return Ptr() && Ptr()->SetSource(f, i);
	};
	h.findInput = [](const std::string &s) {
		const QStringList names = outputsui::Ctx().inputNames ? outputsui::Ctx().inputNames() : QStringList();
		bool ok = false;
		const int n = QString::fromStdString(s).toInt(&ok);
		if (ok && n >= 1 && n <= names.size())
			return n - 1;
		return (int)names.indexOf(QString::fromStdString(s));
	};
	myobs::RegisterVcamCommands(h);
}

/* the line of the card and of «Аналитика» */
inline QString StateText(QColor *color = nullptr)
{
	Control *c = Ptr();
	if (!c || !c->Running()) {
		const QString e = c ? c->LastError() : QString();
		if (color)
			*color = e.isEmpty() ? QColor("#8a8f97") : QColor("#ff6b5a");
		return e.isEmpty() ? TR("Vcam", "Stopped: applications see «MyOBS — camera stopped».") : TR("Vcam", "Did not start: %1").arg(e);
	}
	const myobs::VcamStatus st = c->Cam().Status();
	QString t = TR("Vcam", "Running: %1×%2, %3 fps").arg(st.width).arg(st.height).arg(st.fps, 0, 'f', 1);
	if (st.appReading)
		t += TR("Vcam", "; an application takes the picture (%1×%2)").arg(st.appWidth).arg(st.appHeight);
	else
		t += TR("Vcam", "; no application has the camera open now");
	if (st.lost)
		t += TR("Vcam", "; %1 frames lost").arg(st.lost);
	if (c->SyncTest())
		t += TR("Vcam", "; SYNC TEST: flash and beep every second");
	if (color)
		*color = st.lost > 30 ? QColor("#e0b31e") : QColor("#3ec46d");
	return t;
}

inline QString SoundText(QColor *color = nullptr)
{
	Control *c = Ptr();
	if (!c)
		return QString();
	const Cfg cfg = Load();
	if (cfg.device == "none") {
		if (color)
			*color = QColor("#8a8f97");
		return TR("Vcam", "Sound: off (picture only).");
	}
	if (cfg.device.isEmpty() && !c->Cable().found) {
		if (color)
			*color = QColor("#e0b31e");
		return TR("Vcam", "For sound install VB-CABLE (free). Without it the camera works without sound.");
	}
	QString t;
	if (cfg.device.isEmpty())
		t = TR("Vcam", "Sound into «%1»; in the call program choose the microphone «%2».")
			    .arg(QString::fromStdString(c->Cable().renderName), QString::fromStdString(c->Cable().captureName.empty() ? "CABLE Output" : c->Cable().captureName));
	else
		t = TR("Vcam", "Sound into the chosen device.");
	const QString f = c->CableFormat();
	if (f == "set")
		t += TR("Vcam", " VB-CABLE set to 48 kHz stereo by MyOBS.");
	else if (f == "ok")
		t += TR("Vcam", " VB-CABLE: 48 kHz stereo.");
	else if (!f.isEmpty())
		t += TR("Vcam", " VB-CABLE format could not be set (%1): it still works, Windows converts.").arg(f.mid(8));
	if (c->Running() && c->Sound().Running()) {
		const QString err = QString::fromStdString(c->Sound().Error());
		if (!err.isEmpty())
			t += TR("Vcam", " Device: %1.").arg(err);
		const double off = c->AppliedOffsetMs();
		t += off >= 0 ? TR("Vcam", " The sound waits %1 ms for the picture").arg((int)std::lround(off))
			      : TR("Vcam", " The picture waits %1 ms for the sound").arg((int)std::lround(-off));
		t += cfg.autoDelay ? TR("Vcam", " (measured).") : TR("Vcam", " (set by hand).");
		t += TR("Vcam", " Device clock follows at %1 ppm.").arg((c->Sound().DriftRatio() - 1.0) * -1e6, 0, 'f', 0);
	}
	if (color)
		*color = QColor("#8a8f97");
	return t;
}

/* «Аналитика»: name, state, frames, missed, detail, colour */
struct AnalyticsRow {
	QString name, state, frames, missed, detail;
	QColor color;
};
inline std::vector<AnalyticsRow> AnalyticsRows()
{
	std::vector<AnalyticsRow> rows;
	Control *c = Ptr();
	if (!c)
		return rows;
	AnalyticsRow r;
	r.name = TR("Vcam", "Virtual camera «MyOBS Camera»");
	QColor color;
	r.detail = StateText(&color);
	r.color = color;
	if (c->Running()) {
		const myobs::VcamStatus st = c->Cam().Status();
		r.state = TR("Analytics", "running");
		r.frames = QString::number(st.frames);
		r.missed = QString::number(st.lost);
		r.detail += TR("Vcam", "; picture way %1 ms").arg(st.videoLagMs, 0, 'f', 1);
		if (c->Sound().Running())
			r.detail += TR("Vcam", ", sound way %1 ms, sound device underruns %2").arg(c->Sound().AudioLagMs(), 0, 'f', 1).arg(c->Sound().Underruns());
		if (st.frameServer)
			r.detail += TR("Vcam", "; Windows 11 camera reached");
	} else {
		r.state = TR("Analytics", "stopped");
		r.frames = r.missed = "—";
	}
	rows.push_back(r);
	return rows;
}

/* the card on «Выходы» */
class Card : public QFrame {
public:
	explicit Card(QWidget *parent) : QFrame(parent)
	{
		setObjectName("vcamCard");
		setStyleSheet("QFrame#vcamCard { border: 1px solid #33373e; background: #202328; }");
		const Cfg c = Load();
		auto *g = new QGridLayout(this);
		g->setColumnStretch(1, 1);
		int row = 0;
		auto *top = new QHBoxLayout();
		auto *title = new QLabel(TR("Vcam", "<b>Virtual camera</b> «MyOBS Camera»"), this);
		title->setWordWrap(true);
		top->addWidget(title, 1);
		button_ = new QPushButton(TR("Outputs", "Start"), this);
		button_->setObjectName("vcamStart");
		button_->setAutoDefault(false);
		top->addWidget(button_);
		g->addLayout(top, row++, 0, 1, 3);
		g->addWidget(Note(TR("Vcam", "Windows sees it as a webcam: choose «MyOBS Camera» in Zoom, Skype, Teams, vMix, WhatsApp, Telegram, "
					     "Google Meet in Chrome / Edge. Its sound goes through VB-CABLE: choose the microphone «CABLE Output» there.")),
			      row++, 0, 1, 3);

		feed_ = Combo();
		outputsui::FillFeeds(feed_, c.feed, c.index, c.input);
		Row(g, row, TR("Outputs", "Picture"), feed_);

		size_ = Combo();
		const myobs::VcamStatus st = Ptr() ? Ptr()->Cam().Status() : myobs::VcamStatus();
		obs_video_info ovi = {};
		uint32_t pw = 1920, ph = 1080;
		if (obs_get_video_info(&ovi)) {
			pw = ovi.base_width;
			ph = ovi.base_height;
		}
		uint32_t cw = 0, ch = 0;
		myobs_vcam::CameraSize(pw, ph, 0, cw, ch);
		size_->addItem(TR("Vcam", "As the project (%1×%2)").arg(cw).arg(ch), 0);
		size_->addItem(ph > pw ? "720×1280" : "1280×720", 720);
		size_->addItem(ph > pw ? "1080×1920" : "1920×1080", 1080);
		size_->setCurrentIndex(std::max(0, size_->findData(c.size)));
		size_->setToolTip(TR("Vcam", "NV12, the project's frame rate; the camera fits it into the size an application asks for"));
		Row(g, row, TR("Vcam", "Size"), size_);
		(void)st;

		start_ = Combo();
		start_->setObjectName("outputStart");
		start_->addItem(TR("Outputs", "By hand — the Start / Stop button"), (int)myobs::projfmt::StartMode::Manual);
		start_->addItem(TR("Outputs", "When MyOBS starts"), (int)myobs::projfmt::StartMode::WithProgram);
		start_->addItem(TR("Outputs", "Together with «● Live» (starts and stops with it)"), (int)myobs::projfmt::StartMode::WithLive);
		start_->addItem(TR("Outputs", "Together with «● Record» (starts and stops with it)"), (int)myobs::projfmt::StartMode::WithRecord);
		start_->setCurrentIndex(std::max(0, start_->findData((int)c.start)));
		start_->setToolTip(TR("Outputs", "The Start / Stop button and the commands work in every mode"));
		Row(g, row, TR("Outputs", "When it starts"), start_);

		bus_ = Combo();
		bus_->addItem(TR("Vcam", "Master"), 0);
		for (int b = 1; b < myobs::kMaxBuses; b++)
			bus_->addItem(TR("Vcam", "Bus %1").arg(QChar('A' + b - 1)), b);
		bus_->setCurrentIndex(std::max(0, bus_->findData(c.bus)));
		minus_ = Combo();
		minus_->addItem(TR("Vcam", "minus the calls (no echo)"), "calls");
		minus_->addItem(TR("Vcam", "the whole bus"), "none");
		const QStringList inputs = outputsui::Ctx().inputNames ? outputsui::Ctx().inputNames() : QStringList();
		for (const QString &n : inputs)
			minus_->addItem(TR("Vcam", "minus «%1»").arg(n), "input:" + n);
		if (c.minus.startsWith("input:") && minus_->findData(c.minus) < 0)
			minus_->addItem(TR("Vcam", "minus «%1»").arg(c.minus.mid(6)), c.minus);
		minus_->setCurrentIndex(std::max(0, minus_->findData(c.minus)));
		minus_->setToolTip(TR("Vcam", "What the other side of the call says must not come back to them: their input is taken out of "
					      "the camera's sound (the stream keeps it)"));
		auto *soundRow = new QHBoxLayout();
		soundRow->addWidget(bus_, 1);
		soundRow->addWidget(minus_, 2);
		Row(g, row, TR("Vcam", "Sound: bus"), soundRow);

		device_ = Combo();
		device_->addItem(TR("Vcam", "VB-CABLE «CABLE Input» (found by itself)"), QString());
		device_->addItem(TR("Vcam", "No sound"), "none");
		for (const myobs::AudioDeviceInfo &d : myobs::ListOutputDevices())
			device_->addItem(QString::fromStdString(d.name), QString::fromStdString(d.id));
		device_->setCurrentIndex(std::max(0, device_->findData(c.device)));
		Row(g, row, TR("Vcam", "Send the sound to"), device_);

		cableLine_ = new QLabel(this);
		cableLine_->setWordWrap(true);
		getCable_ = new QPushButton(TR("Vcam", "Download VB-CABLE…"), this);
		getCable_->setObjectName("vcamGetCable");
		getCable_->setAutoDefault(false);
		getCable_->setToolTip(QString::fromLatin1(kCableUrl));
		auto *cableRow = new QHBoxLayout();
		cableRow->addWidget(cableLine_, 1);
		cableRow->addWidget(getCable_, 0, Qt::AlignTop);
		g->addLayout(cableRow, row++, 0, 1, 3);

		auto_ = new QCheckBox(TR("Vcam", "Auto (measured)"), this);
		auto_->setChecked(c.autoDelay);
		delay_ = new QSpinBox(this);
		delay_->setRange(-500, 500);
		delay_->setSuffix(TR("Vcam", " ms"));
		delay_->setValue(c.delayMs);
		delay_->setEnabled(!c.autoDelay);
		delay_->setToolTip(TR("Vcam", "More than 0: the sound waits for the picture; less than 0: the picture waits for the sound"));
		auto *delayRow = new QHBoxLayout();
		delayRow->addWidget(auto_);
		delayRow->addWidget(delay_);
		delayRow->addStretch(1);
		Row(g, row, TR("Vcam", "Sound delay"), delayRow);

		sync_ = new QCheckBox(TR("Vcam", "Sync test: a white flash and a beep every second (check them at the other side of the call)"), this);
		sync_->setObjectName("vcamSyncTest");
		sync_->setChecked(Ptr() && Ptr()->SyncTest());
		g->addWidget(sync_, row++, 0, 1, 3);

		state_ = new QLabel(this);
		state_->setWordWrap(true);
		g->addWidget(state_, row++, 0, 1, 3);
		reg_ = new QLabel(this);
		reg_->setWordWrap(true);
		reg_->setObjectName("settingsNote");
		g->addWidget(reg_, row++, 0, 1, 3);

		auto save = [this]() {
			Cfg n = Load();
			outputsui::FeedFromKey(feed_->currentData().toString(), n.feed, n.index, n.input);
			n.size = size_->currentData().toInt();
			n.start = (myobs::projfmt::StartMode)start_->currentData().toInt();
			n.bus = bus_->currentData().toInt();
			n.minus = minus_->currentData().toString();
			n.device = device_->currentData().toString();
			n.autoDelay = auto_->isChecked();
			n.delayMs = delay_->value();
			Save(n);
			delay_->setEnabled(!n.autoDelay);
			if (Ptr())
				Ptr()->Apply();
			Refresh();
		};
		for (QComboBox *b : {feed_, size_, start_, bus_, minus_, device_})
			connect(b, &QComboBox::currentIndexChanged, this, save);
		connect(auto_, &QCheckBox::toggled, this, save);
		connect(delay_, &QSpinBox::editingFinished, this, save);
		connect(sync_, &QCheckBox::toggled, this, [this](bool on) {
			if (Ptr())
				Ptr()->SetSyncTest(on);
			Refresh();
		});
		connect(getCable_, &QPushButton::clicked, this, []() { QDesktopServices::openUrl(QUrl(QString::fromLatin1(kCableUrl))); });
		connect(button_, &QPushButton::clicked, this, [this]() {
			if (!Ptr())
				return;
			if (Ptr()->Running())
				Ptr()->Stop();
			else
				Ptr()->Start();
			Refresh();
		});
		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this]() { Refresh(); });
		timer->start(1000);
		Refresh();
	}

	void Refresh()
	{
		Control *c = Ptr();
		const bool on = c && c->Running();
		button_->setText(on ? TR("Outputs", "Stop") : TR("Outputs", "Start"));
		button_->setEnabled(c != nullptr);
		QColor color;
		state_->setText(StateText(&color));
		state_->setStyleSheet(QString("color: %1;").arg(color.name()));
		QColor sc;
		cableLine_->setText(SoundText(&sc));
		cableLine_->setStyleSheet(QString("color: %1;").arg(sc.name()));
		getCable_->setVisible(c && !c->Cable().found);
		if (c && auto_->isChecked())
			delay_->setValue((int)std::lround(c->AppliedOffsetMs()));
		const QString kind = RegisteredKind();
		reg_->setText(kind.contains("mf")   ? TR("Vcam", "Registered as a Windows 11 camera (Media Foundation): browsers, Store apps and every program see it.")
			      : kind == "dshow" ? TR("Vcam", "Registered as a DirectShow camera (Windows 10): Zoom, Skype, vMix, Telegram, Chrome and Edge see it; Store apps do not.")
					        : TR("Vcam", "The camera is not registered in Windows: run the MyOBS installer again (it registers the camera as administrator)."));
	}

private:
	static QLabel *Note(const QString &text)
	{
		auto *l = new QLabel(text);
		l->setWordWrap(true);
		l->setObjectName("settingsNote");
		return l;
	}
	QComboBox *Combo()
	{
		auto *b = new QComboBox(this);
		b->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		b->setMinimumContentsLength(14);
		b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		return b;
	}
	void Row(QGridLayout *g, int &row, const QString &label, QWidget *w)
	{
		auto *l = new QLabel(label, this);
		l->setWordWrap(true);
		g->addWidget(l, row, 0);
		g->addWidget(w, row++, 1, 1, 2);
	}
	void Row(QGridLayout *g, int &row, const QString &label, QLayout *w)
	{
		auto *l = new QLabel(label, this);
		l->setWordWrap(true);
		g->addWidget(l, row, 0);
		g->addLayout(w, row++, 1, 1, 2);
	}

	QPushButton *button_ = nullptr, *getCable_ = nullptr;
	QComboBox *feed_ = nullptr, *size_ = nullptr, *start_ = nullptr, *bus_ = nullptr, *minus_ = nullptr, *device_ = nullptr;
	QCheckBox *auto_ = nullptr, *sync_ = nullptr;
	QSpinBox *delay_ = nullptr;
	QLabel *cableLine_ = nullptr, *state_ = nullptr, *reg_ = nullptr;
};

} // namespace vcamui
