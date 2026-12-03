/* «Send OSC» in plain words: Device (a saved one or by hand), Computer (IP), Port, Command (OSC address),
 * Value (no value / whole number / fraction / text / on-off). Used by the trigger editor and the hot key /
 * MIDI dialogs (FunctionPicker, command osc/send), the tile menu «On air: send OSC…» and Settings → OSC.
 * «Send now» sends the message at once; the small monitor under it shows what went out and what came in.
 * The command line stays «osc/send <device | ip:port> <address> [value]» (core/osc.hpp). */
#pragma once

#include "i18n.hpp"

#include "osc.hpp"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <functional>
#include <string>
#include <vector>

namespace oscui {

inline QString ValueTypeName(myobs::OscValueType t)
{
	using T = myobs::OscValueType;
	switch (t) {
	case T::None:
		return TR("Osc", "no value");
	case T::Int:
		return TR("Osc", "number (1, 2, 3…)");
	case T::Float:
		return TR("Osc", "fraction (0.5)");
	case T::Text:
		return TR("Osc", "text");
	case T::OnOff:
		return TR("Osc", "on / off");
	case T::Words:
		return TR("Osc", "several values (separated by spaces)");
	}
	return {};
}

/* one line: where the examples of the presets come from, for tool tips */
inline QString PresetExamples(const myobs::OscDevicePreset &p)
{
	QStringList lines;
	lines << QString("%1 — %2 %3").arg(QString::fromUtf8(p.name)).arg(TR("Osc", "port")).arg(p.port);
	for (const myobs::OscExample &e : p.examples)
		lines << QString("  %1 %2 — %3").arg(QString::fromUtf8(e.address), QString::fromUtf8(e.value), i18n::TrCore(QString::fromUtf8(e.what)));
	lines << i18n::TrCore(QString::fromUtf8(p.hint));
	return lines.join('\n');
}

class SendForm : public QWidget {
public:
	explicit SendForm(QWidget *parent, bool withMonitor = true) : QWidget(parent)
	{
		setObjectName("oscSendForm");
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		auto *f = new QFormLayout();
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		v->addLayout(f);

		device_ = new QComboBox(this);
		device_->setObjectName("oscDevice");
		device_->setToolTip(TR("Osc", "A device saved in Settings → OSC, or «by hand»: the computer and port below"));
		f->addRow(Label(TR("Osc", "Device")), device_);

		auto *addrRow = new QHBoxLayout();
		host_ = new QLineEdit("127.0.0.1", this);
		host_->setObjectName("oscHost");
		host_->setPlaceholderText("127.0.0.1");
		host_->setToolTip(TR("Osc", "127.0.0.1 — this same computer; another computer: its IP, for example 192.168.1.20"));
		port_ = new QSpinBox(this);
		port_->setObjectName("oscPort");
		port_->setRange(1, 65535);
		port_->setValue(7000);
		addrRow->addWidget(host_, 1);
		addrRow->addWidget(new QLabel(TR("Osc", "Port"), this));
		addrRow->addWidget(port_);
		f->addRow(Label(TR("Osc", "Computer (IP)")), addrRow);

		address_ = new QComboBox(this);
		address_->setObjectName("oscAddress");
		address_->setEditable(true);
		address_->setInsertPolicy(QComboBox::NoInsert);
		address_->lineEdit()->setPlaceholderText("/composition/layers/1/clips/1/connect");
		address_->setToolTip(TR("Osc", "What to do there: the OSC address, it begins with /. The list has examples for the chosen device."));
		f->addRow(Label(TR("Osc", "Command (OSC address)")), address_);

		auto *valRow = new QHBoxLayout();
		type_ = new QComboBox(this);
		type_->setObjectName("oscValueType");
		using T = myobs::OscValueType;
		for (T t : {T::None, T::Int, T::Float, T::Text, T::OnOff, T::Words})
			type_->addItem(ValueTypeName(t), (int)t);
		value_ = new QLineEdit(this);
		value_->setObjectName("oscValue");
		onOff_ = new QComboBox(this);
		onOff_->setObjectName("oscOnOff");
		onOff_->addItem(TR("Osc", "on (true)"), "true");
		onOff_->addItem(TR("Osc", "off (false)"), "false");
		valRow->addWidget(type_);
		valRow->addWidget(value_, 1);
		valRow->addWidget(onOff_, 1);
		f->addRow(Label(TR("Osc", "Value")), valRow);

		hint_ = new QLabel(this);
		hint_->setObjectName("oscHint");
		hint_->setWordWrap(true);
		hint_->setStyleSheet("color: #8a8f97;");
		hint_->setTextInteractionFlags(Qt::TextSelectableByMouse);
		v->addWidget(hint_);

		auto *sendRow = new QHBoxLayout();
		send_ = new QPushButton(TR("Osc", "Send now"), this);
		send_->setObjectName("oscSendNow");
		send_->setAutoDefault(false);
		send_->setToolTip(TR("Osc", "A test: sends this message at once"));
		result_ = new QLabel(this);
		result_->setWordWrap(true);
		sendRow->addWidget(send_);
		sendRow->addWidget(result_, 1);
		v->addLayout(sendRow);
		if (withMonitor) {
			monitor_ = new QPlainTextEdit(this);
			monitor_->setObjectName("oscFormMonitor");
			monitor_->setReadOnly(true);
			monitor_->setLineWrapMode(QPlainTextEdit::NoWrap);
			monitor_->setPlaceholderText(TR("Osc", "Sent → and received ← messages appear here"));
			monitor_->setFixedHeight(monitor_->fontMetrics().lineSpacing() * 5 + 12);
			v->addWidget(monitor_);
			auto *t = new QTimer(this);
			t->setInterval(300);
			connect(t, &QTimer::timeout, this, [this]() { RefreshMonitor(); });
			t->start();
		}

		FillDevices();
		connect(device_, &QComboBox::currentIndexChanged, this, [this]() {
			DeviceChosen();
			Edited();
		});
		connect(host_, &QLineEdit::textChanged, this, [this]() { Edited(); });
		connect(port_, &QSpinBox::valueChanged, this, [this]() {
			Edited();
			FillExamples();
		});
		connect(address_, &QComboBox::activated, this, [this](int i) { ExampleChosen(i); });
		connect(address_, &QComboBox::editTextChanged, this, [this]() { Edited(); });
		connect(type_, &QComboBox::currentIndexChanged, this, [this]() {
			UpdateValueEditor();
			Edited();
		});
		connect(value_, &QLineEdit::textChanged, this, [this]() { Edited(); });
		connect(onOff_, &QComboBox::currentIndexChanged, this, [this]() { Edited(); });
		connect(send_, &QPushButton::clicked, this, [this]() { SendNow(); });
		DeviceChosen();
		UpdateValueEditor();
		UpdateHint();
	}

