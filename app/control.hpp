/* Remote control over OSC (core/osc.hpp) and the «Настройки → Управление» page.
 * The commands themselves: appcommands.hpp (core/commands.hpp).
 *
 * OSC: a UDP server (port in «Настройки → Управление», default 8000). Messages /myobs/<command>
 * are run on the UI thread. Feedback (optional) goes to a set address:
 *   /myobs/tally/program n, /myobs/tally/preview n (input number from 1, 0 = none),
 *   /myobs/record/state 1|0 - on every change and once a second.
 * Remote-control settings belong to the computer (QSettings "control/..."), not to the project. */
#pragma once

#include <obs.hpp>
#include <util/base.h>

#include "commands.hpp"
#include "osc.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QFormLayout>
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
			status_ = ok ? QString() : QString::fromStdString(server_.Error());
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

/* ---- «Настройки → Управление» ---- */

class ControlPage : public QWidget {
public:
	explicit ControlPage(QWidget *parent) : QWidget(parent)
	{
		const OscSettings o = OscSettings::Load();
		auto *v = new QVBoxLayout(this);
		v->addWidget(Note("Каждое действие — команда: кнопки, горячие клавиши, триггеры и пульт по сети (OSC) "
				  "вызывают одни и те же команды. OSC-адрес команды: /myobs/ + имя, например /myobs/fade 1500."));

		auto *f = new QFormLayout();
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		enabled_ = new QCheckBox("Принимать команды OSC по сети (UDP)", this);
		enabled_->setChecked(o.enabled);
		f->addRow(enabled_);
		port_ = new QSpinBox(this);
		port_->setRange(1, 65535);
		port_->setValue(o.port);
		f->addRow("Порт UDP", port_);
		status_ = Note("");
		f->addRow(status_);

		feedback_ = new QCheckBox("Отправлять состояние обратно (tally, запись)", this);
		feedback_->setChecked(o.feedback);
		f->addRow(feedback_);
		host_ = new QLineEdit(o.feedbackHost, this);
		host_->setPlaceholderText("IP-адрес пульта, например 192.168.1.20");
		f->addRow("Адрес", host_);
		feedbackPort_ = new QSpinBox(this);
		feedbackPort_->setRange(1, 65535);
		feedbackPort_->setValue(o.feedbackPort);
		f->addRow("Порт", feedbackPort_);
		f->addRow(Note("Отправляется: /myobs/tally/program n, /myobs/tally/preview n (номер входа, 0 — нет), "
			       "/myobs/record/state 1|0 — при каждом изменении и раз в секунду."));
		v->addLayout(f);

		/* try a command right here */
		auto *tryRow = new QHBoxLayout();
		tryLine_ = new QLineEdit(this);
		tryLine_->setPlaceholderText("Команда, например: preview 2");
		auto *run = new QPushButton("Выполнить", this);
		run->setAutoDefault(false);
		tryRow->addWidget(tryLine_, 1);
		tryRow->addWidget(run);
		v->addWidget(new QLabel("Проверить команду:", this));
		v->addLayout(tryRow);
		tryResult_ = Note("");
		v->addWidget(tryResult_);
		auto runIt = [this]() {
			const QString line = tryLine_->text().trimmed();
			if (line.isEmpty())
				return;
			const bool ok = myobs::Commands().RunLine(line.toStdString());
			tryResult_->setText(ok ? "Выполнено: " + line.toHtmlEscaped()
					       : "Не выполнено: " + line.toHtmlEscaped() +
							 " (нет такой команды, нет такого входа или команда ещё не подключена)");
		};
		connect(run, &QPushButton::clicked, this, runIt);
		connect(tryLine_, &QLineEdit::returnPressed, this, runIt);

		/* every command */
		auto *list = new QLabel(this);
		list->setWordWrap(true);
		list->setTextFormat(Qt::RichText);
		list->setTextInteractionFlags(Qt::TextSelectableByMouse);
		QString html = "<p><b>Все команды</b> (вход — номер с 1 или имя в кавычках):</p>"
			       "<table cellspacing='0' cellpadding='3'>";
		for (const myobs::CommandDef &d : myobs::CommandCatalog()) {
			const bool on = myobs::Commands().Has(d.name);
			html += QString("<tr><td style='white-space:nowrap'><b>/myobs/%1</b> %2</td><td>%3%4<br>"
					"<span style='color:#8a8f97'>пример: %5</span></td></tr>")
					.arg(QString::fromStdString(d.name).toHtmlEscaped(),
					     QString::fromStdString(d.args).toHtmlEscaped(),
					     QString::fromStdString(d.title).toHtmlEscaped(),
					     on ? QString() : QString(" <span style='color:#f28c1e'>(ещё не подключена)</span>"),
					     QString::fromStdString(d.example).toHtmlEscaped());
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

	void Save()
	{
		OscSettings o;
		o.enabled = enabled_->isChecked();
		o.port = port_->value();
		o.feedback = feedback_->isChecked();
		o.feedbackHost = host_->text().trimmed();
		o.feedbackPort = feedbackPort_->value();
		const OscSettings old = OscSettings::Load();
		o.Save();
		if (o.enabled != old.enabled || o.port != old.port || o.feedback != old.feedback ||
		    o.feedbackHost != old.feedbackHost || o.feedbackPort != old.feedbackPort || !Osc::Get().Running())
			Osc::Get().Apply();
		UpdateStatus();
	}

private:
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
		const QString where = ips.isEmpty() ? QString() : "IP этого компьютера: " + ips.join(", ") + ". ";
		if (!enabled_->isChecked())
			status_->setText("OSC выключен. " + where);
		else if (Osc::Get().Running())
			status_->setText(QString("Слушает UDP-порт %1. %2Принято сообщений: %3%4")
						 .arg(OscSettings::Load().port)
						 .arg(where)
						 .arg(Osc::Get().Received())
						 .arg(Osc::Get().LastFrom().isEmpty()
							      ? QString()
							      : QString(", последнее от %1 (%2)")
									.arg(Osc::Get().LastFrom(), Osc::Get().LastCommand())));
		else
			status_->setText("OSC не запущен: " + (Osc::Get().Error().isEmpty() ? QString("нажмите «Применить»")
											 : Osc::Get().Error()) +
					 ". " + where);
	}

	QCheckBox *enabled_ = nullptr, *feedback_ = nullptr;
	QSpinBox *port_ = nullptr, *feedbackPort_ = nullptr;
	QLineEdit *host_ = nullptr, *tryLine_ = nullptr;
	QLabel *status_ = nullptr, *tryResult_ = nullptr;
};

} // namespace control
