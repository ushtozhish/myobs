/* «NDI / SRT выходы»: NDI outputs (Program, Preview, clean program, multiview, a screen, any input as
 * an NDI source with a sound bus), the SRT outputs (SRT platforms of «Стрим»), their settings page,
 * start / stop of each, autostart with the program, the commands of the category «Выходы»
 * (ndi/start|stop, srt/start|stop, input/reconnect), and the network inputs «+ SRT» / «+ URL»
 * (state on the tile, numbers in «Аналитика»).
 *
 * The NDI outputs are kept on this computer (QSettings «outputs/ndi»), like the stream platforms. */
#pragma once

#include "i18n.hpp"

#include <obs.h>

#include "commands.hpp"
#include "ndiout.hpp"
#include "screenfeeds.hpp"
#include "streams.hpp"
#include "switcher.hpp"

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>

#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace outputsui {

/* ---- what the outputs need from the program (set by the main window) ---- */
struct Context {
	myobs::Switcher *sw = nullptr;
	std::function<appstreams::StreamControl *()> streams;
	std::function<myobs::ScreenBuses *()> buses;
	std::function<obs_source_t *()> multiview;
	std::function<QStringList()> inputNames; // names of the inputs, in order
};

inline Context &Ctx()
{
	static Context c;
	return c;
}

/* ---- NDI outputs: settings ---- */

struct NdiCfg {
	QString id;
	QString name = "MyOBS Program";
	QString feed = "program"; // program | preview | clean | multiview | bus | input
	int index = 0;            // bus: screen from 0
	QString input;            // input: its name (kept when inputs move)
	int bus = 0;              // 0 Master, 1 A, 2 B; -1 = no sound
	bool autostart = false;
	QString groups;
};

inline std::vector<NdiCfg> LoadNdi()
{
	std::vector<NdiCfg> out;
	const QJsonArray arr = QJsonDocument::fromJson(QSettings().value("outputs/ndi").toByteArray()).array();
	for (const QJsonValue &v : arr) {
		const QJsonObject o = v.toObject();
		NdiCfg c;
		c.id = o["id"].toString();
		if (c.id.isEmpty())
			continue;
		c.name = o["name"].toString("MyOBS Program");
		c.feed = o["feed"].toString("program");
		c.index = o["index"].toInt(0);
		c.input = o["input"].toString();
		c.bus = std::clamp(o["bus"].toInt(0), -1, 2);
		c.autostart = o["autostart"].toBool(false);
		c.groups = o["groups"].toString();
		out.push_back(c);
	}
	return out;
}

