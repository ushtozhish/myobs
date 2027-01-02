/* «Аналитика»: one table with everything the operator (or support) needs when something stutters.
 *
 * Engine and computer: CPU, GPU and its encoder engine, memory, render time against the frame budget,
 * frames the renderer and the encoder missed, the multiview. Outputs: the recording and every stream
 * platform (state, frames, dropped, rate, encoder). Inputs: state on air / Preview, real frame rate of
 * live inputs (cameras, NDI, calls, clips - counted by a pass-through probe while the window is open),
 * picture size, clip decoder numbers, call state. Updated every second; «Копировать» puts the table
 * as text on the clipboard for a support message. */
#pragma once

#include "gputime.hpp"

#include "i18n.hpp"

#include <obs.hpp>
#include <util/platform.h>

#include "calls.hpp"
#include "keyer.hpp"
#include "multiview_ui.hpp"
#include "outputs_ui.hpp"
#include "perfmon.hpp"
#include "recorder.hpp"
#include "streamer.hpp"
#include "switcher.hpp"
#include "sysload.hpp"
#include "uiwatch.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDialog>
#include <QFontMetrics>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QScrollBar>
#include <QCloseEvent>
#include <QTableWidget>
#include <QSettings>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <atomic>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace analytics {

/* ---- frame counter: an async pass-through filter on live inputs ---- */

struct ProbeData {
	std::atomic<uint64_t> frames{0};
	std::atomic<uint64_t> lastTs{0};
	std::atomic<uint64_t> maxGapNs{0}; // longest pause between two frames since the last read
};

inline void RegisterProbe()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_fps_probe";
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS frame counter"; };
	info.create = [](obs_data_t *, obs_source_t *) -> void * { return new ProbeData(); };
	info.destroy = [](void *data) { delete static_cast<ProbeData *>(data); };
	info.filter_video = [](void *data, obs_source_frame *frame) -> obs_source_frame * {
		auto *p = static_cast<ProbeData *>(data);
		const uint64_t now = os_gettime_ns();
		const uint64_t last = p->lastTs.exchange(now);
		if (last && now - last > p->maxGapNs.load())
			p->maxGapNs = now - last;
		p->frames++;
		return frame;
	};
	obs_register_source(&info);
}

class Probes {
public:
	~Probes() { Clear(); }

	/* attaches a counter to every async (live) input that has none yet */
	void Attach(myobs::Switcher *sw)
	{
		RegisterProbe();
		for (int i = 0; i < sw->InputCount(); i++) {
			obs_source_t *src = sw->InputSource(i);
			if (!src || probes_.count(src) || !(obs_source_get_output_flags(src) & OBS_SOURCE_ASYNC_VIDEO))
				continue;
			if (live_ && !live_(i))
				continue;
			Probe p;
			p.parent = OBSGetWeakRef(src);
			obs_source_t *filter = obs_source_create_private("myobs_fps_probe", "MyOBS frame counter", nullptr);
			if (!filter)
				continue;
			p.filter = filter; /* OBSSource takes its own reference */
			obs_source_release(filter);
			obs_source_filter_add(src, p.filter);
			p.data = static_cast<ProbeData *>(obs_obj_get_data(p.filter));
			p.timer.start();
			probes_[src] = std::move(p);
		}
	}

	/* frames per second since the last call (-1: no counter on this input); gapMs: longest pause */
	double Fps(obs_source_t *src, double &gapMs)
	{
		gapMs = 0;
		auto it = probes_.find(src);
		if (it == probes_.end() || !it->second.data)
			return -1.0;
		Probe &p = it->second;
		const uint64_t frames = p.data->frames.load();
		const qint64 ms = p.timer.restart();
		const double fps = ms > 0 ? (frames - p.seen) * 1000.0 / ms : 0.0;
		p.seen = frames;
		gapMs = p.data->maxGapNs.exchange(0) / 1e6;
		return fps;
	}

	/* which inputs get a counter (live ones: cameras, NDI, calls, clips) */
	void SetFilter(std::function<bool(int)> live) { live_ = std::move(live); }

	void Clear()
	{
		for (auto &[src, p] : probes_) {
			OBSSource parent = OBSGetStrongRef(p.parent);
			if (parent)
				obs_source_filter_remove(parent, p.filter);
		}
		probes_.clear();
	}

private:
	struct Probe {
		OBSWeakSource parent;
		OBSSource filter;
		ProbeData *data = nullptr;
		uint64_t seen = 0;
		QElapsedTimer timer;
	};
	std::map<obs_source_t *, Probe> probes_;
	std::function<bool(int)> live_;
};

/* ---- the window ---- */

/* a row of another output (the virtual camera, vcam_ui.hpp) */
struct ExtraRow {
	QString name, state, frames, missed, detail;
	QColor color;
};

