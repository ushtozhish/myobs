/* Calls (VDO.Ninja) in the program: guest link box, call status on the tile, the call's own settings
 * windows (ducking of the room, return feed to the guest). The engine side is core/calls.hpp.
 *
 * Saved with the call input's own settings (so the project keeps them):
 *   myobs_duck_on, myobs_duck_threshold, myobs_duck_depth, myobs_duck_attack, myobs_duck_hold,
 *   myobs_duck_release, myobs_duck_buses, myobs_duck_inputs (input names), myobs_return_video,
 *   myobs_return_source (what the picture shows: myobs::ReturnVideo), myobs_return_input (input name).
 * The return bus itself is a bus destination of the mixer (sink "call:<id>", QSettings mixer/busCalls). */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>


#include "calls.hpp"
#include "callformat.hpp"
#include "audiobus.hpp"
#include "audiowidgets.hpp"
#include "props.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>
#include <functional>
#include <utility>
#include <vector>

namespace callsui {

using InputList = std::vector<std::pair<QString, obs_source_t *>>; /* name, source (not referenced) */

inline QString Link(obs_source_t *call)
{
	return QString::fromStdString(myobs::Calls::GuestLink(call, myobs::Calls::Get().Return(call)));
}

/* quality presets as the operator sees them */
inline QString QualityText(int q)
{
	switch (q) {
	case 0:
		return TR("Calls", "Low (up to 640 px, 0.9 Mbit/s)");
	case 2:
		return TR("Calls", "High (up to 1920 px, 6 Mbit/s)");
	case 3:
		return TR("Calls", "Maximum (up to 1920 px, 12 Mbit/s)");
	default:
		return TR("Calls", "Medium (up to 1280 px, 2.5 Mbit/s)");
	}
}

/* signal bars of the guest's connection: ▮▮▮▯ */
inline QString Bars(int bars)
{
	QString s;
	for (int i = 0; i < 4; i++)
		s += i < bars ? QChar(0x25AE) : QChar(0x25AF);
	return s;
}

inline QString Mbit(int kbps)
{
	return kbps >= 1000 ? TR("Calls", "%1 Mbit/s").arg(kbps / 1000.0, 0, 'f', 1) : TR("Calls", "%1 kbit/s").arg(kbps);
}

/* one line with the network numbers of the guest (link box, Analytics) */
inline QString NetworkLine(const myobs::CallStatus &st)
{
	QStringList parts;
	parts << TR("Calls", "video %1 (asked %2)").arg(Mbit(st.videoKbps), Mbit(st.targetKbps));
	parts << TR("Calls", "loss %1 % (after repair %2 %)")
			 .arg(st.lossPercent, 0, 'f', 1)
			 .arg(st.residualLossPercent, 0, 'f', 2);
	parts << TR("Calls", "RTT %1 ms").arg(st.rttMs);
	parts << TR("Calls", "jitter %1 ms").arg(st.jitterMs);
	if (st.width > 0)
		parts << QString("%1×%2 %3 fps").arg(st.width).arg(st.height).arg(st.fps, 0, 'f', 0);
	if (!st.decoder.empty())
		parts << (st.hwDecode ? TR("Calls", "%1 decoded by the GPU") : TR("Calls", "%1 decoded by the CPU"))
				 .arg(QString::fromStdString(st.decoder).section(' ', 0, 0));
	return parts.join(" · ");
}

/* what the tile and the link box say about the call */
inline QString StatusText(obs_source_t *call, QString *tip = nullptr, QColor *color = nullptr)
{
	const myobs::CallStatus st = myobs::Calls::Status(call);
	QString text;
	QColor c("#9aa0a6");
	if (!st.known) {
		text = TR("Calls", "call module not loaded");
		c = QColor("#e0312b");
	} else if (!st.running) {
		text = TR("Calls", "not started");
	} else if (!st.signaling) {
		text = TR("Calls", "no connection to the server");
		c = QColor("#e0312b");
	} else if (!st.guest) {
		text = TR("Calls", "waiting for the guest");
		c = QColor("#e0a32b");
	} else if (st.videoFrames == 0 && st.audioFrames == 0) {
		text = TR("Calls", "guest is connecting");
		c = QColor("#e0a32b");
	} else if (st.Weak()) {
		/* loss above 5 % or no picture for more than a second */
		text = Bars(st.Bars()) + " " + TR("Calls", "weak connection of the guest");
		if (st.netActive)
			text += " · " + Mbit(st.videoKbps) + " · " + TR("Calls", "loss %1 %").arg(st.lossPercent, 0, 'f', 1);
		c = QColor("#e0312b");
	} else if (st.netActive) {
		const int bars = st.Bars();
		text = Bars(bars) + " " + Mbit(st.videoKbps) + " · " + TR("Calls", "loss %1 %").arg(st.lossPercent, 0, 'f', 1) +
		       " · " + TR("Calls", "RTT %1 ms").arg(st.rttMs);
		c = bars >= 3 ? QColor("#2bb24c") : QColor("#e0a32b");
	} else {
		text = TR("Calls", "guest connected");
		c = QColor("#2bb24c");
	}
	std::string err;
	const bool ret = myobs::Calls::Get().ReturnRunning(call, &err);
	if (ret)
		text += TR("Calls", " · return feed");
	else if (!err.empty() && myobs::Calls::Get().ReturnBuses(call))
		text += TR("Calls", " · return feed: error");
	if (tip)
		*tip = TR("Calls", "Call %1\n%2\nVideo frames: %3 (%4×%5), audio: %6\nReturn feed to the guest: %7")
			       .arg(QString::fromStdString(myobs::Calls::StreamId(call)))
			       .arg(QString::fromStdString(st.event))
			       .arg(st.videoFrames)
			       .arg(st.width)
			       .arg(st.height)
			       .arg(st.audioFrames)
			       .arg(ret ? TR("Calls", "running") : err.empty() ? TR("Calls", "off") : QString::fromStdString(err));
	if (tip && st.guest && st.netActive)
		*tip += "\n" + TR("Calls", "Network of the guest: %1").arg(NetworkLine(st)) + "\n" +
			TR("Calls", "Repairs: %1 packets asked again, %2 repaired, %3 lost; keyframe requests %4; picture pauses over 1 s: %5 (longest %6 ms); sound concealed %7 ms")
				.arg(st.nacks)
				.arg(st.recovered)
				.arg(st.lost)
				.arg(st.keyframes)
				.arg(st.stalls)
				.arg(st.longestStallMs)
				.arg(st.audioConcealedMs) +
			"\n" + TR("Calls", "Quality asked from the guest: %1").arg(QualityText(st.quality)) +
			(st.overuse ? "\n" + TR("Calls", "The guest's network is overloaded: he is asked to send less.") : QString());
	if (color)
		*color = c;
	return text;
}

/* ---- saved settings ---- */

inline myobs::CallDuck LoadDuck(obs_source_t *call, const InputList &inputs)
{
	OBSDataAutoRelease s = obs_source_get_settings(call);
	myobs::CallDuck d;
	d.enabled = obs_data_get_bool(s, "myobs_duck_on");
	if (obs_data_has_user_value(s, "myobs_duck_threshold"))
		d.thresholdDb = (float)obs_data_get_double(s, "myobs_duck_threshold");
	if (obs_data_has_user_value(s, "myobs_duck_depth"))
		d.depthDb = (float)obs_data_get_double(s, "myobs_duck_depth");
	if (obs_data_has_user_value(s, "myobs_duck_attack"))
		d.attackMs = (uint32_t)obs_data_get_int(s, "myobs_duck_attack");
	if (obs_data_has_user_value(s, "myobs_duck_hold"))
		d.holdMs = (uint32_t)obs_data_get_int(s, "myobs_duck_hold");
	if (obs_data_has_user_value(s, "myobs_duck_release"))
		d.releaseMs = (uint32_t)obs_data_get_int(s, "myobs_duck_release");
	d.buses = (uint32_t)obs_data_get_int(s, "myobs_duck_buses");
	const QJsonArray names =
		QJsonDocument::fromJson(QByteArray(obs_data_get_string(s, "myobs_duck_inputs"))).array();
	for (const auto &n : names)
		for (const auto &[name, src] : inputs)
			if (name == n.toString() && src != call)
				d.inputs.push_back(src);
	return d;
}

inline void SaveDuck(obs_source_t *call, const myobs::CallDuck &d, const InputList &inputs)
{
	OBSDataAutoRelease s = obs_data_create();
	obs_data_set_bool(s, "myobs_duck_on", d.enabled);
	obs_data_set_double(s, "myobs_duck_threshold", d.thresholdDb);
	obs_data_set_double(s, "myobs_duck_depth", d.depthDb);
	obs_data_set_int(s, "myobs_duck_attack", d.attackMs);
	obs_data_set_int(s, "myobs_duck_hold", d.holdMs);
	obs_data_set_int(s, "myobs_duck_release", d.releaseMs);
	obs_data_set_int(s, "myobs_duck_buses", d.buses);
	QJsonArray names;
	for (obs_source_t *t : d.inputs)
		for (const auto &[name, src] : inputs)
			if (src == t)
				names.append(name);
	obs_data_set_string(s, "myobs_duck_inputs", QJsonDocument(names).toJson(QJsonDocument::Compact).constData());
	obs_source_update(call, s);
}

/* after the inputs are (re)created: ducking, return picture and sound, format of every call */
inline void Apply(obs_source_t *call, const InputList &inputs)
{
	myobs::Calls &calls = myobs::Calls::Get();
	calls.SetDuck(call, LoadDuck(call, inputs));
	const myobs::CallReturn r = myobs::Calls::ReturnFromSettings(call, [&inputs, call](const std::string &name) -> obs_source_t * {
		for (const auto &[n, src] : inputs)
			if (n.toStdString() == name && src != call)
				return src;
		return nullptr;
	});
	calls.SetReturn(call, r);
	calls.ApplySavedGuestSound(call);
	myobs::ApplyGuestFormat(call);
}

/* ---- what the guest gets back: picture («Видео гостю») and sound («Звук гостю») ---- */

/* the calls' view of the program: inputs by name, screens (how many, what each shows), save */
struct Ctx {
	InputList inputs;
	int screens = 4;
	std::function<QString(int)> screenText; /* «Screen 2 — Camera 1» (index from 0); optional */
	std::function<void()> changed;          /* the project keeps it */
};

inline int VideoKey(myobs::ReturnVideo v, int index = 0)
{
	return (int)v * 1000 + index;
}

inline QString ScreenName(const Ctx &ctx, int n)
{
	return ctx.screenText ? ctx.screenText(n) : TR("Calls", "Screen %1").arg(n + 1);
}

inline QString VideoName(const myobs::CallReturn &r, const Ctx &ctx)
{
	using V = myobs::ReturnVideo;
	switch (r.source) {
	case V::Program:
		return TR("Calls", "Program");
	case V::Clean:
		return TR("Calls", "Program without overlays");
	case V::Preview:
		return TR("Calls", "Preview");
	case V::Multiview:
		return TR("Calls", "Multiview");
	case V::Input:
		for (const auto &[name, src] : ctx.inputs)
			if (src == r.input)
				return TR("Calls", "Input: %1").arg(name);
		return TR("Calls", "Program without overlays");
	case V::Screen:
		return ScreenName(ctx, r.screen);
	case V::None:
		break;
	}
	return TR("Calls", "Black");
}

/* every choice in one list: program, clean, preview, multiview, inputs, screens, black */
inline void FillVideo(QComboBox *c, obs_source_t *call, const Ctx &ctx)
{
	using V = myobs::ReturnVideo;
	c->clear();
	c->addItem(TR("Calls", "Program"), VideoKey(V::Program));
	c->addItem(TR("Calls", "Program without overlays"), VideoKey(V::Clean));
	c->addItem(TR("Calls", "Preview"), VideoKey(V::Preview));
	c->addItem(TR("Calls", "Multiview"), VideoKey(V::Multiview));
	c->insertSeparator(c->count());
	for (size_t i = 0; i < ctx.inputs.size(); i++)
		if (ctx.inputs[i].second != call)
			c->addItem(TR("Calls", "Input: %1").arg(ctx.inputs[i].first), VideoKey(V::Input, (int)i));
	c->insertSeparator(c->count());
	for (int n = 0; n < ctx.screens; n++)
		c->addItem(ScreenName(ctx, n), VideoKey(V::Screen, n));
	c->insertSeparator(c->count());
	c->addItem(TR("Calls", "Black"), VideoKey(V::None));
	const myobs::CallReturn r = myobs::Calls::Get().Return(call);
	int key = VideoKey(r.source);
	if (r.source == V::Input)
		for (size_t i = 0; i < ctx.inputs.size(); i++)
			if (ctx.inputs[i].second == r.input)
				key = VideoKey(V::Input, (int)i);
	if (r.source == V::Screen)
		key = VideoKey(V::Screen, r.screen);
	c->setCurrentIndex(std::max(0, c->findData(key)));
}

/* the guest's picture changes at once: the same connection, the next frame shows the new source */
inline void SetVideo(obs_source_t *call, int key, const Ctx &ctx)
{
	using V = myobs::ReturnVideo;
	myobs::CallReturn r = myobs::Calls::Get().Return(call);
	r.video = true;
	r.source = (V)std::clamp(key / 1000, 0, myobs::kReturnVideoCount - 1);
	r.input = nullptr;
	r.screen = 0;
	if (r.source == V::Input) {
		const int i = key % 1000;
		if (i >= 0 && i < (int)ctx.inputs.size() && ctx.inputs[(size_t)i].second != call)
			r.input = ctx.inputs[(size_t)i].second;
		else
			r.source = V::Clean;
	} else if (r.source == V::Screen) {
		r.screen = key % 1000;
	}
	myobs::Calls::Get().SetReturn(call, r);
	myobs::Calls::SaveReturnSettings(call, r);
	myobs::Calls::Get().Update();
	if (ctx.changed)
		ctx.changed();
}

/* the same QSettings entry the mixer keeps for its bus → call destinations */
inline void SaveBusToCall(int bus, const QString &sinkId, bool on)
{
	QJsonObject o = QJsonDocument::fromJson(QSettings().value("mixer/busCalls").toByteArray()).object();
	uint32_t m = (uint32_t)o[sinkId].toInt(0);
	m = on ? (m | (1u << bus)) : (m & ~(1u << bus));
	o[sinkId] = (int)m;
	QSettings().setValue("mixer/busCalls", QJsonDocument(o).toJson(QJsonDocument::Compact));
}

/* sound keys: bus * 2 + (minus ? 1 : 0); -1 = silence */
inline int SoundKey(int bus, bool minus)
{
	return bus < 0 ? -1 : bus * 2 + (minus ? 1 : 0);
}

inline void FillSound(QComboBox *c, obs_source_t *call)
{
	c->clear();
	c->addItem(TR("Calls", "Master minus the guest"), SoundKey(0, true));
	c->addItem(TR("Calls", "Master only (as on air, with the guest)"), SoundKey(0, false));
	for (int b = 1; b < audioui::BusCount(); b++) {
		c->addItem(TR("Calls", "Bus %1 minus the guest").arg(audioui::BusLetter(b)), SoundKey(b, true));
		c->addItem(TR("Calls", "Bus %1").arg(audioui::BusLetter(b)), SoundKey(b, false));
	}
	c->addItem(TR("Calls", "Silence"), -1);
	const int bus = myobs::Calls::Get().GuestSoundBus(call);
	const int key = bus == myobs::kGuestBusNone ? -1 : SoundKey(bus, myobs::Calls::Get().GuestSoundMinus(call));
	c->setCurrentIndex(std::max(0, c->findData(key)));
}

/* the guest's sound changes at once: a short crossfade in the router, the same connection */
inline void SetSound(obs_source_t *call, int key, const Ctx &ctx)
{
	const int bus = key < 0 ? myobs::kGuestBusNone : key / 2;
	const bool minus = key < 0 || (key % 2) == 1;
	myobs::Calls::Get().SetGuestSound(call, bus, minus);
	const QString sink = QString::fromStdString(myobs::Calls::SinkId(call));
	for (int b = 0; b < (int)myobs::kMaxBuses; b++)
		SaveBusToCall(b, sink, b == bus);
	myobs::Calls::Get().Update();
	if (ctx.changed)
		ctx.changed();
}

/* the tile's menu: «Видео гостю» with sub-menus «Входы» and «Экраны» (a long list never cut), «Звук гостю» */
inline void AddReturnMenus(QMenu *menu, obs_source_t *call, const Ctx &ctx)
{
	using V = myobs::ReturnVideo;
	const myobs::CallReturn r = myobs::Calls::Get().Return(call);
	QMenu *video = menu->addMenu(TR("Calls", "Video to the guest: %1").arg(VideoName(r, ctx)));
	auto add = [&](QMenu *m, const QString &text, int key, bool checked) {
		QAction *a = m->addAction(text);
		a->setCheckable(true);
		a->setChecked(checked);
		QObject::connect(a, &QAction::triggered, menu, [call, key, ctx]() { SetVideo(call, key, ctx); });
	};
	add(video, TR("Calls", "Program"), VideoKey(V::Program), r.source == V::Program);
	add(video, TR("Calls", "Program without overlays"), VideoKey(V::Clean), r.source == V::Clean);
	add(video, TR("Calls", "Preview"), VideoKey(V::Preview), r.source == V::Preview);
	add(video, TR("Calls", "Multiview"), VideoKey(V::Multiview), r.source == V::Multiview);
	QMenu *ins = video->addMenu(TR("Calls", "Inputs"));
	for (size_t i = 0; i < ctx.inputs.size(); i++)
		if (ctx.inputs[i].second != call)
			add(ins, ctx.inputs[i].first, VideoKey(V::Input, (int)i), r.source == V::Input && r.input == ctx.inputs[i].second);
	QMenu *scr = video->addMenu(TR("Calls", "Screens"));
	for (int n = 0; n < ctx.screens; n++)
		add(scr, ScreenName(ctx, n), VideoKey(V::Screen, n), r.source == V::Screen && r.screen == n);
	add(video, TR("Calls", "Black"), VideoKey(V::None), r.source == V::None);
	QComboBox probe; /* the sound choices as the dialog has them */
	FillSound(&probe, call);
	QMenu *sound = menu->addMenu(TR("Calls", "Sound to the guest: %1").arg(probe.currentText()));
	for (int i = 0; i < probe.count(); i++) {
		const int key = probe.itemData(i).toInt();
		QAction *a = sound->addAction(probe.itemText(i));
		a->setCheckable(true);
		a->setChecked(i == probe.currentIndex());
		QObject::connect(a, &QAction::triggered, menu, [call, key, ctx]() { SetSound(call, key, ctx); });
	}
}

/* ---- the guest's format ---- */

inline QString FormatText(int f)
{
	switch ((myobs::GuestFormat)f) {
	case myobs::GuestFormat::Wide:
		return "16:9";
	case myobs::GuestFormat::Tall:
		return "9:16";
	case myobs::GuestFormat::Classic:
		return "4:3";
	case myobs::GuestFormat::Square:
		return "1:1";
	case myobs::GuestFormat::Any:
		return TR("Calls", "Any (as the guest sends)");
	case myobs::GuestFormat::Project:
		break;
	}
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	return TR("Calls", "As the project (%1)").arg(ovi.base_width < ovi.base_height ? "9:16" : "16:9");
}

/* the short mark of a guest who holds the phone the wrong way (tile, link box); empty if all is right */
inline QString MismatchText(obs_source_t *call, QString *tip = nullptr)
{
	const myobs::GuestMismatch m = myobs::CallFormatMismatch(call);
	if (m == myobs::GuestMismatch::None)
		return {};
	const myobs::CallStatus st = myobs::Calls::Status(call);
	if (tip)
		*tip = TR("Calls", "The guest sends %1×%2, the call is %3: the picture is brought to the call's format (%4).")
			       .arg(st.width)
			       .arg(st.height)
			       .arg(FormatText((int)myobs::CallGuestFormat(call)))
			       .arg(myobs::CallGuestFit(call) == myobs::GuestFit::Fit ? TR("Calls", "fit") : TR("Calls", "fill"));
	const QString warn = QString(QChar(0x26A0)) + " ";
	if (m == myobs::GuestMismatch::HoldsPortrait)
		return warn + TR("Calls", "Guest holds the phone vertically");
	if (m == myobs::GuestMismatch::HoldsLandscape)
		return warn + TR("Calls", "Guest holds the phone horizontally");
	return warn + TR("Calls", "Guest picture %1×%2").arg(st.width).arg(st.height);
}

/* ---- the call's own block: top of «+ Звонок» and of the call's properties ---- */

inline QWidget *LinkBox(QWidget *parent, obs_source_t *call, const Ctx &ctx, std::function<void()> *refresh)
{
	auto *box = new QFrame(parent);
	box->setObjectName("callBox");
	auto *v = new QVBoxLayout(box);
	v->setContentsMargins(0, 0, 0, 6);
	auto *title = new QLabel(TR("Calls", "<b>Guest link</b> — send it to the guest (messenger, e-mail). The guest opens it on a phone or computer (Chrome, Safari, Edge), allows the camera and microphone and presses the start button — and appears in this input right away."),
				 box);
	title->setWordWrap(true);
	v->addWidget(title);
	auto *row = new QHBoxLayout();
	auto *link = new QLineEdit(box);
	link->setObjectName("callLink");
	link->setReadOnly(true);
	row->addWidget(link, 1);
	auto *copy = new QPushButton(TR("Calls", "Copy"), box);
	copy->setObjectName("callCopy");
	row->addWidget(copy);
	v->addLayout(row);

	auto *form = new QFormLayout();
	form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	form->setRowWrapPolicy(QFormLayout::WrapLongRows);
	auto label = [box](const QString &t) { return RowLabel(t, box); };
	/* quality the guest is asked for; the receiver adapts below it to his network */
	auto *quality = new QComboBox(box);
	quality->setObjectName("callQuality");
	for (int q = 0; q < myobs::kCallQualityCount; q++)
		quality->addItem(QualityText(q), q);
	quality->setCurrentIndex(myobs::Calls::Quality(call));
	quality->setToolTip(TR("Calls", "The largest picture and bit rate the guest is asked to send. The program measures the guest's network (loss, delay) and asks him for less when it cannot carry it, so the picture does not freeze. «Medium» suits a phone on a mobile network; «High» and «Maximum» need a good Wi-Fi or a cable."));
	form->addRow(label(TR("Calls", "Guest quality")), quality);
	QObject::connect(quality, &QComboBox::currentIndexChanged, box,
			 [call, quality](int) { myobs::Calls::SetQuality(call, quality->currentData().toInt()); });
	/* format of the guest's picture: asked on his page, kept by the program whatever he sends */
	auto *format = new QComboBox(box);
	format->setObjectName("callFormat");
	for (int f = 0; f < myobs::kGuestFormatCount; f++)
		format->addItem(FormatText(f), f);
	format->setCurrentIndex(std::max(0, format->findData((int)myobs::CallGuestFormat(call))));
	format->setToolTip(TR("Calls", "The guest's page is asked for this format and shows him how to hold the phone. Whatever arrives, the call's picture always keeps this format: turning the phone never changes the input's size and never gives a black frame."));
	form->addRow(label(TR("Calls", "Guest format")), format);
	auto *fit = new QComboBox(box);
	fit->setObjectName("callFit");
	fit->addItem(TR("Calls", "Fill — fills the frame, the edges are cropped"), (int)myobs::GuestFit::Fill);
	fit->addItem(TR("Calls", "Fit — the whole picture, bands where the format differs"), (int)myobs::GuestFit::Fit);
	fit->setCurrentIndex(myobs::CallGuestFit(call) == myobs::GuestFit::Fit ? 1 : 0);
	form->addRow(label(TR("Calls", "Picture in the frame")), fit);
	auto applyFormat = [call, format, fit]() {
		myobs::SetCallGuestFormat(call, (myobs::GuestFormat)format->currentData().toInt(), (myobs::GuestFit)fit->currentData().toInt());
	};
	QObject::connect(format, &QComboBox::currentIndexChanged, box, applyFormat);
	QObject::connect(fit, &QComboBox::currentIndexChanged, box, applyFormat);
	auto *lang = new QComboBox(box);
	lang->setObjectName("callLang");
	lang->addItem("English", "en");
	lang->addItem(QString::fromUtf8("Русский"), "ru");
	lang->addItem(QString::fromUtf8("Қазақша"), "kk");
	{
		QString cur = QString::fromStdString(myobs::CallGuestLanguage(call));
		if (cur.isEmpty())
			cur = QString::fromStdString(myobs::DefaultGuestLanguage());
		lang->setCurrentIndex(std::max(0, lang->findData(cur)));
	}
	lang->setToolTip(TR("Calls", "Language of the hint on the guest's page («hold the phone horizontally»)"));
	form->addRow(label(TR("Calls", "Hint language")), lang);
	QObject::connect(lang, &QComboBox::currentIndexChanged, box,
			 [call, lang](int) { myobs::SetCallGuestLanguage(call, lang->currentData().toString().toStdString()); });
	/* what the guest gets back: changes live, the link and the connection stay */
	auto *video = new QComboBox(box);
	video->setObjectName("callVideo");
	video->setMaxVisibleItems(20);
	FillVideo(video, call, ctx);
	video->setToolTip(TR("Calls", "What the guest sees. Changes at once during the call: the link and the connection stay."));
	form->addRow(label(TR("Calls", "Video to the guest")), video);
	QObject::connect(video, &QComboBox::activated, box, [call, video, ctx](int) { SetVideo(call, video->currentData().toInt(), ctx); });
	auto *sound = new QComboBox(box);
	sound->setObjectName("callSound");
	sound->setMaxVisibleItems(20);
	FillSound(sound, call);
	sound->setToolTip(TR("Calls", "What the guest hears; «minus the guest» = without himself (no echo). Changes at once with a short crossfade."));
	form->addRow(label(TR("Calls", "Sound to the guest")), sound);
	QObject::connect(sound, &QComboBox::activated, box, [call, sound, ctx](int) { SetSound(call, sound->currentData().toInt(), ctx); });
	v->addLayout(form);

	auto *state = new QLabel(box);
	state->setObjectName("callState");
	state->setWordWrap(true);
	v->addWidget(state);
	auto *warn = new QLabel(box);
	warn->setObjectName("callMismatch");
	warn->setWordWrap(true);
	warn->setStyleSheet("color: #e0312b; font-weight: bold;");
	warn->setVisible(false);
	v->addWidget(warn);
	auto *net = new QLabel(box);
	net->setWordWrap(true);
	v->addWidget(net);
	QObject::connect(copy, &QPushButton::clicked, box, [link, copy]() {
		QGuiApplication::clipboard()->setText(link->text());
		copy->setText(TR("Calls", "Copied"));
		QTimer::singleShot(1500, copy, [copy]() { copy->setText(TR("Calls", "Copy")); });
	});
	auto update = [link, state, net, warn, call]() {
		const QString l = Link(call);
		if (link->text() != l) {
			link->setText(l.isEmpty() ? TR("Calls", "Enter the Stream ID below") : l);
			link->setCursorPosition(0); /* the beginning of the link (https://vdo.ninja/?push=…) is what the operator reads */
		}
		QString tip;
		QColor c;
		const QString text = StatusText(call, &tip, &c);
		state->setText(TR("Calls", "State: <span style='color:%1'><b>%2</b></span>").arg(c.name(), text.toHtmlEscaped()));
		state->setToolTip(tip);
		QString wtip;
		const QString w = MismatchText(call, &wtip);
		warn->setVisible(!w.isEmpty());
		warn->setText(w);
		warn->setToolTip(wtip);
		const myobs::CallStatus st = myobs::Calls::Status(call);
		net->setVisible(st.guest && st.netActive);
		if (st.guest && st.netActive)
			net->setText(TR("Calls", "Network: %1").arg(NetworkLine(st)));
	};
	auto *timer = new QTimer(box);
	QObject::connect(timer, &QTimer::timeout, box, update);
	timer->start(700);
	*refresh = update;
	return box;
}

/* ---- «Приглушение зала» ---- */

inline bool DuckDialog(QWidget *parent, obs_source_t *call, const InputList &inputs)
{
	myobs::CallDuck d = myobs::Calls::Get().Duck(call);
	QDialog dlg(parent);
	dlg.setWindowTitle(TR("Calls", "Room ducking — %1").arg(obs_source_get_name(call)));
	dlg.setMinimumWidth(460);
	auto *root = new QVBoxLayout(&dlg);
	auto *intro = new QLabel(TR("Calls", "When the guest talks (their level is above the threshold), the chosen inputs and buses smoothly go down by the set depth and come back when the guest is silent."),
				 &dlg);
	intro->setWordWrap(true);
	root->addWidget(intro);
	auto *on = new QCheckBox(TR("Calls", "Enable ducking"), &dlg);
	on->setChecked(d.enabled);
	root->addWidget(on);

	auto *form = new QFormLayout();
	form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	auto *threshold = new QDoubleSpinBox(&dlg);
	threshold->setRange(-80, 0);
	threshold->setSuffix(TR("Calls", " dB"));
	threshold->setValue(d.thresholdDb);
	auto *level = new QLabel(&dlg);
	auto *thRow = new QHBoxLayout();
	thRow->addWidget(threshold);
	thRow->addWidget(level, 1);
	form->addRow(TR("Calls", "Threshold (guest talks)"), thRow);
	auto *depth = new QDoubleSpinBox(&dlg);
	depth->setRange(1, 60);
	depth->setSuffix(TR("Calls", " dB"));
	depth->setValue(d.depthDb);
	form->addRow(TR("Calls", "Depth"), depth);
	auto ms = [&dlg](int v, int lo, int hi) {
		auto *s = new QSpinBox(&dlg);
		s->setRange(lo, hi);
		s->setSuffix(TR("Calls", " ms"));
		s->setValue(v);
		return s;
	};
	auto *attack = ms((int)d.attackMs, 1, 5000);
	auto *hold = ms((int)d.holdMs, 0, 10000);
	auto *release = ms((int)d.releaseMs, 1, 20000);
	form->addRow(TR("Calls", "Attack (down)"), attack);
	form->addRow(TR("Calls", "Hold"), hold);
	form->addRow(TR("Calls", "Release (up)"), release);
	root->addLayout(form);

	auto *inBox = new QGroupBox(TR("Calls", "Inputs to duck"), &dlg);
	auto *grid = new QGridLayout(inBox);
	std::vector<std::pair<QCheckBox *, obs_source_t *>> inChecks;
	int n = 0;
	for (const auto &[name, src] : inputs) {
		if (src == call || !myobs::SourceHasAudio(src))
			continue;
		auto *c = new QCheckBox(name, inBox);
		c->setChecked(std::find(d.inputs.begin(), d.inputs.end(), src) != d.inputs.end());
		grid->addWidget(c, n / 2, n % 2);
		inChecks.push_back({c, src});
		n++;
	}
	if (!n)
		grid->addWidget(new QLabel(TR("Calls", "no inputs with sound"), inBox), 0, 0);
	root->addWidget(inBox);
	auto *busBox = new QGroupBox(TR("Calls", "Buses to duck (everything on the bus except the guests)"), &dlg);
	auto *busRow = new QHBoxLayout(busBox);
	std::vector<QCheckBox *> busChecks;
	for (int b = 0; b < audioui::BusCount(); b++) {
		auto *c = new QCheckBox(b == 0 ? TR("Calls", "Master") : TR("Calls", "Bus ") + audioui::BusLetter(b), busBox);
		c->setChecked((d.buses >> b) & 1u);
		busRow->addWidget(c);
		busChecks.push_back(c);
	}
	busRow->addStretch(1);
	root->addWidget(busBox);

	auto *timer = new QTimer(&dlg);
	QObject::connect(timer, &QTimer::timeout, &dlg, [&]() {
		const float db = myobs::Calls::Get().GuestPeakDb(call);
		const bool talking = std::isfinite(db) && db > threshold->value();
		level->setText(std::isfinite(db) ? TR("Calls", "guest now: %1 dB%2").arg(db, 0, 'f', 0).arg(talking ? TR("Calls", " — talking") : "")
						 : TR("Calls", "guest now: silence"));
	});
	timer->start(150);

	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
	QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	root->addWidget(bb);
	if (dlg.exec() != QDialog::Accepted)
		return false;
	d.enabled = on->isChecked();
	d.thresholdDb = (float)threshold->value();
	d.depthDb = (float)depth->value();
	d.attackMs = (uint32_t)attack->value();
	d.holdMs = (uint32_t)hold->value();
	d.releaseMs = (uint32_t)release->value();
	d.inputs.clear();
	for (auto &[c, src] : inChecks)
		if (c->isChecked())
			d.inputs.push_back(src);
	d.buses = 0;
	for (size_t b = 0; b < busChecks.size(); b++)
		if (busChecks[b]->isChecked())
			d.buses |= 1u << b;
	myobs::Calls::Get().SetDuck(call, d);
	SaveDuck(call, d, inputs);
	return true;
}

/* ---- «Возврат гостю» (the tile's menu item): the same two choices in a small window ---- */

inline bool ReturnDialog(QWidget *parent, obs_source_t *call, const Ctx &ctx)
{
	QDialog dlg(parent);
	dlg.setWindowTitle(TR("Calls", "Return feed to the guest — %1").arg(obs_source_get_name(call)));
	auto *root = new QVBoxLayout(&dlg);
	auto *intro = new QLabel(TR("Calls", "What the guest sees and hears. Both change at once during the call: the link and the connection stay."), &dlg);
	intro->setWordWrap(true);
	root->addWidget(intro);
	auto *form = new QFormLayout();
	form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	form->setRowWrapPolicy(QFormLayout::WrapLongRows);
	auto *video = new QComboBox(&dlg);
	video->setMaxVisibleItems(20);
	FillVideo(video, call, ctx);
	form->addRow(RowLabel(TR("Calls", "Video to the guest"), &dlg), video);
	auto *sound = new QComboBox(&dlg);
	sound->setMaxVisibleItems(20);
	FillSound(sound, call);
	form->addRow(RowLabel(TR("Calls", "Sound to the guest"), &dlg), sound);
	root->addLayout(form);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
	QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	root->addWidget(bb);
	if (dlg.exec() != QDialog::Accepted)
		return false;
	SetVideo(call, video->currentData().toInt(), ctx);
	SetSound(call, sound->currentData().toInt(), ctx);
	return true;
}

} // namespace callsui