inline void SaveNdi(const std::vector<NdiCfg> &list)
{
	QJsonArray arr;
	for (const NdiCfg &c : list) {
		QJsonObject o;
		o["id"] = c.id;
		o["name"] = c.name;
		o["feed"] = c.feed;
		o["index"] = c.index;
		if (!c.input.isEmpty())
			o["input"] = c.input;
		o["bus"] = c.bus;
		o["autostart"] = c.autostart;
		if (!c.groups.isEmpty())
			o["groups"] = c.groups;
		arr.append(o);
	}
	QSettings().setValue("outputs/ndi", QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

inline QString NewId()
{
	return QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
}

inline QString FeedText(const NdiCfg &c)
{
	if (c.feed == "preview")
		return TR("Outputs", "Preview");
	if (c.feed == "clean")
		return TR("Outputs", "Program without overlays");
	if (c.feed == "multiview")
		return TR("Outputs", "Multiview");
	if (c.feed == "bus")
		return TR("Outputs", "Screen %1").arg(c.index + 1);
	if (c.feed == "input")
		return TR("Outputs", "Input «%1»").arg(c.input);
	return TR("Outputs", "Program");
}

/* ---- NDI outputs: running ---- */

class NdiControl {
public:
	NdiControl()
	{
		engine_.SetResolver([](myobs::NdiFeed f, int index) -> obs_source_t * {
			Context &c = Ctx();
			switch (f) {
			case myobs::NdiFeed::Preview:
				return c.sw ? c.sw->InputScene(c.sw->Preview()) : nullptr;
			case myobs::NdiFeed::Clean:
				return c.sw ? c.sw->CleanProgram() : nullptr;
			case myobs::NdiFeed::Multiview:
				return c.multiview ? c.multiview() : nullptr;
			case myobs::NdiFeed::Bus: {
				myobs::ScreenBuses *b = c.buses ? c.buses() : nullptr;
				return b ? b->Source(index) : nullptr;
			}
			case myobs::NdiFeed::Input:
				return c.sw ? c.sw->InputScene(index) : nullptr;
			default:
				return nullptr;
			}
		});
	}

	myobs::NdiOutputs &Engine() { return engine_; }

	/* by id or by NDI name; false: error() */
	bool Start(const QString &idOrName, QString *error = nullptr)
	{
		for (const NdiCfg &c : LoadNdi())
			if (c.id == idOrName || c.name.compare(idOrName, Qt::CaseInsensitive) == 0)
				return StartCfg(c, error);
		if (error)
			*error = TR("Outputs", "no NDI output «%1»").arg(idOrName);
		return false;
	}

	bool StartCfg(const NdiCfg &c, QString *error = nullptr)
	{
		myobs::NdiOutputConfig o;
		o.id = c.id.toStdString();
		o.name = c.name.trimmed().isEmpty() ? std::string("MyOBS") : c.name.trimmed().toStdString();
		o.feed = myobs::NdiFeedFromKey(c.feed.toStdString());
		o.index = c.index;
		o.audioBus = c.bus;
		o.groups = c.groups.toStdString();
		if (o.feed == myobs::NdiFeed::Input) {
			const QStringList names = Ctx().inputNames ? Ctx().inputNames() : QStringList();
			o.index = (int)names.indexOf(c.input);
			if (o.index < 0) {
				if (error)
					*error = TR("Outputs", "the input «%1» is not in the project").arg(c.input);
				return false;
			}
		}
		if (o.feed == myobs::NdiFeed::Multiview && !(Ctx().multiview && Ctx().multiview())) {
			if (error)
				*error = TR("Outputs", "the multiview is not made yet");
			return false;
		}
		if (!engine_.Start(o)) {
			if (error)
				*error = i18n::TrCore(engine_.Error(), "Plugins");
			errors_[c.id] = i18n::TrCore(engine_.Error(), "Plugins");
			return false;
		}
		errors_.erase(c.id);
		return true;
	}

	void Stop(const QString &idOrName)
	{
		for (const NdiCfg &c : LoadNdi())
			if (c.id == idOrName || c.name.compare(idOrName, Qt::CaseInsensitive) == 0)
				engine_.Stop(c.id.toStdString());
		engine_.Stop(idOrName.toStdString());
	}

	void StopAll() { engine_.StopAll(); }
	bool IsOn(const QString &id) const { return engine_.IsOn(id.toStdString()); }
	QString LastError(const QString &id) const
	{
		auto it = errors_.find(id);
		return it == errors_.end() ? QString() : it->second;
	}

	/* «with the program»: at the start of MyOBS */
	QStringList StartAutostart()
	{
		QStringList errors;
		for (const NdiCfg &c : LoadNdi())
			if (c.autostart) {
				QString e;
				if (!StartCfg(c, &e))
					errors << c.name + ": " + e;
			}
		return errors;
	}

	/* the tile's «NDI out»: the input's own NDI output on / off (made on first use) */
	bool InputOn(const QString &input) const
	{
		for (const NdiCfg &c : LoadNdi())
			if (c.feed == "input" && c.input == input)
				return engine_.IsOn(c.id.toStdString());
		return false;
	}

	bool ToggleInput(const QString &input, QString *error)
	{
		std::vector<NdiCfg> list = LoadNdi();
		for (const NdiCfg &c : list)
			if (c.feed == "input" && c.input == input) {
				if (engine_.IsOn(c.id.toStdString())) {
					engine_.Stop(c.id.toStdString());
					return true;
				}
				return StartCfg(c, error);
			}
		NdiCfg c;
		c.id = NewId();
		c.feed = "input";
		c.input = input;
		c.name = "MyOBS " + input;
		c.bus = 0;
		list.push_back(c);
		SaveNdi(list);
		return StartCfg(c, error);
	}

	/* an input renamed: its NDI outputs follow */
	void RenameInput(const QString &from, const QString &to)
	{
		std::vector<NdiCfg> list = LoadNdi();
		bool changed = false;
		for (NdiCfg &c : list)
			if (c.feed == "input" && c.input == from) {
				c.input = to;
				changed = true;
			}
		if (changed)
			SaveNdi(list);
	}

	std::vector<myobs::NdiOutputStatus> Status() { return engine_.Status(); }

private:
	myobs::NdiOutputs engine_;
	std::map<QString, QString> errors_;
};

inline NdiControl *&NdiPtr()
{
	static NdiControl *p = nullptr;
	return p;
}

inline NdiControl *Ndi()
{
	return NdiPtr();
}

/* a short line of an NDI output's state (page, analytics) */
inline QString NdiStateText(const myobs::NdiOutputStatus &s, QColor *color = nullptr)
{
	QString t;
	if (!s.running) {
		t = TR("Outputs", "stopped");
		if (!s.error.empty())
			t += ": " + i18n::TrCore(s.error, "Plugins");
		if (color)
			*color = QColor("#e0312b");
		return t;
	}
	t = TR("Outputs", "● sending, receivers: %1").arg(s.connections);
	if (s.tallyProgram)
		t += TR("Outputs", ", on PROGRAM");
	else if (s.tallyPreview)
		t += TR("Outputs", ", on PREVIEW");
	t += TR("Outputs", ", %1 fps, %2 ms per frame").arg(s.fps, 0, 'f', 1).arg(s.costMs, 0, 'f', 2);
	if (s.ownRender)
		t += TR("Outputs", ", own render");
	if (color)
		*color = s.connections ? QColor("#3ec46d") : QColor("#e0b31e");
	return t;
}

/* ---- SRT outputs (SRT platforms of «Стрим») ---- */

inline std::vector<appstreams::PlatformCfg> SrtPlatforms()
{
	std::vector<appstreams::PlatformCfg> out;
	for (const appstreams::PlatformCfg &p : appstreams::LoadPlatforms())
		if (p.IsSrt() || p.server.startsWith("srt://"))
			out.push_back(p);
	return out;
}

inline bool StartSrt(const QString &idOrName)
{
	appstreams::StreamControl *st = Ctx().streams ? Ctx().streams() : nullptr;
	if (!st)
		return false;
	bool any = false;
	for (const appstreams::PlatformCfg &p : SrtPlatforms())
		if (idOrName.isEmpty() || p.id == idOrName || p.name.compare(idOrName, Qt::CaseInsensitive) == 0) {
			st->StartOne(p.id);
			any = true;
		}
	return any;
}

inline bool StopSrt(const QString &idOrName)
{
	appstreams::StreamControl *st = Ctx().streams ? Ctx().streams() : nullptr;
	if (!st)
		return false;
	bool any = false;
	for (const appstreams::PlatformCfg &p : SrtPlatforms())
		if (idOrName.isEmpty() || p.id == idOrName || p.name.compare(idOrName, Qt::CaseInsensitive) == 0) {
			st->StopOne(p.id);
			any = true;
		}
	return any;
}

inline const myobs::StreamStatus *FindStream(const std::vector<myobs::StreamStatus> &st, const QString &id)
{
	for (const myobs::StreamStatus &s : st)
		if (QString::fromStdString(s.id) == id)
			return &s;
	return nullptr;
}

inline QString SrtStateText(const myobs::StreamStatus *s, QColor *color = nullptr)
{
	if (!s) {
		if (color)
			*color = QColor("#8a8f97");
		return TR("Outputs", "stopped");
	}
	QString t;
	QColor c("#e0b31e");
	switch (s->state) {
	case myobs::StreamState::Live:
		t = TR("Outputs", "● live, %1 kbps, lost frames %2, congestion %3%").arg((int)(s->kbps + 0.5)).arg(s->dropped).arg((int)(s->congestion * 100 + 0.5));
		c = QColor("#3ec46d");
		break;
	case myobs::StreamState::Connecting:
		t = s->listener ? TR("Outputs", "waiting for the receiver to call in…") : TR("Outputs", "connecting…");
		break;
	case myobs::StreamState::Waiting:
		t = TR("Outputs", "reconnect %1 in %2 s").arg(s->reconnects).arg((int)std::ceil(s->retryInSec));
		c = QColor("#e07b1e");
		break;
	default:
		t = TR("Outputs", "stopped");
	}
	if (!s->error.empty() && s->state != myobs::StreamState::Live)
		t += " — " + i18n::TrCore(s->error);
	if (color)
		*color = c;
	return t;
}

/* ---- the settings page ---- */

class OutputsPage : public QWidget {
public:
	std::function<void()> addSrt; // «+ SRT output»: a new SRT card in «Стрим» (the settings window)

	explicit OutputsPage(QWidget *parent) : QWidget(parent)
	{
		auto *v = new QVBoxLayout(this);
		v->addWidget(new QLabel(TR("Outputs", "<b>NDI outputs</b>"), this));
		v->addWidget(Note(TR("Outputs", "Each output is an NDI source on the network (vMix, OBS, Resolume, NDI Studio Monitor, an NDI decoder see it as «COMPUTER (name)»): the program, Preview, the program without overlays, the multiview, a screen or one input, with one sound bus. Needs the NDI Runtime (NDI Tools) on this computer. Several outputs run at once, next to the recording and the streams; every picture other than Program is rendered separately (more load on the graphics card)."),
				  this));
		ndiHost_ = new QWidget(this);
		ndiCards_ = new QVBoxLayout(ndiHost_);
		ndiCards_->setContentsMargins(0, 0, 0, 0);
		ndiCards_->setSpacing(8);
		v->addWidget(ndiHost_);
		auto *addRow = new QHBoxLayout();
		auto *addNdi = new QPushButton(TR("Outputs", "+ NDI output"), this);
		addNdi->setAutoDefault(false);
		connect(addNdi, &QPushButton::clicked, this, [this]() {
			NdiCfg c;
			c.id = NewId();
			c.name = UniqueName("MyOBS Program");
			AddNdiCard(c);
		});
		addRow->addWidget(addNdi);
		addRow->addStretch(1);
		v->addLayout(addRow);

		auto *line = new QFrame(this);
		line->setFrameShape(QFrame::HLine);
		line->setStyleSheet("color: #33373e;");
		v->addWidget(line);
		v->addWidget(new QLabel(TR("Outputs", "<b>SRT outputs</b>"), this));
		v->addWidget(Note(TR("Outputs", "The program as MPEG-TS over SRT to your own server, a receiver or another studio: caller or listener, latency, passphrase, stream id. They are the «SRT (own server)» platforms of the «Stream» tab (one encoder with the recording and the other platforms); here they start and stop on their own."),
				  this));
		srtHost_ = new QWidget(this);
		srtRows_ = new QGridLayout(srtHost_);
		srtRows_->setContentsMargins(0, 0, 0, 0);
		srtRows_->setColumnStretch(1, 1);
		v->addWidget(srtHost_);
		auto *srtRow = new QHBoxLayout();
		auto *addSrtBtn = new QPushButton(TR("Outputs", "+ SRT output"), this);
		addSrtBtn->setAutoDefault(false);
		addSrtBtn->setToolTip(TR("Outputs", "A new «SRT (own server)» platform in the «Stream» tab"));
		connect(addSrtBtn, &QPushButton::clicked, this, [this]() {
			if (addSrt)
				addSrt();
		});
		srtRow->addWidget(addSrtBtn);
		srtRow->addStretch(1);
		v->addLayout(srtRow);
		v->addStretch(1);

		for (const NdiCfg &c : LoadNdi())
			AddNdiCard(c);
		BuildSrtRows();
		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this]() { RefreshState(); });
		timer->start(500);
		RefreshState();
	}

	void Save()
	{
		SaveNdi(CurrentNdi());
		/* «with the program» of the SRT outputs: into the platform list as it is saved now */
		std::vector<appstreams::PlatformCfg> list = appstreams::LoadPlatforms();
		for (appstreams::PlatformCfg &p : list)
			for (const SrtRow &r : srtList_)
				if (r.id == p.id)
					p.autostart = r.autostart->isChecked();
		appstreams::SavePlatforms(list);
	}

	int NdiCardCount() const
	{
		int n = 0;
		for (const NdiCard &c : ndiList_)
			n += c.frame ? 1 : 0;
		return n;
	}

private:
	struct NdiCard {
		QString id;
		QPointer<QFrame> frame;
		QCheckBox *autostart = nullptr;
		QLineEdit *name = nullptr;
		QComboBox *feed = nullptr, *bus = nullptr;
		QPushButton *button = nullptr;
		QLabel *state = nullptr;
	};
	struct SrtRow {
		QString id;
		QCheckBox *autostart = nullptr;
		QLabel *state = nullptr;
		QPushButton *button = nullptr;
	};

	static QLabel *Note(const QString &text, QWidget *parent)
	{
		auto *l = new QLabel(text, parent);
		l->setWordWrap(true);
		l->setObjectName("settingsNote");
		return l;
	}

	QString UniqueName(const QString &base) const
	{
		QStringList names;
		for (const NdiCard &c : ndiList_)
			if (c.frame)
				names << c.name->text().trimmed();
		QString n = base;
		for (int i = 2; names.contains(n); i++)
			n = QString("%1 %2").arg(base).arg(i);
		return n;
	}

	std::vector<NdiCfg> CurrentNdi() const
	{
		std::vector<NdiCfg> list;
		for (const NdiCard &c : ndiList_) {
			if (!c.frame)
				continue;
			NdiCfg n;
			n.id = c.id;
			n.name = c.name->text().trimmed();
			const QString f = c.feed->currentData().toString(); /* program, …, bus:2, input:<name> */
			if (f.startsWith("bus:")) {
				n.feed = "bus";
				n.index = f.mid(4).toInt();
			} else if (f.startsWith("input:")) {
				n.feed = "input";
				n.input = f.mid(6);
			} else {
				n.feed = f;
			}
			n.bus = c.bus->currentData().toInt();
			n.autostart = c.autostart->isChecked();
			for (const NdiCfg &old : LoadNdi())
				if (old.id == n.id)
					n.groups = old.groups;
			list.push_back(n);
		}
		return list;
	}

	void AddNdiCard(const NdiCfg &cfg)
	{
		NdiCard c;
		c.id = cfg.id;
		auto *frame = new QFrame(ndiHost_);
		frame->setObjectName("ndiCard");
		frame->setStyleSheet("QFrame#ndiCard { border: 1px solid #33373e; background: #202328; }");
		c.frame = frame;
		auto *g = new QGridLayout(frame);
		g->setColumnStretch(1, 1);
		c.autostart = new QCheckBox(TR("Outputs", "With the program"), frame);
		c.autostart->setToolTip(TR("Outputs", "Starts when MyOBS starts"));
		c.autostart->setChecked(cfg.autostart);
		c.name = new QLineEdit(cfg.name, frame);
		c.name->setPlaceholderText(TR("Outputs", "NDI name, e.g. MyOBS Program"));
		c.name->setToolTip(TR("Outputs", "Receivers see «COMPUTER (name)»"));
		auto *remove = new QPushButton(TR("Outputs", "Delete"), frame);
		remove->setAutoDefault(false);
		auto *top = new QHBoxLayout();
		top->addWidget(c.autostart);
		top->addWidget(c.name, 1);
		top->addWidget(remove);
		g->addLayout(top, 0, 0, 1, 3);

		g->addWidget(new QLabel(TR("Outputs", "Picture"), frame), 1, 0);
		c.feed = new QComboBox(frame);
		c.feed->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		c.feed->setMinimumContentsLength(14);
		c.feed->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		c.feed->addItem(TR("Outputs", "Program"), "program");
		c.feed->addItem(TR("Outputs", "Preview"), "preview");
		c.feed->addItem(TR("Outputs", "Program without overlays"), "clean");
		c.feed->addItem(TR("Outputs", "Multiview"), "multiview");
		for (int i = 0; i < myobs::ScreenBuses::kMax; i++)
			c.feed->addItem(TR("Outputs", "Screen %1").arg(i + 1), QString("bus:%1").arg(i));
		const QStringList inputs = Ctx().inputNames ? Ctx().inputNames() : QStringList();
		for (const QString &n : inputs)
			c.feed->addItem(TR("Outputs", "Input «%1»").arg(n), "input:" + n);
		if (cfg.feed == "input" && !inputs.contains(cfg.input))
			c.feed->addItem(TR("Outputs", "Input «%1» (not in this project)").arg(cfg.input), "input:" + cfg.input);
		const QString key = cfg.feed == "bus" ? QString("bus:%1").arg(cfg.index) : cfg.feed == "input" ? "input:" + cfg.input : cfg.feed;
		c.feed->setCurrentIndex(std::max(0, c.feed->findData(key)));
		g->addWidget(c.feed, 1, 1, 1, 2);

		g->addWidget(new QLabel(TR("Outputs", "Sound"), frame), 2, 0);
		c.bus = new QComboBox(frame);
		for (int b = 0; b < 3; b++)
			c.bus->addItem(TR("Stream", appstreams::kBusNames[b]), b);
		c.bus->addItem(TR("Outputs", "No sound"), -1);
		c.bus->setCurrentIndex(std::max(0, c.bus->findData(cfg.bus)));
		auto *busRow = new QHBoxLayout();
		busRow->addWidget(c.bus);
		busRow->addStretch(1);
		c.button = new QPushButton(TR("Outputs", "Start"), frame);
		c.button->setAutoDefault(false);
		busRow->addWidget(c.button);
		g->addLayout(busRow, 2, 1, 1, 2);
		c.state = new QLabel(frame);
		c.state->setWordWrap(true);
		g->addWidget(c.state, 3, 0, 1, 3);

		const size_t index = ndiList_.size();
		ndiList_.push_back(c);
		connect(remove, &QPushButton::clicked, this, [this, index]() {
			NdiCard &card = ndiList_[index];
			if (Ndi())
				Ndi()->Stop(card.id);
			if (card.frame)
				card.frame->deleteLater();
			card.frame = nullptr;
			SaveNdi(CurrentNdi());
		});
		connect(c.button, &QPushButton::clicked, this, [this, index]() {
			NdiCard &card = ndiList_[index];
			if (!Ndi())
				return;
			if (Ndi()->IsOn(card.id)) {
				Ndi()->Stop(card.id);
			} else {
				SaveNdi(CurrentNdi()); /* starts what is on the card */
				QString e;
				for (const NdiCfg &n : CurrentNdi())
					if (n.id == card.id)
						Ndi()->StartCfg(n, &e);
			}
			RefreshState();
		});
		ndiCards_->addWidget(frame);
	}

	void BuildSrtRows()
	{
		int r = 0;
		for (const appstreams::PlatformCfg &p : SrtPlatforms()) {
			SrtRow row;
			row.id = p.id;
			auto *name = new QLabel(QString("<b>%1</b><br><span style='color:#8a8f97'>%2</span>")
							.arg(p.name.toHtmlEscaped(), appstreams::AddressText(p).toHtmlEscaped()),
						srtHost_);
			name->setWordWrap(true);
			row.autostart = new QCheckBox(TR("Outputs", "With the program"), srtHost_);
			row.autostart->setChecked(p.autostart);
			row.state = new QLabel(srtHost_);
			row.state->setWordWrap(true);
			row.button = new QPushButton(TR("Outputs", "Start"), srtHost_);
			row.button->setAutoDefault(false);
			const QString id = p.id;
			connect(row.button, &QPushButton::clicked, this, [this, id]() {
				appstreams::StreamControl *st = Ctx().streams ? Ctx().streams() : nullptr;
				if (!st)
					return;
				if (FindStream(st->StatusList(), id))
					st->StopOne(id);
				else
					st->StartOne(id);
				RefreshState();
			});
			srtRows_->addWidget(name, r, 0);
			srtRows_->addWidget(row.state, r, 1);
			srtRows_->addWidget(row.autostart, r, 2);
			srtRows_->addWidget(row.button, r, 3);
			srtList_.push_back(row);
			r++;
		}
		if (srtList_.empty()) {
			auto *none = Note(TR("Outputs", "No SRT outputs. «+ SRT output» adds one (it is saved with the «Stream» tab)."), srtHost_);
			srtRows_->addWidget(none, 0, 0, 1, 4);
		}
	}

	void RefreshState()
	{
		const std::vector<myobs::NdiOutputStatus> nst = Ndi() ? Ndi()->Status() : std::vector<myobs::NdiOutputStatus>();
		for (NdiCard &c : ndiList_) {
			if (!c.frame)
				continue;
			const myobs::NdiOutputStatus *s = nullptr;
			for (const myobs::NdiOutputStatus &x : nst)
				if (QString::fromStdString(x.id) == c.id)
					s = &x;
			QColor color("#8a8f97");
			QString text;
			if (s) {
				text = NdiStateText(*s, &color);
			} else {
				text = TR("Outputs", "stopped");
				const QString e = Ndi() ? Ndi()->LastError(c.id) : QString();
				if (!e.isEmpty()) {
					text += ": " + e;
					color = QColor("#e0312b");
				}
			}
			c.state->setText(QString("<span style='color:%1'>%2</span>").arg(color.name(), text.toHtmlEscaped()));
			c.button->setText(s ? TR("Outputs", "Stop") : TR("Outputs", "Start"));
		}
		appstreams::StreamControl *st = Ctx().streams ? Ctx().streams() : nullptr;
		const std::vector<myobs::StreamStatus> sst = st ? st->StatusList() : std::vector<myobs::StreamStatus>();
		for (SrtRow &r : srtList_) {
			const myobs::StreamStatus *s = FindStream(sst, r.id);
			QColor color;
			const QString text = SrtStateText(s, &color);
			r.state->setText(QString("<span style='color:%1'>%2</span>").arg(color.name(), text.toHtmlEscaped()));
			r.button->setText(s ? TR("Outputs", "Stop") : TR("Outputs", "Start"));
		}
	}

	QWidget *ndiHost_ = nullptr, *srtHost_ = nullptr;
	QVBoxLayout *ndiCards_ = nullptr;
	QGridLayout *srtRows_ = nullptr;
	std::vector<NdiCard> ndiList_;
	std::vector<SrtRow> srtList_;
};