	std::function<void()> onChanged;

	/* the three values of osc/send: device name or ip:port, address, value word */
	std::vector<std::string> Values() const
	{
		return {Target(), address_->currentText().trimmed().toStdString(), ValueWord()};
	}
	QString Line() const { return QString::fromStdString(myobs::FormatCommandLine("osc/send", Values())); }

	void SetValues(const std::vector<std::string> &values)
	{
		loading_ = true;
		const QString target = values.size() > 0 ? QString::fromStdString(values[0]) : QString();
		int at = target.isEmpty() ? -1 : device_->findData(target);
		if (at < 0 && !target.isEmpty()) {
			bool number = false;
			const int n = target.toInt(&number);
			if (number && n >= 1 && n < device_->count()) /* the device's number from 1 */
				at = n;
		}
		if (at >= 0) {
			device_->setCurrentIndex(at);
		} else {
			device_->setCurrentIndex(0);
			const int colon = target.lastIndexOf(':');
			if (colon > 0) {
				host_->setText(target.left(colon));
				port_->setValue(std::clamp(target.mid(colon + 1).toInt(), 1, 65535));
			} else if (!target.isEmpty()) {
				host_->setText(target);
			}
		}
		DeviceChosen();
		FillExamples();
		address_->setEditText(values.size() > 1 ? QString::fromStdString(values[1]) : QString());
		/* the value: one typed word, or several words of an older line */
		std::string rest;
		for (size_t i = 2; i < values.size(); i++)
			rest += (rest.empty() ? "" : " ") + values[i];
		std::string v;
		const myobs::OscValueType t = myobs::ParseOscValue(rest, v);
		type_->setCurrentIndex(std::max(0, type_->findData((int)t)));
		if (t == myobs::OscValueType::OnOff)
			onOff_->setCurrentIndex(v == "false" ? 1 : 0);
		else
			value_->setText(QString::fromStdString(v));
		UpdateValueEditor();
		loading_ = false;
		UpdateHint();
	}

