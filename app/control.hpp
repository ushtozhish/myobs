/* Remote control over OSC (core/osc.hpp) and the «Настройки → OSC» page.
 * The commands themselves: appcommands.hpp (core/commands.hpp).
 *
 * OSC: a UDP server (port in «Настройки → OSC», default 8000). Messages /myobs/<command>
 * are run on the UI thread. Feedback (optional) goes to a set address:
 *   /myobs/tally/program n, /myobs/tally/preview n (input number from 1, 0 = none),
 *   /myobs/record/state 1|0 - on every change and once a second.
 * Remote-control settings belong to the computer (QSettings "control/..."), not to the project. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>
#include <util/base.h>

#include "commands.hpp"
#include "osc.hpp"
#include "osc_ui.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QFormLayout>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <QDateTime>

#include <algorithm>
#include <functional>

namespace control {

/* ---- OSC ---- */

/* OSC targets for «osc/send» (show control: Resolume, QLab, lighting desks, Companion); this computer */
inline std::vector<myobs::OscTarget> LoadOscTargets()
{
	std::vector<myobs::OscTarget> out;
	for (const auto &v : QJsonDocument::fromJson(QSettings().value("control/oscTargets").toByteArray()).array()) {
		const QJsonObject o = v.toObject();
		myobs::OscTarget t;
		t.name = o["name"].toString().trimmed().toStdString();
		t.host = o["host"].toString().trimmed().toStdString();
		t.port = (uint16_t)std::clamp(o["port"].toInt(7000), 1, 65535);
		t.kind = o["kind"].toString().toStdString();
		if (!t.name.empty() || !t.host.empty())
			out.push_back(t);
	}
	return out;
}
inline void SaveOscTargets(const std::vector<myobs::OscTarget> &targets)
{
	QJsonArray arr;
	for (const myobs::OscTarget &t : targets)
		arr.append(QJsonObject{{"name", QString::fromStdString(t.name)},
				       {"host", QString::fromStdString(t.host)},
				       {"port", (int)t.port},
				       {"kind", QString::fromStdString(t.kind)}});
	QSettings().setValue("control/oscTargets", QJsonDocument(arr).toJson(QJsonDocument::Compact));
	myobs::SetOscTargets(targets);
}

struct OscSettings {
	bool enabled = true;
	int port = 8000;
	bool feedback = false;
	QString feedbackHost;
	int feedbackPort = 9000;

	static OscSettings Load()
	{
		QSettings s;
		OscSettings o;
		o.enabled = s.value("control/oscEnabled", true).toBool();
		o.port = std::clamp(s.value("control/oscPort", 8000).toInt(), 1, 65535);
		o.feedback = s.value("control/feedback", false).toBool();
		o.feedbackHost = s.value("control/feedbackHost", "").toString();
		o.feedbackPort = std::clamp(s.value("control/feedbackPort", 9000).toInt(), 1, 65535);
		return o;
	}
	void Save() const
	{
		QSettings s;
		s.setValue("control/oscEnabled", enabled);
		s.setValue("control/oscPort", port);
		s.setValue("control/feedback", feedback);
		s.setValue("control/feedbackHost", feedbackHost.trimmed());
		s.setValue("control/feedbackPort", feedbackPort);
	}
};

class Osc : public QObject {
public:
	static Osc &Get()
	{
		static Osc *o = new Osc();
		return *o;
	}

	/* what the feedback reports (set by the main window) */
	void SetState(std::function<int()> program, std::function<int()> preview, std::function<bool()> recording)
	{
		program_ = std::move(program);
		preview_ = std::move(preview);
		recording_ = std::move(recording);
	}

	/* (re)start with the saved settings */
	void Apply()
	{
		settings_ = OscSettings::Load();
		myobs::SetOscTargets(LoadOscTargets());
		server_.Stop();
		status_.clear();
		if (settings_.enabled) {
			QPointer<Osc> self(this);
			const bool ok = server_.Start((uint16_t)settings_.port, [self](const myobs::OscMessage &m,
										    const std::string &from) {
				const std::string name = myobs::CommandBus::FromAddress(m.address);
				if (name.empty())
					return;
				const myobs::CommandArgs args = m.args;
				const std::string ip = from;
				QMetaObject::invokeMethod(
					qApp,
					[self, name, args, ip]() {
						if (!self)
							return;
						self->lastFrom_ = QString::fromStdString(ip);
						self->lastCommand_ = QString::fromStdString(name);
						myobs::Commands().Run(name, args);
					},
					Qt::QueuedConnection);
			});
			if (ok)
				blog(LOG_INFO, "OSC: listening on UDP port %d", settings_.port);
			else
				blog(LOG_WARNING, "OSC: port %d: %s", settings_.port, server_.Error().c_str());
			status_ = ok ? QString() : i18n::TrCore(server_.Error());
		}
		sent_ = {};
		if (settings_.feedback && !settings_.feedbackHost.isEmpty())
			feedback_.start();
		else
			feedback_.stop();
	}