/* ---- network inputs («+ SRT», «+ URL») ---- */

inline bool IsNet(obs_source_t *src)
{
	return src && std::string(obs_source_get_unversioned_id(src)) == "myobs_net";
}

inline QJsonObject NetStats(obs_source_t *src)
{
	QJsonObject o;
	if (!IsNet(src))
		return o;
	calldata_t cd = {};
	if (proc_handler_call(obs_source_get_proc_handler(src), "get_net_stats", &cd)) {
		const char *j = calldata_string(&cd, "json");
		if (j)
			o = QJsonDocument::fromJson(QByteArray(j)).object();
	}
	calldata_free(&cd);
	return o;
}

inline bool Reconnect(obs_source_t *src)
{
	if (!IsNet(src))
		return false;
	calldata_t cd = {};
	proc_handler_call(obs_source_get_proc_handler(src), "reconnect", &cd);
	calldata_free(&cd);
	return true;
}

/* all numbers in one line (tile tooltip, «Аналитика») */
inline QString NetDetail(const QJsonObject &o)
{
	QStringList d;
	d << QString("%1 %2").arg(o["proto"].toString(), o["target"].toString());
	if (!o["peer"].toString().isEmpty())
		d << TR("Outputs", "from %1").arg(o["peer"].toString());
	d << TR("Outputs", "%1 kbps").arg(o["kbps"].toDouble(), 0, 'f', 0);
	if (o["proto"].toString() == "SRT")
		d << TR("Outputs", "RTT %1 ms, latency %2 ms, lost %3, recovered %4, dropped %5")
			     .arg(o["rtt_ms"].toDouble(), 0, 'f', 1)
			     .arg(o["latency_ms"].toInt())
			     .arg(o["lost"].toInt())
			     .arg(o["recovered"].toInt())
			     .arg(o["dropped"].toInt());
	if (!o["video"].toString().isEmpty())
		d << TR("Outputs", "%1 %2×%3, %4 fps, %5 decoding")
			     .arg(o["video"].toString().toUpper())
			     .arg(o["width"].toInt())
			     .arg(o["height"].toInt())
			     .arg(o["fps"].toDouble(), 0, 'f', 1)
			     .arg(o["hw"].toBool() ? TR("Outputs", "GPU") : TR("Outputs", "CPU"));
	if (!o["audio"].toString().isEmpty())
		d << TR("Outputs", "sound %1").arg(o["audio"].toString().toUpper());
	if (o["reconnects"].toInt())
		d << TR("Outputs", "reconnects %1").arg(o["reconnects"].toInt());
	if (!o["error"].toString().isEmpty() && o["state"].toString() != "live")
		d << TR("Outputs", "last error: %1").arg(i18n::TrCore(o["error"].toString(), "Plugins"));
	return d.join(", ");
}