	/* demo / tests: the device list again (Settings changed) */
	void FillDevices()
	{
		const QString keep = device_->currentData().toString();
		device_->blockSignals(true);
		device_->clear();
		device_->addItem(TR("Osc", "— by hand (computer and port below) —"), QString());
		for (const myobs::OscTarget &t : myobs::OscTargets()) {
			const QString name = QString::fromStdString(t.name);
			if (name.isEmpty())
				continue;
			device_->addItem(QString("%1 — %2:%3").arg(name, QString::fromStdString(t.host)).arg(t.port), name);
		}
		device_->setCurrentIndex(std::max(0, device_->findData(keep)));
		device_->blockSignals(false);
	}

	QPushButton *SendButton() const { return send_; }

private:
	QLabel *Label(const QString &text)
	{
		auto *l = new QLabel(text, this);
		l->setWordWrap(true);
		return l;
	}

	const myobs::OscTarget *Device(std::vector<myobs::OscTarget> &all) const
	{
		all = myobs::OscTargets();
		const std::string name = device_->currentData().toString().toStdString();
		for (const myobs::OscTarget &t : all)
			if (!name.empty() && t.name == name)
				return &t;
		return nullptr;
	}

	/* the preset of the device chosen or of the port typed (7000 Resolume, 53000 QLab, 12321 Companion) */
	const myobs::OscDevicePreset *Preset() const
	{
		std::vector<myobs::OscTarget> all;
		if (const myobs::OscTarget *d = Device(all)) {
			if (const myobs::OscDevicePreset *p = myobs::FindOscDevicePreset(d->kind))
				return p;
			for (const myobs::OscDevicePreset &p : myobs::OscDevicePresets())
				if (p.port == d->port)
					return &p;
			return nullptr;
		}
		for (const myobs::OscDevicePreset &p : myobs::OscDevicePresets())
			if (p.port == port_->value())
				return &p;
		return nullptr;
	}

	std::string Target() const
	{
		const QString name = device_->currentData().toString();
		if (!name.isEmpty())
			return name.toStdString();
		const QString host = host_->text().trimmed().isEmpty() ? QString("127.0.0.1") : host_->text().trimmed();
		return QString("%1:%2").arg(host).arg(port_->value()).toStdString();
	}

	std::string ValueWord() const
	{
		const auto t = (myobs::OscValueType)type_->currentData().toInt();
		if (t == myobs::OscValueType::OnOff)
			return myobs::OscValueWord(t, onOff_->currentData().toString().toStdString());
		return myobs::OscValueWord(t, value_->text().trimmed().toStdString());
	}

	void DeviceChosen()
	{
		std::vector<myobs::OscTarget> all;
		const myobs::OscTarget *d = Device(all);
		host_->setEnabled(!d);
		port_->setEnabled(!d);
		if (d) {
			host_->setText(QString::fromStdString(d->host));
			port_->blockSignals(true);
			port_->setValue(d->port);
			port_->blockSignals(false);
		}
		FillExamples();
	}

	void FillExamples()
	{
		const QString keep = address_->currentText();
		address_->blockSignals(true);
		address_->clear();
		const myobs::OscDevicePreset *mine = Preset();
		auto add = [this](const myobs::OscDevicePreset &p) {
			for (const myobs::OscExample &e : p.examples) {
				const QString value = QString::fromUtf8(e.value);
				address_->addItem(QString("%1%2   — %3: %4")
							  .arg(QString::fromUtf8(e.address), value.isEmpty() ? QString() : " " + value,
							       QString::fromUtf8(p.name), i18n::TrCore(QString::fromUtf8(e.what))),
						  QString::fromUtf8(e.address));
				address_->setItemData(address_->count() - 1, QVariant::fromValue(QStringList{QString::number((int)e.type), value}),
						      Qt::UserRole + 1);
			}
		};
		if (mine)
			add(*mine);
		for (const myobs::OscDevicePreset &p : myobs::OscDevicePresets())
			if (&p != mine)
				add(p);
		address_->setEditText(keep);
		address_->blockSignals(false);
		UpdateHint();
	}