	void Shutdown()
	{
		feedback_.stop();
		server_.Stop();
		program_ = nullptr;
		preview_ = nullptr;
		recording_ = nullptr;
	}

	bool Running() const { return server_.Running(); }
	QString Error() const { return status_; }
	QString LastFrom() const { return lastFrom_; }
	QString LastCommand() const { return lastCommand_; }
	uint64_t Received() const { return server_.Received(); }

private:
	Osc()
	{
		feedback_.setInterval(100);
		connect(&feedback_, &QTimer::timeout, this, [this]() { Feedback(); });
	}

	void Feedback()
	{
		if (!program_ || !preview_)
			return;
		const State now{program_() + 1, preview_() + 1, recording_ && recording_() ? 1 : 0};
		const qint64 t = QDateTime::currentMSecsSinceEpoch();
		const bool resend = t - lastFull_ >= 1000;
		const std::string host = settings_.feedbackHost.toStdString();
		const auto port = (uint16_t)settings_.feedbackPort;
		auto send = [&](const char *addr, int v) {
			myobs::OscServer::Send(host, port, {addr, {myobs::CommandArg(v)}});
		};
		if (resend || now.program != sent_.program)
			send("/myobs/tally/program", now.program);
		if (resend || now.preview != sent_.preview)
			send("/myobs/tally/preview", now.preview);
		if (resend || now.recording != sent_.recording)
			send("/myobs/record/state", now.recording);
		if (resend)
			lastFull_ = t;
		sent_ = now;
	}

	struct State {
		int program = -1, preview = -1, recording = -1;
	};
	myobs::OscServer server_;
	OscSettings settings_;
	QString status_, lastFrom_, lastCommand_;
	QTimer feedback_;
	State sent_;
	qint64 lastFull_ = 0;
	std::function<int()> program_, preview_;
	std::function<bool()> recording_;
};

/* ---- «Настройки → OSC» ---- */