struct Feeds {
	myobs::Switcher *sw = nullptr;
	std::function<const myobs::Recorder *()> recorder;
	std::function<std::vector<myobs::StreamStatus>()> streams;
	std::function<std::vector<myobs::NdiOutputStatus>()> ndi; // NDI outputs (outputs_ui.hpp)
	std::function<std::vector<ExtraRow>()> more;              // the virtual camera (vcam_ui.hpp)
	std::function<std::vector<ExtraRow>()> bond;              // the bonding chain (bond_ui.hpp): its own tab
	std::function<const SysLoad *()> sys; // sampled by the main window twice a second
	std::function<const perfmon::Monitor *()> perf; // warnings and the cost of every input (same rate)
	std::function<QString(int)> inputType; // «Камера», «Клип», ...
	std::function<bool(int)> liveInput;    // has a frame rate of its own (camera, DeckLink, NDI, call, clip)
	QString gpuName;
};

class Dialog : public QDialog {
public:
	Dialog(QWidget *parent, Feeds feeds) : QDialog(parent), f_(std::move(feeds))
	{
		setWindowTitle(TR("Analytics", "Analytics — MyOBS"));
		setStyleSheet("QDialog { background: #15171a; color: #d8dade; }"
			      "QTableWidget { background: #1b1d21; color: #d8dade; gridline-color: #2c3036; border: 1px solid #2c3036; }"
			      "QHeaderView::section { background: #22252a; color: #c9ccd1; border: 1px solid #2c3036; padding: 4px; }"
			      "QPushButton { background: #22252a; color: #d8dade; border: 1px solid #33373e; padding: 5px 12px; }"
			      "QPushButton:hover { background: #2a2e34; }"
			      "QLabel { color: #8a8f97; }");
		auto *root = new QVBoxLayout(this);
		/* a tab each: the computer and the engine, the video card and the render, the outputs, the bonding, the
		 * inputs - a short table to look at, not a long list to scroll */
		tabs_ = new QTabWidget(this);
		tabs_->setObjectName("analyticsTabs");
		tabs_->setStyleSheet("QTabBar::tab { background: #22252a; color: #c9ccd1; padding: 6px 14px; border: 1px solid #2c3036; }"
				     "QTabBar::tab:selected { background: #2f3339; color: #ffffff; border-bottom: 2px solid #f28c1e; }");
		for (int t = 0; t < kTabs; t++) {
			auto *table = new QTableWidget(0, 5, tabs_);
			table->setHorizontalHeaderLabels({TR("Analytics", "What"), TR("Analytics", "State"), TR("Analytics", "Frames"), TR("Analytics", "Dropped"), TR("Analytics", "Details")});
			table->verticalHeader()->hide();
			table->setEditTriggers(QAbstractItemView::NoEditTriggers);
			table->setSelectionMode(QAbstractItemView::NoSelection);
			table->setWordWrap(true);
			table->setTextElideMode(Qt::ElideNone);
			table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
			auto *h = table->horizontalHeader();
			h->setSectionResizeMode(0, QHeaderView::Interactive);
			h->setSectionResizeMode(1, QHeaderView::Interactive);
			h->setSectionResizeMode(2, QHeaderView::ResizeToContents);
			h->setSectionResizeMode(3, QHeaderView::ResizeToContents);
			h->setSectionResizeMode(4, QHeaderView::Stretch);
			table->setColumnWidth(0, 230);
			table->setColumnWidth(1, 170);
			tables_[t] = table;
			tabs_->addTab(table, TabName(t));
		}
		tabs_->setCurrentIndex(std::clamp(QSettings().value("analytics/tab", 0).toInt(), 0, kTabs - 1));
		connect(tabs_, &QTabWidget::currentChanged, this, [](int i) { QSettings().setValue("analytics/tab", i); });
		root->addWidget(tabs_, 1);
		auto *row = new QHBoxLayout();
		note_ = new QLabel(this);
		note_->setWordWrap(true);
		row->addWidget(note_, 1);
		auto *copy = new QPushButton(TR("Analytics", "Copy"), this);
		copy->setToolTip(TR("Analytics", "The whole table as text — paste it into a message to support"));
		connect(copy, &QPushButton::clicked, this, [this]() {
			QApplication::clipboard()->setText(text_);
			note_->setText(TR("Analytics", "Copied to the clipboard."));
		});
		row->addWidget(copy);
		auto *close = new QPushButton(TR("Analytics", "Close"), this);
		connect(close, &QPushButton::clicked, this, &QDialog::close);
		row->addWidget(close);
		root->addLayout(row);
		resize(1040, 520);
		timer_ = new QTimer(this);
		connect(timer_, &QTimer::timeout, this, [this]() { Update(); });
		timer_->start(1000);
		probes_.SetFilter(f_.liveInput);
		probes_.Attach(f_.sw);
		Update();
	}

	~Dialog() override
	{
		probes_.Clear();
		myobs::SetKeyTiming(false);
		myobs::gpu::SetEnabled(false);
	}

