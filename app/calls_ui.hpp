/* Calls (VDO.Ninja) in the program: guest link box, call status on the tile, the call's own settings
 * windows (ducking of the room, return feed to the guest). The engine side is core/calls.hpp.
 *
 * Saved with the call input's own settings (so the project keeps them):
 *   myobs_duck_on, myobs_duck_threshold, myobs_duck_depth, myobs_duck_attack, myobs_duck_hold,
 *   myobs_duck_release, myobs_duck_buses, myobs_duck_inputs (input names), myobs_return_video,
 *   myobs_return_source (what the picture shows: myobs::ReturnVideo), myobs_return_input (input name).
 * The return bus itself is a bus destination of the mixer (sink "call:<id>", QSettings mixer/busCalls). */
#pragma once

#include <obs.hpp>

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

/* what the tile and the link box say about the call */
inline QString StatusText(obs_source_t *call, QString *tip = nullptr, QColor *color = nullptr)
{
	const myobs::CallStatus st = myobs::Calls::Status(call);
	QString text;
	QColor c("#9aa0a6");
	if (!st.known) {
		text = "модуль звонков не загружен";
		c = QColor("#e0312b");
	} else if (!st.running) {
		text = "не запущен";
	} else if (!st.signaling) {
		text = "нет связи с сервером";
		c = QColor("#e0312b");
	} else if (!st.guest) {
		text = "ждём гостя";
		c = QColor("#e0a32b");
	} else if (st.videoFrames == 0 && st.audioFrames == 0) {
		text = "гость подключается";
		c = QColor("#e0a32b");
	} else {
		text = "гость на связи";
		c = QColor("#2bb24c");
	}
	std::string err;
	const bool ret = myobs::Calls::Get().ReturnRunning(call, &err);
	if (ret)
		text += " · возврат";
	else if (!err.empty() && myobs::Calls::Get().ReturnBuses(call))
		text += " · возврат: ошибка";
	if (tip)
		*tip = QString("Звонок %1\n%2\nКадров видео: %3 (%4×%5), звука: %6\nВозврат гостю: %7")
			       .arg(QString::fromStdString(myobs::Calls::StreamId(call)))
			       .arg(QString::fromStdString(st.event))
			       .arg(st.videoFrames)
			       .arg(st.width)
			       .arg(st.height)
			       .arg(st.audioFrames)
			       .arg(ret ? QString("идёт") : err.empty() ? QString("выключен") : QString::fromStdString(err));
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
	auto *title = new QLabel("<b>Ссылка для гостя</b> — отправьте её гостю (мессенджер, почта). Гость открывает её "
				 "на телефоне или компьютере (Chrome, Safari, Edge), разрешает камеру и микрофон и нажимает "
				 "кнопку старта — и сразу появляется в этом входе.",
				 box);
	title->setWordWrap(true);
	v->addWidget(title);
	auto *row = new QHBoxLayout();
	auto *link = new QLineEdit(box);
	link->setReadOnly(true);
	row->addWidget(link, 1);
	auto *copy = new QPushButton("Копировать", box);
	row->addWidget(copy);
	v->addLayout(row);
	auto *state = new QLabel(box);
	state->setWordWrap(true);
	v->addWidget(state);
	QObject::connect(copy, &QPushButton::clicked, box, [link, copy]() {
		QGuiApplication::clipboard()->setText(link->text());
		copy->setText("Скопировано");
		QTimer::singleShot(1500, copy, [copy]() { copy->setText("Копировать"); });
	});
	auto update = [link, state, call]() {
		const QString l = Link(call);
		link->setText(l.isEmpty() ? QString("Укажите Stream ID ниже") : l);
		QString tip;
		QColor c;
		const QString text = StatusText(call, &tip, &c);
		state->setText(QString("Состояние: <span style='color:%1'><b>%2</b></span>").arg(c.name(), text.toHtmlEscaped()));
		state->setToolTip(tip);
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
	dlg.setWindowTitle(QString("Приглушение зала — %1").arg(obs_source_get_name(call)));
	dlg.setMinimumWidth(460);
	auto *root = new QVBoxLayout(&dlg);
	auto *intro = new QLabel("Когда гость говорит (его уровень выше порога), выбранные входы и шины плавно "
				 "уходят вниз на заданную глубину и возвращаются, когда гость замолчал.",
				 &dlg);
	intro->setWordWrap(true);
	root->addWidget(intro);
	auto *on = new QCheckBox("Включить приглушение", &dlg);
	on->setChecked(d.enabled);
	root->addWidget(on);

	auto *form = new QFormLayout();
	form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	auto *threshold = new QDoubleSpinBox(&dlg);
	threshold->setRange(-80, 0);
	threshold->setSuffix(" дБ");
	threshold->setValue(d.thresholdDb);
	auto *level = new QLabel(&dlg);
	auto *thRow = new QHBoxLayout();
	thRow->addWidget(threshold);
	thRow->addWidget(level, 1);
	form->addRow("Порог (гость говорит)", thRow);
	auto *depth = new QDoubleSpinBox(&dlg);
	depth->setRange(1, 60);
	depth->setSuffix(" дБ");
	depth->setValue(d.depthDb);
	form->addRow("Глубина", depth);
	auto ms = [&dlg](int v, int lo, int hi) {
		auto *s = new QSpinBox(&dlg);
		s->setRange(lo, hi);
		s->setSuffix(" мс");
		s->setValue(v);
		return s;
	};
	auto *attack = ms((int)d.attackMs, 1, 5000);
	auto *hold = ms((int)d.holdMs, 0, 10000);
	auto *release = ms((int)d.releaseMs, 1, 20000);
	form->addRow("Атака (вниз)", attack);
	form->addRow("Удержание", hold);
	form->addRow("Возврат (вверх)", release);
	root->addLayout(form);

	auto *inBox = new QGroupBox("Какие входы приглушать", &dlg);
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
		grid->addWidget(new QLabel("нет входов со звуком", inBox), 0, 0);
	root->addWidget(inBox);
	auto *busBox = new QGroupBox("Какие шины приглушать (всё на шине, кроме гостей)", &dlg);
	auto *busRow = new QHBoxLayout(busBox);
	std::vector<QCheckBox *> busChecks;
	for (int b = 0; b < audioui::BusCount(); b++) {
		auto *c = new QCheckBox(b == 0 ? QString("Мастер") : "Шина " + audioui::BusLetter(b), busBox);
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
		level->setText(std::isfinite(db) ? QString("гость сейчас: %1 дБ%2").arg(db, 0, 'f', 0).arg(talking ? " — говорит" : "")
						 : QString("гость сейчас: тишина"));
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
	dlg.setWindowTitle(QString("Возврат гостю — %1").arg(obs_source_get_name(call)));
	dlg.setMinimumWidth(460);
	auto *root = new QVBoxLayout(&dlg);
	auto *intro = new QLabel("Гость слышит выбранную шину (микс-минус: шина без него самого — вход звонка с неё "
				 "снимается автоматически) и, если нужно, видит картинку программы. Шину в звонок можно "
				 "направить и из микшера (назначение шины → звонок / все звонки).",
				 &dlg);
	intro->setWordWrap(true);
	root->addWidget(intro);
	auto *busBox = new QGroupBox("Звук гостю", &dlg);
	auto *bl = new QVBoxLayout(busBox);
	auto *none = new QRadioButton("Без возврата", busBox);
	bl->addWidget(none);
	std::vector<QRadioButton *> radios;
	int current = -1;
	for (int b = 0; b < audioui::BusCount(); b++)
		if (audio.BusToSink(b, sink) && current < 0)
			current = b;
	for (int b = 0; b < audioui::BusCount(); b++) {
		auto *r = new QRadioButton(b == 0 ? QString("Мастер (весь эфир)") : "Шина " + audioui::BusLetter(b), busBox);
		r->setChecked(b == current);
		bl->addWidget(r);
		radios.push_back(r);
	}
	none->setChecked(current < 0);
	bool allCalls = false;
	for (int b = 0; b < audioui::BusCount(); b++)
		allCalls = allCalls || audio.BusToAllCalls(b);
	if (allCalls) {
		auto *note = new QLabel("В микшере есть шина с назначением «Все звонки» — она тоже идёт этому гостю.", busBox);
		note->setWordWrap(true);
		bl->addWidget(note);
	}
	root->addWidget(busBox);
	auto *video = new QCheckBox("Картинка программы гостю (видео-возврат)", &dlg);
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
	auto *copy = new QPushButton("Копировать", &dlg);
	linkRow->addWidget(link, 1);
	linkRow->addWidget(copy);
	root->addLayout(linkRow);
	auto refreshLink = [&]() {
		link->setText(QString::fromStdString(myobs::Calls::GuestLink(call, {video->isChecked()})));
		linkNote->setText(video->isChecked() != myobs::Calls::Get().Return(call).video
					  ? "Видео-возврат меняет ссылку гостя: после «OK» отправьте гостю новую ссылку."
					  : "Ссылка гостя (уже учитывает возврат):");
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