class ControlPage : public QWidget {
public:
	explicit ControlPage(QWidget *parent) : QWidget(parent)
	{
		const OscSettings o = OscSettings::Load();
		auto *v = new QVBoxLayout(this);
		v->addWidget(Note(TR("Control", "Every action is a command: buttons, hotkeys, triggers and a network controller (OSC) call the same commands. The OSC address of a command: /myobs/ + name, for example /myobs/fade 1500.")));

		auto *f = new QFormLayout();
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		enabled_ = new QCheckBox(TR("Control", "Accept OSC commands over the network (UDP)"), this);
		enabled_->setChecked(o.enabled);
		f->addRow(enabled_);
		port_ = new QSpinBox(this);
		port_->setRange(1, 65535);
		port_->setValue(o.port);
		f->addRow(TR("Control", "UDP port"), port_);
		status_ = Note("");
		f->addRow(status_);

		feedback_ = new QCheckBox(TR("Control", "Send the state back (tally, recording)"), this);
		feedback_->setChecked(o.feedback);
		f->addRow(feedback_);
		host_ = new QLineEdit(o.feedbackHost, this);
		host_->setPlaceholderText(TR("Control", "Controller IP address, for example 192.168.1.20"));
		f->addRow(TR("Control", "Address"), host_);
		feedbackPort_ = new QSpinBox(this);
		feedbackPort_->setRange(1, 65535);
		feedbackPort_->setValue(o.feedbackPort);
		f->addRow(TR("Control", "Port"), feedbackPort_);
		f->addRow(Note(TR("Control", "Sent: /myobs/tally/program n, /myobs/tally/preview n (input number, 0 — none), /myobs/record/state 1|0 — on every change and once a second.")));
		v->addLayout(f);

		/* OSC out: devices for «Send OSC» (show control) */
		v->addWidget(new QLabel(QString("<b>%1</b>").arg(TR("Control", "Devices to send OSC to (Resolume, QLab, Companion, a lighting desk)")), this));
		v->addWidget(Note(TR("Control", "A device = a name, the computer it runs on (IP; 127.0.0.1 — this computer) and its OSC port. Triggers, hot keys and MIDI send to it with «Send OSC»: command (OSC address) and value.")));
		targets_ = new QTableWidget(0, 4, this);
		targets_->setObjectName("oscTargets");
		targets_->setHorizontalHeaderLabels({TR("Control", "Name"), TR("Control", "Computer (IP)"), TR("Control", "Port"), TR("Control", "Program")});
		targets_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
		targets_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
		/* port and program hold widgets (a spin box, a list): ResizeToContents sees only the header text and cut
		 * them («7», «Resolum»); FitColumns gives them the widgets' own width */
		targets_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Fixed);
		targets_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Fixed);
		targets_->verticalHeader()->setVisible(false);
		/* the column names apart (a narrow «Порт» ran into «Программа»), with a line between them */
		targets_->horizontalHeader()->setStyleSheet("QHeaderView::section { padding: 3px 10px; border: 0; border-right: 1px solid #2c3036; "
								  "border-bottom: 1px solid #2c3036; background: #22252a; color: #c9ccd1; }");
		targets_->setMinimumHeight(130);
		for (const myobs::OscTarget &t : LoadOscTargets())
			AddTargetRow(QString::fromStdString(t.name), QString::fromStdString(t.host), t.port, QString::fromStdString(t.kind));
		v->addWidget(targets_);
		auto *trow = new QHBoxLayout();
		auto *flow = new QWidget(this);
		auto *fl = new QGridLayout(flow);
		fl->setContentsMargins(0, 0, 0, 0);
		int col = 0;
		for (const myobs::OscDevicePreset &p : myobs::OscDevicePresets()) {
			auto *b = new QPushButton(QString("+ %1").arg(QString::fromUtf8(p.name)), flow);
			b->setAutoDefault(false);
			b->setToolTip(oscui::PresetExamples(p));
			const std::string id = p.id;
			connect(b, &QPushButton::clicked, this, [this, id]() {
				const myobs::OscDevicePreset *p = myobs::FindOscDevicePreset(id);
				if (p)
					AddTargetRow(UniqueTargetName(QString::fromUtf8(p->name)), "127.0.0.1", p->port, QString::fromUtf8(p->id));
				Saved();
			});
			fl->addWidget(b, col / 3, col % 3);
			col++;
		}
		auto *add = new QPushButton(TR("Control", "+ Other"), flow);
		add->setAutoDefault(false);
		fl->addWidget(add, col / 3, col % 3);
		col++;
		auto *del = new QPushButton(TR("Control", "Delete"), flow);
		del->setAutoDefault(false);
		fl->addWidget(del, col / 3, col % 3);
		trow->addWidget(flow);
		trow->addStretch(1);
		v->addLayout(trow);
		connect(add, &QPushButton::clicked, this, [this]() {
			AddTargetRow(UniqueTargetName(TR("Control", "Device")), "127.0.0.1", 9000, QString());
			Saved();
		});
		connect(del, &QPushButton::clicked, this, [this]() {
			if (targets_->currentRow() >= 0)
				targets_->removeRow(targets_->currentRow());
			Saved();
		});
		connect(targets_, &QTableWidget::itemChanged, this, [this]() { Saved(); });

		/* try a message: the same form as the trigger action, with «Send now» and the monitor */
		v->addWidget(new QLabel(QString("<b>%1</b>").arg(TR("Control", "Try: send an OSC command now")), this));
		sendForm_ = new oscui::SendForm(this, false);
		v->addWidget(sendForm_);

		/* monitor of OSC sent and received */
		v->addWidget(new QLabel(QString("<b>%1</b>").arg(TR("Control", "OSC monitor (sent → and received ←)")), this));
		monitor_ = new QPlainTextEdit(this);
		monitor_->setObjectName("oscMonitor");
		monitor_->setReadOnly(true);
		monitor_->setMinimumHeight(140);
		monitor_->setLineWrapMode(QPlainTextEdit::NoWrap);
		v->addWidget(monitor_);
		auto *timer = new QTimer(this);
		timer->setInterval(300);
		connect(timer, &QTimer::timeout, this, [this]() { RefreshMonitor(); });
		timer->start();
		RefreshMonitor();

		/* try a command right here */
		auto *tryRow = new QHBoxLayout();
		tryLine_ = new QLineEdit(this);
		tryLine_->setPlaceholderText(TR("Control", "Command, for example: preview 2"));
		auto *run = new QPushButton(TR("Control", "Run"), this);
		run->setAutoDefault(false);
		tryRow->addWidget(tryLine_, 1);
		tryRow->addWidget(run);
		v->addWidget(new QLabel(TR("Control", "Try a command:"), this));
		v->addLayout(tryRow);
		tryResult_ = Note("");
		v->addWidget(tryResult_);
		auto runIt = [this]() {
			const QString line = tryLine_->text().trimmed();
			if (line.isEmpty())
				return;
			const bool ok = myobs::Commands().RunLine(line.toStdString());
			tryResult_->setText(ok ? TR("Control", "Done: ") + line.toHtmlEscaped()
					       : TR("Control", "Not done: ") + line.toHtmlEscaped() +
							 TR("Control", " (no such command, no such input, or the command is not connected yet)"));
		};
		connect(run, &QPushButton::clicked, this, runIt);
		connect(tryLine_, &QLineEdit::returnPressed, this, runIt);

		/* every command */
		auto *list = new QLabel(this);
		list->setWordWrap(true);
		list->setTextFormat(Qt::RichText);
		list->setTextInteractionFlags(Qt::TextSelectableByMouse);
		QString html = TR("Control", "<p><b>All commands</b> (input — a number from 1 or a name in quotes):</p><table cellspacing='0' cellpadding='3'>");
		for (const myobs::CommandDef &d : myobs::CommandCatalog()) {
			const bool on = myobs::Commands().Has(d.name);
			html += TR("Control", "<tr><td style='white-space:nowrap'><b>/myobs/%1</b> %2</td><td>%3%4<br><span style='color:#8a8f97'>example: %5</span></td></tr>")
					.arg(QString::fromStdString(d.name).toHtmlEscaped(),
					     i18n::TrCore(d.args, "Commands").toHtmlEscaped(),
					     i18n::TrCore(d.title, "Commands").toHtmlEscaped(),
					     on ? QString() : TR("Control", " <span style='color:#f28c1e'>(not connected yet)</span>"),
					     i18n::TrCore(d.example, "Commands").toHtmlEscaped());
		}
		html += "</table>";
		list->setText(html);
		v->addWidget(list);
		v->addStretch(1);

		connect(enabled_, &QCheckBox::toggled, this, [this]() { UpdateEnabled(); });
		connect(feedback_, &QCheckBox::toggled, this, [this]() { UpdateEnabled(); });
		UpdateEnabled();
		UpdateStatus();
	}

	/* the port and program columns as wide as their widgets (and their names) */
	void FitColumns()
	{
		QHeaderView *h = targets_->horizontalHeader();
		for (int col : {2, 3}) {
			int w = h->sectionSizeHint(col) + 4;
			for (int r = 0; r < targets_->rowCount(); r++)
				if (QWidget *cw = targets_->cellWidget(r, col)) {
					cw->ensurePolished();
					w = std::max(w, cw->sizeHint().width() + 4);
				}
			if (col == 2) { /* also with no row yet: the width of a port spin box */
				QSpinBox probe(targets_);
				probe.setRange(1, 65535);
				probe.setValue(65535);
				probe.ensurePolished();
				w = std::max(w, probe.sizeHint().width() + 4);
			}
			h->resizeSection(col, w);
		}
	}

	/* closed: the devices as saved (an edit not applied is dropped) */
	~ControlPage() override { myobs::SetOscTargets(LoadOscTargets()); }

	void Save()
	{
		OscSettings o;
		o.enabled = enabled_->isChecked();
		o.port = port_->value();
		o.feedback = feedback_->isChecked();
		o.feedbackHost = host_->text().trimmed();
		o.feedbackPort = feedbackPort_->value();
		SaveOscTargets(Targets());
		const OscSettings old = OscSettings::Load();
		o.Save();
		if (o.enabled != old.enabled || o.port != old.port || o.feedback != old.feedback ||
		    o.feedbackHost != old.feedbackHost || o.feedbackPort != old.feedbackPort || !Osc::Get().Running())
			Osc::Get().Apply();
		UpdateStatus();
	}