	const QString &Text() const { return text_; }
	void ShowOutputsTab() { tabs_->setCurrentIndex(TabOutputs); } /* (demo) */
	QTableWidget *OutputsTable() const { return tables_[TabOutputs]; }

	void Update()
	{
		if (!isVisible())
			return;
		probes_.Attach(f_.sw); /* inputs added while open */
		rows_.clear();
		Warnings();
		Engine();
		Outputs();
		Bonding();
		Inputs();
		Fill();
	}

protected:
	void closeEvent(QCloseEvent *e) override
	{
		probes_.Clear();
		myobs::SetKeyTiming(false);
		myobs::gpu::SetEnabled(false); /* the GPU timers of the keys only while this window is open */
		QDialog::closeEvent(e);
	}

private:
	/* the tabs */
	static constexpr int kTabs = 5;
	enum { TabEngine = 0, TabGpu = 1, TabOutputs = 2, TabBond = 3, TabInputs = 4 };
	static QString TabName(int t)
	{
		switch (t) {
		case TabEngine:
			return TR("Analytics", "Computer and engine");
		case TabGpu:
			return TR("Analytics", "Video card and render");
		case TabOutputs:
			return TR("Analytics", "Outputs");
		case TabBond:
			return TR("Analytics", "Bonding");
		default:
			return TR("Analytics", "Inputs");
		}
	}
	int tab_ = 0; /* where Section / Add put their rows now */

	struct Row {
		int tab = 0;
		bool section = false;
		QString c[5];
		QColor state; // colour of the state column (invalid = normal)
	};

	void Section(const QString &title)
	{
		Row r;
		r.tab = tab_;
		r.section = true;
		r.c[0] = title;
		rows_.push_back(r);
	}
	void Add(const QString &what, const QString &state, const QString &frames, const QString &missed, const QString &detail,
		 const QColor &color = QColor())
	{
		Row r;
		r.tab = tab_;
		r.c[0] = what;
		r.c[1] = state;
		r.c[2] = frames;
		r.c[3] = missed;
		r.c[4] = detail;
		r.state = color;
		rows_.push_back(r);
	}

	static QString Pct(double v) { return v < 0 ? QString("—") : QString("%1%").arg(v, 0, 'f', 0); }
	static QString Missed(long long missed, long long total)
	{
		if (total <= 0)
			return missed > 0 ? QString::number(missed) : QString("0");
		return QString("%1 (%2%)").arg(missed).arg(100.0 * missed / total, 0, 'f', 2);
	}
	static QColor Good() { return QColor("#3ec46d"); }
	static QColor Warn() { return QColor("#e0b31e"); }
	static QColor Bad() { return QColor("#ff6b5a"); }

	/* per second from a growing counter */
	double Rate(const QString &key, uint64_t value)
	{
		const qint64 now = QDateTime::currentMSecsSinceEpoch();
		auto it = last_.find(key);
		double rate = -1.0;
		if (it != last_.end() && now > it->second.second && value >= it->second.first)
			rate = (value - it->second.first) * 1000.0 / (now - it->second.second);
		last_[key] = {value, now};
		return rate;
	}