	/* an example picked: its address, and its value type and value */
	void ExampleChosen(int i)
	{
		if (i < 0)
			return;
		const QString address = address_->itemData(i).toString();
		const QStringList tv = address_->itemData(i, Qt::UserRole + 1).toStringList();
		address_->setEditText(address);
		if (tv.size() == 2) {
			type_->setCurrentIndex(std::max(0, type_->findData(tv[0].toInt())));
			value_->setText(tv[1]);
		}
		Edited();
	}

	void UpdateValueEditor()
	{
		using T = myobs::OscValueType;
		const auto t = (T)type_->currentData().toInt();
		value_->setVisible(t != T::None && t != T::OnOff);
		onOff_->setVisible(t == T::OnOff);
		value_->setPlaceholderText(t == T::Int ? "1" : t == T::Float ? "0.5" : t == T::Text ? TR("Osc", "text") : "1 0.5 text");
	}

	void UpdateHint()
	{
		const myobs::OscDevicePreset *p = Preset();
		QString text;
		if (p) {
			const myobs::OscExample &e = p->examples.front();
			text = TR("Osc", "%1: port %2. Example: %3 %4 — %5. %6")
				       .arg(QString::fromUtf8(p->name))
				       .arg(p->port)
				       .arg(QString::fromUtf8(e.address), QString::fromUtf8(e.value), i18n::TrCore(QString::fromUtf8(e.what)), i18n::TrCore(QString::fromUtf8(p->hint)));
		} else {
			text = TR("Osc", "Example: Resolume — 127.0.0.1, port 7000, /composition/layers/1/clips/1/connect, number 1. QLab — port 53000, /go, no value. Companion — port 12321, /location/1/0/0/press.");
		}
		hint_->setText(text);
		hint_->setToolTip(p ? PresetExamples(*p) : QString());
	}

	void Edited()
	{
		if (loading_)
			return;
		UpdateHint();
		if (onChanged)
			onChanged();
	}

	void SendNow()
	{
		std::string host;
		uint16_t port = 0;
		const std::vector<std::string> v = Values();
		if (!myobs::ResolveOscTarget(v[0], host, port)) {
			result_->setText(TR("Osc", "No such device"));
			return;
		}
		if (v[1].empty() || v[1][0] != '/') {
			result_->setText(TR("Osc", "The command must begin with /"));
			return;
		}
		const bool ok = myobs::Commands().RunLine(Line().toStdString());
		result_->setText(ok ? TR("Osc", "Sent to %1:%2").arg(QString::fromStdString(host)).arg(port)
				    : TR("Osc", "Not sent to %1:%2 (check the computer's address)").arg(QString::fromStdString(host)).arg(port));
		RefreshMonitor();
	}

	void RefreshMonitor()
	{
		if (!monitor_)
			return;
		const uint64_t n = myobs::OscLogCount();
		if (n == shown_)
			return;
		shown_ = n;
		QStringList lines;
		for (const std::string &l : myobs::OscLogRecent(20))
			lines << QString::fromStdString(l);
		monitor_->setPlainText(lines.join('\n'));
		monitor_->moveCursor(QTextCursor::End);
	}

	QComboBox *device_ = nullptr, *address_ = nullptr, *type_ = nullptr, *onOff_ = nullptr;
	QLineEdit *host_ = nullptr, *value_ = nullptr;
	QSpinBox *port_ = nullptr;
	QLabel *hint_ = nullptr, *result_ = nullptr;
	QPushButton *send_ = nullptr;
	QPlainTextEdit *monitor_ = nullptr;
	uint64_t shown_ = ~0ull;
	bool loading_ = false;
};

} // namespace oscui