protected:
	void showEvent(QShowEvent *e) override
	{
		QWidget::showEvent(e);
		FitColumns(); /* the dialog's style is known now (fonts, paddings at this scale) */
	}

private:
	void AddTargetRow(const QString &name, const QString &host, int port, const QString &kind)
	{
		targets_->blockSignals(true);
		const int r = targets_->rowCount();
		targets_->insertRow(r);
		targets_->setItem(r, 0, new QTableWidgetItem(name));
		auto *h = new QTableWidgetItem(host);
		h->setToolTip(TR("Control", "127.0.0.1 — this same computer; another computer: its IP, for example 192.168.1.20"));
		targets_->setItem(r, 1, h);
		auto *p = new QSpinBox(targets_);
		p->setRange(1, 65535);
		p->setValue(port);
		connect(p, &QSpinBox::valueChanged, this, [this]() { Saved(); });
		targets_->setCellWidget(r, 2, p);
		auto *k = new QComboBox(targets_);
		k->addItem(TR("Control", "other"), QString());
		for (const myobs::OscDevicePreset &pr : myobs::OscDevicePresets())
			k->addItem(QString::fromUtf8(pr.name), QString::fromUtf8(pr.id));
		k->setCurrentIndex(std::max(0, k->findData(kind)));
		connect(k, &QComboBox::currentIndexChanged, this, [this]() { Saved(); });
		targets_->setCellWidget(r, 3, k);
		targets_->blockSignals(false);
		FitColumns();
	}

	QString UniqueTargetName(const QString &base) const
	{
		QStringList names;
		for (const myobs::OscTarget &t : Targets())
			names << QString::fromStdString(t.name);
		QString n = base;
		for (int i = 2; names.contains(n); i++)
			n = QString("%1 %2").arg(base).arg(i);
		return n;
	}

	/* a device added, changed or deleted: the «Send OSC» forms offer it at once (saved with «Apply» / OK) */
	void Saved()
	{
		myobs::SetOscTargets(Targets());
		if (sendForm_)
			sendForm_->FillDevices();
	}

	std::vector<myobs::OscTarget> Targets() const
	{
		std::vector<myobs::OscTarget> out;
		for (int r = 0; r < targets_->rowCount(); r++) {
			myobs::OscTarget t;
			t.name = targets_->item(r, 0) ? targets_->item(r, 0)->text().trimmed().toStdString() : std::string();
			t.host = targets_->item(r, 1) ? targets_->item(r, 1)->text().trimmed().toStdString() : std::string();
			auto *p = qobject_cast<QSpinBox *>(targets_->cellWidget(r, 2));
			t.port = (uint16_t)(p ? p->value() : 7000);
			auto *k = qobject_cast<QComboBox *>(targets_->cellWidget(r, 3));
			t.kind = k ? k->currentData().toString().toStdString() : std::string();
			if (!t.name.empty() || !t.host.empty())
				out.push_back(t);
		}
		return out;
	}

	void RefreshMonitor()
	{
		const uint64_t n = myobs::OscLogCount();
		if (n == shownLog_)
			return;
		shownLog_ = n;
		QStringList lines;
		for (const std::string &l : myobs::OscLogRecent(200))
			lines << QString::fromStdString(l);
		monitor_->setPlainText(lines.join('\n'));
		monitor_->moveCursor(QTextCursor::End);
	}

	QLabel *Note(const QString &text)
	{
		auto *l = new QLabel(text, this);
		l->setWordWrap(true);
		l->setObjectName("settingsNote");
		return l;
	}

	void UpdateEnabled()
	{
		port_->setEnabled(enabled_->isChecked());
		host_->setEnabled(feedback_->isChecked());
		feedbackPort_->setEnabled(feedback_->isChecked());
	}

	void UpdateStatus()
	{
		QStringList ips;
		for (const std::string &ip : myobs::LocalIPv4())
			ips << QString::fromStdString(ip);
		const QString where = ips.isEmpty() ? QString() : TR("Control", "IP of this computer: ") + ips.join(", ") + ". ";
		if (!enabled_->isChecked())
			status_->setText(TR("Control", "OSC is off. ") + where);
		else if (Osc::Get().Running())
			status_->setText(TR("Control", "Listening on UDP port %1. %2Messages received: %3%4")
						 .arg(OscSettings::Load().port)
						 .arg(where)
						 .arg(Osc::Get().Received())
						 .arg(Osc::Get().LastFrom().isEmpty()
							      ? QString()
							      : TR("Control", ", the last from %1 (%2)")
									.arg(Osc::Get().LastFrom(), Osc::Get().LastCommand())));
		else
			status_->setText(TR("Control", "OSC not started: ") + (Osc::Get().Error().isEmpty() ? TR("Control", "press «Apply»")
											 : Osc::Get().Error()) +
					 ". " + where);
	}

	QCheckBox *enabled_ = nullptr, *feedback_ = nullptr;
	QSpinBox *port_ = nullptr, *feedbackPort_ = nullptr;
	QLineEdit *host_ = nullptr, *tryLine_ = nullptr;
	QLabel *status_ = nullptr, *tryResult_ = nullptr;
	oscui::SendForm *sendForm_ = nullptr;
	QTableWidget *targets_ = nullptr;
	QPlainTextEdit *monitor_ = nullptr;
	uint64_t shownLog_ = ~0ull;
};

} // namespace control