	/* what is at risk now and what to do; then what each input costs the renderer */
	void Warnings()
	{
		const perfmon::Monitor *p = f_.perf ? f_.perf() : nullptr;
		if (!p)
			return;
		if (!p->Warnings().empty()) {
			tab_ = TabEngine;
			Section(TR("Analytics", "Warnings"));
			for (auto it = p->Warnings().rbegin(); it != p->Warnings().rend(); ++it)
				Add(it->what, TR("Analytics", "warning"), "", "", it->advice, Bad());
		}
		if (!p->Costs().empty()) {
			tab_ = TabGpu;
			Section(TR("Analytics", "Render cost of the inputs (CPU time per frame, all their pictures)"));
			int n = 0;
			for (const perfmon::Cost &c : p->Costs()) {
				if (n++ >= 8)
					break;
				Add(c.name, TR("Analytics", "%1 ms").arg(c.ms, 0, 'f', 2), "", "",
				    TR("Analytics", "program, Preview, tile, multiview, layers and colour of this input together"),
				    c.ms > 5.0 ? Bad() : c.ms > 2.0 ? Warn() : QColor());
			}
		}
		/* who takes the video card: each part of MyOBS timed on the GPU (while this window is open) */
		myobs::gpu::SetEnabled(true);
		const std::vector<myobs::gpu::Cost> gcosts = myobs::gpu::Snapshot();
		if (!gcosts.empty()) {
			tab_ = TabGpu;
			Section(TR("Analytics", "Video card: what each part takes (GPU time per frame)"));
			for (const myobs::gpu::Cost &c : gcosts) {
				const QString key = QString::fromStdString(c.name);
				const QString arg = key.section(':', 1);
				const QString what = key.startsWith("studio:")       ? TR("Analytics", "3D studio «%1»").arg(arg)
						     : key.startsWith("callreturn:") ? TR("Analytics", "Call «%1»: the picture for the guest").arg(arg)
						     : key == "thumbs"               ? TR("Analytics", "Tiles: live pictures of the inputs")
						     : key == "display:program"      ? TR("Analytics", "Program monitor")
						     : key == "display:source"       ? TR("Analytics", "Preview and source monitors")
						     : key == "display:tiles"        ? TR("Analytics", "Tiles: showing them")
						     : key == "display:native"       ? TR("Analytics", "Browser interaction window")
						     : key == "grab"                 ? TR("Analytics", "Pictures in windows (Layers, Colour, Key, studio)")
										     : key;
				const QString state = c.gpuMs >= 0.0 ? TR("Analytics", "%1 ms").arg(c.perFrame, 0, 'f', 2) : TR("Analytics", "measuring…");
				Add(what, state, "", "",
				    TR("Analytics", "one render %1 ms × %2 per frame; a part inside another is counted in both")
					    .arg(std::max(0.0, c.gpuMs), 0, 'f', 2)
					    .arg(c.renders, 0, 'f', 1),
				    c.perFrame > 8.0 ? Bad() : c.perFrame > 3.0 ? Warn() : QColor());
			}
		}
		/* what every key costs: GPU time of one key render (measured while this window is open) */
		myobs::SetKeyTiming(true);
		const std::vector<myobs::KeyCost> keys = myobs::KeyCosts();
		if (!keys.empty()) {
			tab_ = TabGpu;
			Section(TR("Analytics", "Keys (Chroma / Luma Key): render cost"));
			for (const myobs::KeyCost &k : keys) {
				const double one = k.gpuMs >= 0.0 ? k.gpuMs : -1.0;
				const QString state = one >= 0.0 ? TR("Analytics", "%1 ms GPU").arg(one, 0, 'f', 2) : TR("Analytics", "measuring…");
				Add(QString::fromStdString(k.input) + " · " + (k.luma ? "Luma Key" : "Chroma Key"), state, "", "",
				    TR("Analytics", "%1×%2, %3 render(s) per frame (program, Preview, tile, multiview…), masks: %4, CPU %5 ms per frame")
					    .arg(k.width)
					    .arg(k.height)
					    .arg(k.renders, 0, 'f', 1)
					    .arg(k.masks)
					    .arg(k.cpuMs, 0, 'f', 2),
				    one * std::max(1.0, k.renders) > 4.0 ? Bad() : one * std::max(1.0, k.renders) > 1.5 ? Warn() : QColor());
			}
		}
	}