/* the tile's state: «SRT 4.8 Mb/s · RTT 12 ms», «ждём :9000», «переподключение» */
inline QString NetStatusText(obs_source_t *src, QString *tip, QColor *color)
{
	const QJsonObject o = NetStats(src);
	const QString state = o["state"].toString();
	if (tip)
		*tip = NetDetail(o);
	if (state == "live") {
		*color = o["since_data_s"].toDouble() > 1.0 ? QColor("#e0b31e") : QColor("#3ec46d");
		QString t = QString("%1 %2 Mb/s").arg(o["proto"].toString()).arg(o["kbps"].toDouble() / 1000.0, 0, 'f', 1);
		if (o["proto"].toString() == "SRT")
			t += TR("Outputs", " · RTT %1 ms").arg(o["rtt_ms"].toDouble(), 0, 'f', 0);
		const int lost = o["dropped"].toInt();
		if (lost)
			t += TR("Outputs", " · lost %1").arg(lost);
		return t;
	}
	*color = QColor("#e0b31e");
	if (state == "listening") {
		const QString target = o["target"].toString();
		const int colon = target.lastIndexOf(':');
		return TR("Outputs", "waiting for the sender :%1").arg(colon >= 0 ? target.mid(colon + 1).section(' ', 0, 0) : QString());
	}
	if (state == "reconnecting") {
		*color = QColor("#e07b1e");
		return TR("Outputs", "reconnecting (%1)").arg(o["reconnects"].toInt());
	}
	if (state == "starting")
		return TR("Outputs", "starting…");
	if (state == "off") {
		*color = QColor("#8a8f97");
		return TR("Outputs", "no address");
	}
	return TR("Outputs", "connecting…");
}

