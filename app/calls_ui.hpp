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

/* after the inputs are (re)created: ducking and return options of every call */
inline void Apply(obs_source_t *call, const InputList &inputs)
{
	myobs::Calls &calls = myobs::Calls::Get();
	calls.SetDuck(call, LoadDuck(call, inputs));
	OBSDataAutoRelease s = obs_source_get_settings(call);
	myobs::CallReturn r;
	r.video = obs_data_get_bool(s, "myobs_return_video");
	r.source = (myobs::ReturnVideo)std::clamp((int)obs_data_get_int(s, "myobs_return_source"), 0, 5);
	const QString input = QString::fromUtf8(obs_data_get_string(s, "myobs_return_input"));
	if (r.source == myobs::ReturnVideo::Input) {
		for (const auto &[name, src] : inputs)
			if (name == input && src != call)
				r.input = src;
		if (!r.input)
			r.source = myobs::ReturnVideo::None;
	}
	calls.SetReturn(call, r);
}

/* ---- guest link box (top of the call's properties) ---- */

inline QWidget *LinkBox(QWidget *parent, obs_source_t *call, std::function<void()> *refresh)
{
	auto *box = new QFrame(parent);
	auto *v = new QVBoxLayout(box);
	v->setContentsMargins(0, 0, 0, 6);
	auto *title = new QLabel(TR("Calls", "<b>Guest link</b> — send it to the guest (messenger, e-mail). The guest opens it on a phone or computer (Chrome, Safari, Edge), allows the camera and microphone and presses the start button — and appears in this input right away."),
				 box);
	title->setWordWrap(true);
	v->addWidget(title);
	auto *row = new QHBoxLayout();
	auto *link = new QLineEdit(box);
	link->setReadOnly(true);
	row->addWidget(link, 1);
	auto *copy = new QPushButton(TR("Calls", "Copy"), box);
	row->addWidget(copy);
	v->addLayout(row);
	/* quality the guest is asked for; the receiver adapts below it to his network */
	auto *qrow = new QHBoxLayout();
	auto *qlabel = new QLabel(TR("Calls", "Guest quality"), box);
	qrow->addWidget(qlabel);
	auto *quality = new QComboBox(box);
	for (int q = 0; q < myobs::kCallQualityCount; q++)
		quality->addItem(QualityText(q), q);
	quality->setCurrentIndex(myobs::Calls::Quality(call));
	quality->setToolTip(TR("Calls", "The largest picture and bit rate the guest is asked to send. The program measures the guest's network (loss, delay) and asks him for less when it cannot carry it, so the picture does not freeze. «Medium» suits a phone on a mobile network; «High» and «Maximum» need a good Wi-Fi or a cable."));
	qrow->addWidget(quality, 1);
	v->addLayout(qrow);
	QObject::connect(quality, &QComboBox::currentIndexChanged, box,
			 [call, quality](int) { myobs::Calls::SetQuality(call, quality->currentData().toInt()); });
	auto *state = new QLabel(box);
	state->setWordWrap(true);
	v->addWidget(state);
	auto *net = new QLabel(box);
	net->setWordWrap(true);
	v->addWidget(net);
	QObject::connect(copy, &QPushButton::clicked, box, [link, copy]() {
		QGuiApplication::clipboard()->setText(link->text());
		copy->setText(TR("Calls", "Copied"));
		QTimer::singleShot(1500, copy, [copy]() { copy->setText(TR("Calls", "Copy")); });
	});
	auto update = [link, state, net, call]() {
		const QString l = Link(call);
		link->setText(l.isEmpty() ? TR("Calls", "Enter the Stream ID below") : l);
		QString tip;
		QColor c;
		const QString text = StatusText(call, &tip, &c);
		state->setText(TR("Calls", "State: <span style='color:%1'><b>%2</b></span>").arg(c.name(), text.toHtmlEscaped()));
		state->setToolTip(tip);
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

/* ---- «Возврат гостю» ---- */

/* the same QSettings entry the mixer keeps for its bus → call destinations */
inline void SaveBusToCall(int bus, const QString &sinkId, bool on)
{
	QJsonObject o = QJsonDocument::fromJson(QSettings().value("mixer/busCalls").toByteArray()).object();
	uint32_t m = (uint32_t)o[sinkId].toInt(0);
	m = on ? (m | (1u << bus)) : (m & ~(1u << bus));
	o[sinkId] = (int)m;
	QSettings().setValue("mixer/busCalls", QJsonDocument(o).toJson(QJsonDocument::Compact));
}

/* mixMinus(bus): the program takes the call itself off that bus (the guest must not hear himself) */
inline bool ReturnDialog(QWidget *parent, obs_source_t *call, myobs::AudioBus &audio,
			 const std::function<void(int)> &mixMinus, const InputList &inputs = {})
{
	const std::string sink = myobs::Calls::SinkId(call);
	QDialog dlg(parent);
	dlg.setWindowTitle(TR("Calls", "Return feed to the guest — %1").arg(obs_source_get_name(call)));
	dlg.setMinimumWidth(460);
	auto *root = new QVBoxLayout(&dlg);
	auto *intro = new QLabel(TR("Calls", "The guest hears the chosen bus without himself (mix-minus, also through buses mixed into Master with «M»); the stream keeps the guest. If needed he sees the program picture. A bus can also be sent to a call from the mixer (bus destination → a call / all calls)."),
				 &dlg);
	intro->setWordWrap(true);
	root->addWidget(intro);
	auto *busBox = new QGroupBox(TR("Calls", "Sound to the guest"), &dlg);
	auto *bl = new QVBoxLayout(busBox);
	auto *none = new QRadioButton(TR("Calls", "No return feed"), busBox);
	bl->addWidget(none);
	std::vector<QRadioButton *> radios;
	int current = -1;
	for (int b = 0; b < audioui::BusCount(); b++)
		if (audio.BusToSink(b, sink) && current < 0)
			current = b;
	for (int b = 0; b < audioui::BusCount(); b++) {
		auto *r = new QRadioButton(b == 0 ? TR("Calls", "Master minus the guest (the whole program without the guest himself)")
						  : TR("Calls", "Bus %1 minus the guest").arg(audioui::BusLetter(b)),
					   busBox);
		r->setChecked(b == current);
		bl->addWidget(r);
		radios.push_back(r);
	}
	none->setChecked(current < 0);
	bool allCalls = false;
	for (int b = 0; b < audioui::BusCount(); b++)
		allCalls = allCalls || audio.BusToAllCalls(b);
	if (allCalls) {
		auto *note = new QLabel(TR("Calls", "The mixer has a bus sent to «All calls» — it goes to this guest too."), busBox);
		note->setWordWrap(true);
		bl->addWidget(note);
	}
	root->addWidget(busBox);
	auto *video = new QCheckBox(TR("Calls", "Program picture to the guest (video return)"), &dlg);
	video->setChecked(myobs::Calls::Get().Return(call).video);
	root->addWidget(video);
	/* what that picture is (triggers «Send to the guest» can change it during the show) */
	auto *pictureRow = new QHBoxLayout();
	auto *pictureLabel = new QLabel(TR("Calls", "The guest sees"), &dlg);
	auto *picture = new QComboBox(&dlg);
	{
		using V = myobs::ReturnVideo;
		const myobs::CallReturn cur = myobs::Calls::Get().Return(call);
		picture->addItem(TR("Calls", "Program"), (int)V::Program);
		picture->addItem(TR("Calls", "Program without overlays"), (int)V::Clean);
		picture->addItem(TR("Calls", "Preview"), (int)V::Preview);
		picture->addItem(TR("Calls", "Multiview"), (int)V::Multiview);
		for (size_t i = 0; i < inputs.size(); i++)
			if (inputs[i].second != call)
				picture->addItem(TR("Calls", "Input: %1").arg(inputs[i].first), 100 + (int)i);
		picture->addItem(TR("Calls", "Nothing (black)"), (int)V::None);
		int data = (int)cur.source;
		if (cur.source == V::Input)
			for (size_t i = 0; i < inputs.size(); i++)
				if (inputs[i].second == cur.input)
					data = 100 + (int)i;
		picture->setCurrentIndex(std::max(0, picture->findData(data)));
	}
	picture->setEnabled(video->isChecked());
	QObject::connect(video, &QCheckBox::toggled, picture, &QWidget::setEnabled);
	pictureRow->addWidget(pictureLabel);
	pictureRow->addWidget(picture, 1);
	root->addLayout(pictureRow);
	auto *linkNote = new QLabel(&dlg);
	linkNote->setWordWrap(true);
	root->addWidget(linkNote);
	auto *linkRow = new QHBoxLayout();
	auto *link = new QLineEdit(&dlg);
	link->setReadOnly(true);
	auto *copy = new QPushButton(TR("Calls", "Copy"), &dlg);
	linkRow->addWidget(link, 1);
	linkRow->addWidget(copy);
	root->addLayout(linkRow);
	auto refreshLink = [&]() {
		link->setText(QString::fromStdString(myobs::Calls::GuestLink(call, {video->isChecked()})));
		linkNote->setText(video->isChecked() != myobs::Calls::Get().Return(call).video
					  ? TR("Calls", "Video return changes the guest link: after «OK» send the new link to the guest.")
					  : TR("Calls", "Guest link (already includes the return feed):"));
	};
	refreshLink();
	QObject::connect(video, &QCheckBox::toggled, &dlg, refreshLink);
	QObject::connect(copy, &QPushButton::clicked, &dlg, [&]() { QGuiApplication::clipboard()->setText(link->text()); });
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
	QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	root->addWidget(bb);
	if (dlg.exec() != QDialog::Accepted)
		return false;
	int chosen = -1;
	for (size_t b = 0; b < radios.size(); b++)
		if (radios[b]->isChecked())
			chosen = (int)b;
	for (int b = 0; b < (int)myobs::kMaxBuses; b++) {
		const bool on = b == chosen;
		if (audio.BusToSink(b, sink) != on) {
			audio.SetBusToSink(b, sink, on);
			SaveBusToCall(b, QString::fromStdString(sink), on);
		}
	}
	if (chosen >= 0 && mixMinus)
		mixMinus(chosen);
	myobs::CallReturn r;
	r.video = video->isChecked();
	const int p = picture->currentData().toInt();
	QString inputName;
	if (p >= 100) {
		r.source = myobs::ReturnVideo::Input;
		r.input = inputs[(size_t)(p - 100)].second;
		inputName = inputs[(size_t)(p - 100)].first;
	} else {
		r.source = (myobs::ReturnVideo)p;
	}
	OBSDataAutoRelease s = obs_data_create();
	obs_data_set_bool(s, "myobs_return_video", r.video);
	obs_data_set_int(s, "myobs_return_source", (int)r.source);
	obs_data_set_string(s, "myobs_return_input", inputName.toUtf8().constData());
	obs_source_update(call, s);
	myobs::Calls::Get().SetReturn(call, r);
	myobs::Calls::Get().Update();
	return true;
}

} // namespace callsui