	void Engine()
	{
		tab_ = TabEngine;
		Section(TR("Analytics", "Engine and computer"));
		const SysLoad *sys = f_.sys ? f_.sys() : nullptr;
		if (sys) {
			Add(TR("Analytics", "CPU"), Pct(sys->cpu), "", "", "MyOBS: " + Pct(sys->myobsCpu),
			    sys->cpu > 90 ? Bad() : sys->cpu > 75 ? Warn() : QColor());
			if (sys->gpus.size() > 1 || (sys->gpus.size() == 1 && !sys->gpus[0].name.empty())) {
				/* every graphics card apart, with its name: which one draws, which one decodes */
				for (const SysLoad::Gpu &g : sys->gpus) {
					const QString name = QString::fromStdString(g.name);
					const bool draws = !f_.gpuName.isEmpty() && name == f_.gpuName;
					Add(TR("Analytics", "GPU: ") + name + (draws ? TR("Analytics", " (draws the program)") : QString()), Pct(g.d3), "", "",
					    TR("Analytics", "3D %1, video encoder %2, video decoder %3").arg(Pct(g.d3), Pct(g.encode), Pct(g.decode)),
					    g.d3 > 90 ? Bad() : g.d3 > 75 ? Warn() : QColor());
				}
			} else {
				Add(TR("Analytics", "GPU: ") + f_.gpuName, Pct(sys->gpu), "", "", TR("Analytics", "video encoder (NVENC/AMF/QSV): ") + Pct(sys->encoder),
				    sys->gpu > 90 ? Bad() : sys->gpu > 75 ? Warn() : QColor());
			}
		}
		{ /* the UI thread: buttons and hot keys answer only when it is free */
			const uiwatch::Stats &ui = uiwatch::Watchdog::Get().GetStats();
			QString detail = TR("Analytics", "pauses over %1 ms of the thread that runs buttons and hot keys; longest %2 ms")
						 .arg(uiwatch::Watchdog::kStallMs, 0, 'f', 0)
						 .arg(ui.longestMs, 0, 'f', 0);
			if (ui.stalls)
				detail += TR("Analytics", "; latest %1 ms, %2 s ago").arg(ui.lastMs, 0, 'f', 0).arg((ui.sinceMs - ui.lastAtMs) / 1000) +
					  (ui.lastStep.empty() ? QString()
							       : TR("Analytics", " (slowest step: %1, %2 ms)")
									 .arg(QString::fromStdString(ui.lastStep))
									 .arg(ui.lastStepMs, 0, 'f', 0));
			const bool recent = ui.stalls && ui.sinceMs - ui.lastAtMs < 10000;
			Add(TR("Analytics", "Interface response"), ui.stalls ? TR("Analytics", "pauses: %1").arg(ui.stalls) : TR("Analytics", "no pauses"), "",
			    QString::number(ui.stalls), detail, recent ? (ui.lastMs > 200 ? Bad() : Warn()) : Good());
		}
		const double gb = 1024.0 * 1024.0 * 1024.0;
		const uint64_t mine = os_get_proc_resident_size(), total = os_get_sys_total_size(), free = os_get_sys_free_size();
		Add(TR("Analytics", "Memory"), TR("Analytics", "MyOBS %1 GB").arg(mine / gb, 0, 'f', 2), "", "",
		    total ? TR("Analytics", "computer: %1 of %2 GB in use").arg((total - free) / gb, 0, 'f', 1).arg(total / gb, 0, 'f', 1)
			  : QString(),
		    total && free < total / 10 ? Bad() : QColor());

		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		const double budget = ovi.fps_num ? 1000.0 * ovi.fps_den / ovi.fps_num : 0.0;
		const double renderMs = obs_get_average_frame_time_ns() / 1e6;
		const uint32_t frames = obs_get_total_frames(), lagged = obs_get_lagged_frames();
		Add(TR("Analytics", "Program render"), TR("Analytics", "%1 / %2 ms").arg(renderMs, 0, 'f', 2).arg(budget, 0, 'f', 1), QString::number(frames),
		    Missed(lagged, frames),
		    TR("Analytics", "%1×%2, %3 fps; GPU frame time against the frame budget; dropped = the frame was late")
			    .arg(ovi.base_width)
			    .arg(ovi.base_height)
			    .arg(ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 0.0, 0, 'f', 2),
		    budget > 0 && renderMs > budget * 0.8 ? Bad() : budget > 0 && renderMs > budget * 0.5 ? Warn() : Good());
		video_t *video = obs_get_video();
		if (video) {
			const uint32_t vt = video_output_get_total_frames(video), vs = video_output_get_skipped_frames(video);
			Add(TR("Analytics", "Encoding (frames handed to encoders)"), vs ? TR("Analytics", "frames dropped") : TR("Analytics", "no drops"), QString::number(vt), Missed(vs, vt),
			    TR("Analytics", "frames the encoder could not take in time (encoder overload)"), vs ? Warn() : Good());
		}
		if (mvui::Host::Instance() && mvui::Host::Instance()->Engine()) {
			myobs::Multiview *mv = mvui::Host::Instance()->Engine();
			const myobs::Multiview::Stats st = mv->GetStats();
			const double rate = Rate("multiview", st.composed);
			const bool used = mv->InUse();
			Add(TR("Analytics", "Multiview"), used ? TR("Analytics", "shown") : TR("Analytics", "not shown"), QString::number(st.composed), QString::number(st.skipped),
			    used ? TR("Analytics", "%1×%2, %3 fps, composed in %4 ms; low priority: the program goes first, drops are given to the program")
					   .arg(st.width)
					   .arg(st.height)
					   .arg(std::max(0.0, rate), 0, 'f', 1)
					   .arg(st.composeMs, 0, 'f', 2)
				 : TR("Analytics", "not drawn, no GPU load"));
		}
	}

	static QString EncoderName(const std::string &id)
	{
		const myobs::EncoderInfo *e = myobs::FindEncoder(id);
		return e ? i18n::TrCore(std::string(e->name)) : QString::fromStdString(id);
	}