/* ---- commands (category «Выходы») ---- */

inline void RegisterCommands(std::function<obs_source_t *(const myobs::CommandArgs &, size_t)> findInput)
{
	using myobs::CommandArgs;
	myobs::CommandBus &bus = myobs::Commands();
	bus.Register("ndi/start", [](const CommandArgs &a) {
		if (!Ndi())
			return false;
		if (a.empty()) {
			bool ok = true;
			for (const NdiCfg &c : LoadNdi())
				ok = Ndi()->StartCfg(c) && ok;
			return ok;
		}
		return Ndi()->Start(QString::fromStdString(a[0].text));
	});
	bus.Register("ndi/stop", [](const CommandArgs &a) {
		if (!Ndi())
			return false;
		if (a.empty())
			Ndi()->StopAll();
		else
			Ndi()->Stop(QString::fromStdString(a[0].text));
		return true;
	});
	bus.Register("srt/start", [](const CommandArgs &a) { return StartSrt(a.empty() ? QString() : QString::fromStdString(a[0].text)); });
	bus.Register("srt/stop", [](const CommandArgs &a) { return StopSrt(a.empty() ? QString() : QString::fromStdString(a[0].text)); });
	bus.Register("input/reconnect", [findInput](const CommandArgs &a) { return Reconnect(findInput(a, 0)); });
}

/* at the start of MyOBS: the NDI and SRT outputs marked «with the program» */
inline void Autostart()
{
	if (Ndi()) {
		const QStringList errors = Ndi()->StartAutostart();
		for (const QString &e : errors)
			blog(LOG_WARNING, "[MyOBS] NDI autostart: %s", e.toUtf8().constData());
	}
	appstreams::StreamControl *st = Ctx().streams ? Ctx().streams() : nullptr;
	if (st)
		for (const appstreams::PlatformCfg &p : appstreams::LoadPlatforms())
			if (p.autostart)
				st->StartOne(p.id);
}

} // namespace outputsui