	void Outputs()
	{
		tab_ = TabOutputs;
		Section(TR("Analytics", "Outputs"));
		const myobs::Recorder *rec = f_.recorder ? f_.recorder() : nullptr;
		obs_output_t *out = rec ? rec->Output() : nullptr;
		if (rec && rec->Active() && out) {
			const int total = obs_output_get_total_frames(out), dropped = obs_output_get_frames_dropped(out);
			const uint32_t enc = rec->VideoEncoder() ? obs_encoder_get_encoded_frames(rec->VideoEncoder()) : 0;
			const double encFps = Rate("rec-enc", enc);
			Add(TR("Analytics", "Recording"), TR("Analytics", "running"), QString::number(total), Missed(dropped, total),
			    TR("Analytics", "encoder %1%2, encoding %3 fps, %4 MB written")
				    .arg(EncoderName(rec->VideoEncoderId()))
				    .arg(rec->SharedVideo() ? TR("Analytics", " (shared with the stream)") : "")
				    .arg(std::max(0.0, encFps), 0, 'f', 1)
				    .arg(obs_output_get_total_bytes(out) / 1048576.0, 0, 'f', 1),
			    dropped ? Warn() : Good());
		} else {
			const QString err = rec ? i18n::TrCore(rec->Error()) : QString();
			Add(TR("Analytics", "Recording"), TR("Analytics", "not recording"), "—", "—", err.isEmpty() ? QString() : TR("Analytics", "last error: ") + err);
		}
		const std::vector<myobs::StreamStatus> st = f_.streams ? f_.streams() : std::vector<myobs::StreamStatus>();
		if (st.empty())
			Add(TR("Analytics", "Stream"), TR("Analytics", "off"), "—", "—", "");
		for (const myobs::StreamStatus &s : st) {
			QString state = i18n::TrCore(std::string(myobs::StreamStateText(s.state)));
			QColor color = s.state == myobs::StreamState::Live ? Good() : s.state == myobs::StreamState::Waiting ? Bad() : Warn();
			if (s.state == myobs::StreamState::Waiting)
				state += TR("Analytics", " in %1 s").arg((int)std::ceil(s.retryInSec));
			if (s.reconnects)
				state += TR("Analytics", " (%1 attempts)").arg(s.reconnects);
			QString detail;
			if (s.state == myobs::StreamState::Live)
				detail = TR("Analytics", "%1 kbps, network congestion %2%, live for %3 min; ")
						 .arg((int)(s.kbps + 0.5))
						 .arg((int)(s.congestion * 100 + 0.5))
						 .arg(s.liveSec / 60.0, 0, 'f', 1);
			detail += TR("Analytics", "encoder ") + EncoderName(s.encoder) + (s.sharedVideo ? TR("Analytics", " (shared)") : "");
			if (!s.error.empty() && s.state != myobs::StreamState::Live)
				detail += TR("Analytics", "; error: ") + i18n::TrCore(s.error);
			if (!s.protocol.empty())
				detail = QString::fromStdString(s.protocol) + (s.listener ? TR("Analytics", " (listener)") : QString()) + "; " + detail;
			Add(TR("Analytics", "Stream: ") + QString::fromStdString(s.name), state, s.total ? QString::number(s.total) : "—",
			    s.total ? Missed(s.dropped, s.total) : "—", detail, color);
		}
		/* NDI outputs: receivers, tally, rate and what each costs */
		const std::vector<myobs::NdiOutputStatus> nst = f_.ndi ? f_.ndi() : std::vector<myobs::NdiOutputStatus>();
		for (const myobs::NdiOutputStatus &n : nst) {
			QColor color;
			const QString state = outputsui::NdiStateText(n, &color);
			QString detail = TR("Analytics", "%1×%2 %3; our time per frame %4 ms (max %5 ms)")
						 .arg(n.width)
						 .arg(n.height)
						 .arg(QString::fromStdString(n.format))
						 .arg(n.costMs, 0, 'f', 2)
						 .arg(n.maxMs, 0, 'f', 2);
			detail += n.ownRender ? TR("Analytics", "; rendered separately (one more picture on the graphics card per frame)")
					      : TR("Analytics", "; the program picture itself (no extra render)");
			if (n.avMeasured) { /* sound against picture by their time codes: one clock, so no drift */
				detail += TR("Analytics", "; sound against picture %1 ms, drift since the start %2 ms (max %3 ms)")
						  .arg(n.avOffsetMs, 0, 'f', 1)
						  .arg(n.avDriftMs, 0, 'f', 1)
						  .arg(n.avMaxDriftMs, 0, 'f', 1);
				if (std::fabs(n.avMaxDriftMs) > 1000.0 / std::max(1.0, n.fps > 0 ? n.fps : 25.0))
					color = Warn();
			}
			Add(TR("Analytics", "NDI: ") + QString::fromStdString(n.name), n.running ? TR("Analytics", "running") : TR("Analytics", "stopped"),
			    QString::number(n.fps, 'f', 1) + " fps", "—", state + "; " + detail, color);
		}
		if (f_.more)
			for (const ExtraRow &r : f_.more())
				Add(r.name, r.state, r.frames, r.missed, r.detail, r.color);
	}

	/* the bonding chain: this computer's sending and each connection, the server, the held broadcast, the platforms */
	void Bonding()
	{
		tab_ = TabBond;
		const std::vector<ExtraRow> rows = f_.bond ? f_.bond() : std::vector<ExtraRow>();
		if (rows.empty()) {
			Add(TR("Analytics", "Bonding"), TR("Analytics", "off"), "—", "—", TR("Analytics", "No bonding server installed (Settings → Bonding)"));
			return;
		}
		for (const ExtraRow &r : rows)
			Add(r.name, r.state, r.frames, r.missed, r.detail, r.color);
	}

	void Inputs()
	{
		tab_ = TabInputs;
		Section(TR("Analytics", "Inputs"));
		myobs::Switcher *sw = f_.sw;
		const int pg = sw->Program(), pv = sw->Preview();
		for (int i = 0; i < sw->InputCount(); i++) {
			obs_source_t *src = sw->InputSource(i);
			const QString type = f_.inputType ? f_.inputType(i) : QString();
			QString what = QString("%1 · %2").arg(i + 1).arg(QString::fromStdString(sw->InputName(i)));
			QString state = i == pg ? TR("Analytics", "ON AIR") : i == pv ? "PREVIEW" : "—";
			QColor color = i == pg ? QColor("#ff5a4f") : i == pv ? QColor("#f28c1e") : QColor();
			if (src && i != pg && obs_source_active(src))
				state += i == pv ? TR("Analytics", ", running") : TR("Analytics", "running (screen)");
			QStringList detail;
			if (!type.isEmpty())
				detail << type;
			const uint32_t w = src ? obs_source_get_width(src) : 0, h = src ? obs_source_get_height(src) : 0;
			if (w && h)
				detail << QString("%1×%2").arg(w).arg(h);
			double gapMs = 0;
			const double fps = src ? probes_.Fps(src, gapMs) : -1.0;
			QString frames = "—";
			if (fps >= 0) {
				frames = TR("Analytics", "%1 fps").arg(fps, 0, 'f', 1);
				if (gapMs > 0)
					detail << TR("Analytics", "longest gap between frames %1 ms").arg(gapMs, 0, 'f', 0);
			}
			QString missed = "—";
			if (src) {
				calldata_t cd = {};
				if (proc_handler_call(obs_source_get_proc_handler(src), "get_stats", &cd)) { /* clip decoder */
					const char *text = calldata_string(&cd, "text");
					if (text && *text) {
						const QString t = QString::fromUtf8(text);
						/* "hardware|CPU, decoded N, shown N, late N[, error: …]" (English words of the plugin) */
						static const char *const kWords[] = {QT_TRANSLATE_NOOP("Plugins", "hardware"), QT_TRANSLATE_NOOP("Plugins", "CPU"),
										     QT_TRANSLATE_NOOP("Plugins", "decoded"), QT_TRANSLATE_NOOP("Plugins", "shown"),
										     QT_TRANSLATE_NOOP("Plugins", "late"), QT_TRANSLATE_NOOP("Plugins", "error:")};
						(void)kWords;
						QStringList parts;
						for (const QString &part : t.split(", ")) {
							const int space = part.indexOf(' ');
							const QString word = space < 0 ? part : part.left(space);
							if (word == "late")
								missed = part.mid(space + 1).trimmed();
							parts << i18n::TrCore(word, "Plugins") +
									 (space < 0 ? QString() : " " + i18n::TrCore(part.mid(space + 1), "Plugins"));
						}
						detail << TR("Analytics", "decoder: ") + parts.join(", ");
					}
				}
				calldata_free(&cd);
				if (outputsui::IsNet(src)) { /* «+ SRT» / «+ URL»: the connection's numbers */
					const QJsonObject o = outputsui::NetStats(src);
					detail << TR("Analytics", "network: ") + outputsui::NetDetail(o);
					if (o["state"].toString() != "live")
						color = Bad();
					else if (o["dropped"].toInt() > 0 || o["since_data_s"].toDouble() > 1.0)
						color = Warn();
				}
				if (myobs::Calls::IsCall(src)) {
					const myobs::CallStatus cs = myobs::Calls::Status(src);
					if (cs.known) {
						const QString call = !cs.running   ? TR("Analytics", "receiver not started")
								     : !cs.signaling ? TR("Analytics", "no connection to the call server")
								     : cs.guest      ? TR("Analytics", "guest connected")
										     : TR("Analytics", "waiting for the guest");
						detail << TR("Analytics", "call: ") + call;
						if (cs.guest)
							detail << TR("Analytics", "from the guest: %1 video frames, %2 audio frames").arg(cs.videoFrames).arg(cs.audioFrames);
						if (cs.guest && cs.netActive) {
							/* network quality of the guest: what arrives, loss before / after repair, delay */
							detail << TR("Analytics", "guest network: video %1 kbit/s (asked %2), loss %3 % (after repair %4 %), RTT %5 ms, jitter %6 ms, %7 fps, %8")
									  .arg(cs.videoKbps)
									  .arg(cs.targetKbps)
									  .arg(cs.lossPercent, 0, 'f', 1)
									  .arg(cs.residualLossPercent, 0, 'f', 2)
									  .arg(cs.rttMs)
									  .arg(cs.jitterMs)
									  .arg(cs.fps, 0, 'f', 0)
									  .arg(QString::fromStdString(cs.decoder));
							detail << TR("Analytics", "repairs: %1 asked again, %2 repaired, %3 lost, %4 keyframe requests, picture pauses %5 (longest %6 ms), sound concealed %7 ms")
									  .arg(cs.nacks)
									  .arg(cs.recovered)
									  .arg(cs.lost)
									  .arg(cs.keyframes)
									  .arg(cs.stalls)
									  .arg(cs.longestStallMs)
									  .arg(cs.audioConcealedMs);
							if (cs.Weak()) {
								detail << TR("Analytics", "weak connection of the guest");
								color = Bad();
							}
						}
						if (!cs.event.empty())
							detail << TR("Analytics", "last step: ") + QString::fromStdString(cs.event);
						if (!cs.signaling || !cs.running)
							color = Bad();
					}
				}
			}
			Add(what, state, frames, missed, detail.join("; "), color);
		}
	}

	void Fill()
	{
		QString text = TR("Analytics", "MyOBS — analytics, %1\n").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss"));
		for (int t = 0; t < kTabs; t++) {
			std::vector<const Row *> rows;
			for (const Row &r : rows_)
				if (r.tab == t)
					rows.push_back(&r);
			QTableWidget *table = tables_[t];
			bool trouble = false;
			text += "\n### " + TabName(t) + "\n";
			const bool shape = table->rowCount() != (int)rows.size() || sections_[t] != SectionSig(rows);
			table->setUpdatesEnabled(false);
			if (shape) { /* other rows: laid out again; else the cells change in place (nothing jumps) */
				table->clearSpans();
				table->setRowCount((int)rows.size());
				sections_[t] = SectionSig(rows);
			}
			const QFontMetrics fm(table->font());
			for (int r = 0; r < (int)rows.size(); r++) {
				const Row &row = *rows[r];
				if (row.section) {
					QTableWidgetItem *item = Cell(table, r, 0);
					if (item->text() != row.c[0])
						item->setText(row.c[0]);
					if (shape) {
						QFont f = item->font();
						f.setBold(true);
						item->setFont(f);
						item->setForeground(QColor("#f28c1e"));
						item->setBackground(QColor("#22252a"));
						for (int c = 1; c < 5; c++)
							Cell(table, r, c);
						table->setSpan(r, 0, 1, 5);
					}
					text += "\n== " + row.c[0] + " ==\n";
					continue;
				}
				bool changed = shape;
				for (int c = 0; c < 5; c++) {
					QTableWidgetItem *item = Cell(table, r, c);
					if (item->text() != row.c[c]) {
						/* a longer or shorter text may need another height */
						changed = changed || item->text().length() / 20 != row.c[c].length() / 20;
						item->setText(row.c[c]);
						item->setToolTip(row.c[c]);
					}
					if (c == 1) {
						const QBrush want = row.state.isValid() ? QBrush(row.state) : QBrush(QColor("#d8dade"));
						if (item->foreground() != want)
							item->setForeground(want);
					}
				}
				trouble = trouble || (row.state.isValid() && row.state.red() > 200 && row.state.green() < 130); /* red: Bad() or the bonding's red */
				if (changed) {
					int h = fm.height() + 10;
					for (int c = 0; c < 5; c++) {
						const int w = std::max(20, table->columnWidth(c) - 14);
						h = std::max(h, fm.boundingRect(QRect(0, 0, w, 100000), Qt::TextWordWrap, row.c[c]).height() + 10);
					}
					if (h != table->rowHeight(r))
						table->setRowHeight(r, h);
				}
				QStringList parts;
				for (int c = 0; c < 5; c++)
					if (!row.c[c].isEmpty())
						parts << row.c[c];
				text += parts.join(" | ") + "\n";
			}
			table->setUpdatesEnabled(true);
			/* a tab with something red shows it on its title */
			const QString title = trouble ? QString::fromUtf8("\u25CF ") + TabName(t) : TabName(t);
			if (tabs_->tabText(t) != title) {
				tabs_->setTabText(t, title);
				tabs_->tabBar()->setTabTextColor(t, trouble ? Bad() : QColor());
			}
		}
		text_ = text;
	}

	static QString SectionSig(const std::vector<const Row *> &rows)
	{
		QString sig;
		for (const Row *r : rows)
			sig += r->section ? "S" + r->c[0] : QString(".");
		return sig;
	}
	static QTableWidgetItem *Cell(QTableWidget *t, int r, int c)
	{
		QTableWidgetItem *item = t->item(r, c);
		if (!item) {
			item = new QTableWidgetItem();
			t->setItem(r, c, item);
		}
		return item;
	}

	Feeds f_;
	QTabWidget *tabs_ = nullptr;
	QTableWidget *tables_[kTabs] = {};
	QString sections_[kTabs];
	QLabel *note_ = nullptr;
	QTimer *timer_ = nullptr;
	Probes probes_;
	std::vector<Row> rows_;
	std::map<QString, std::pair<uint64_t, qint64>> last_;
	QString text_;
};

} // namespace analytics
