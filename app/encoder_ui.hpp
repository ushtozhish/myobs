/* MyOBS <-> MyOBS Encoder, the MyOBS side (header-only): MyOBS itself never encodes.
 *
 *   - clip tile menu: «Encode to the working codec…» (this clip with its in / out), «Encode several clips…»
 *     (a list, this one ticked), «All project clips not in the working codec (N)» - the files go into the
 *     Encoder's queue (encoder/link/encoder_link.hpp: a request file, the Encoder woken or started);
 *   - the codec badge on every clip tile (probed on a thread, cached by file and time): «H.264 ✓» or «⟳ ProRes»;
 *   - myobs-status.json every second: on air (stream, recording, SRT outputs) and the project's format -
 *     the Encoder warns and asks before it starts during a show;
 *   - a finished file: MyOBS offers to swap the clip's source (in / out recomputed, every setting kept,
 *     the old file stays). A clip on air or in an overlay is never touched: the swap waits and happens
 *     when it leaves the air, with a note in the switching bar (core/clipswap.hpp). */
#pragma once

#include "clipcontrol.hpp"
#include "clipswap.hpp"
#include "encoder_link.hpp"
#include "i18n.hpp"
#include "media.hpp"
#include "switcher.hpp"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <atomic>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace encoderui {

struct ClipRef {
	int index = -1;          // input number - 1
	obs_source_t *source = nullptr;
	QString name;
	QWidget *tile = nullptr; // the input's tile (badge), nullptr when not shown
};

/* what a clip's file is (cached; probed on a thread) */
struct Codec {
	bool known = false;
	bool working = false;
	QString badge, tip;
};

inline QString ClipFile(obs_source_t *s)
{
	obs_data_t *d = obs_source_get_settings(s);
	const QString f = QString::fromUtf8(obs_data_get_string(d, "file"));
	obs_data_release(d);
	return f;
}

class Link : public QObject {
public:
	using Clips = std::function<std::vector<ClipRef>()>;
	using StatusFn = std::function<myobs::enclink::Status()>;

	Link(QWidget *panel, myobs::Switcher *sw, Clips clips, StatusFn status)
		: QObject(panel),
		  panel_(panel),
		  sw_(sw),
		  clips_(std::move(clips)),
		  status_(std::move(status))
	{
		note_ = new QLabel(panel);
		note_->setObjectName("encoderNote");
		note_->setStyleSheet("color: #f28c1e;");
		note_->setWordWrap(false);
		note_->hide();
		timer_.setInterval(1000);
		connect(&timer_, &QTimer::timeout, this, [this]() { Tick(); });
		timer_.start();
	}
	~Link() override
	{
		alive_->store(false);
		myobs::enclink::ClearStatus();
	}

	QLabel *Note() const { return note_; }
	size_t Waiting() const { return pending_.Count(); }

	/* ---- the tile menu ---- */
	void BuildMenu(QMenu *menu, int index, const QString &type)
	{
		one_ = several_ = all_ = nullptr;
		menuIndex_ = index;
		if (type != "clip")
			return;
		menu->addSection(TR("Encoder", "Working codec"));
		one_ = menu->addAction(TR("Encoder", "Encode to the working codec…"));
		one_->setToolTip(TR("Encoder", "MyOBS Encoder: this clip's file with its in / out into the queue"));
		several_ = menu->addAction(TR("Encoder", "Encode several clips…"));
		const int n = (int)NotWorking().size();
		all_ = menu->addAction(TR("Encoder", "All project clips not in the working codec (%1)").arg(n));
		all_->setEnabled(n > 0);
		menu->setToolTipsVisible(true);
	}

	bool Handle(QAction *chosen)
	{
		if (!chosen || (chosen != one_ && chosen != several_ && chosen != all_))
			return false;
		std::vector<ClipRef> list;
		if (chosen == one_) {
			for (const ClipRef &c : clips_())
				if (c.index == menuIndex_)
					list.push_back(c);
		} else if (chosen == all_) {
			list = NotWorking();
		} else {
			list = ChooseSeveral();
		}
		if (!list.empty())
			Send(list);
		return true;
	}

	/* the files into the Encoder's queue (true: handed over) */
	bool Send(const std::vector<ClipRef> &list)
	{
		QList<myobs::enclink::RequestFile> files;
		for (const ClipRef &c : list) {
			myobs::enclink::RequestFile f;
			f.path = ClipFile(c.source);
			if (f.path.isEmpty())
				continue;
			const myobs::clip::Info info = myobs::clip::Get(c.source);
			obs_data_t *d = obs_source_get_settings(c.source);
			f.in = info.ok ? info.in : obs_data_get_int(d, "in_frame");
			f.out = info.ok ? info.out : obs_data_get_int(d, "out_frame");
			obs_data_release(d);
			f.clip = QString::fromUtf8(obs_source_get_uuid(c.source));
			f.name = c.name;
			files << f;
		}
		if (files.isEmpty())
			return false;
		if (myobs::enclink::WriteRequest(files).isEmpty()) {
			QMessageBox::warning(panel_, "MyOBS", TR("Encoder", "The request for MyOBS Encoder could not be written (%1).").arg(myobs::enclink::RequestsDir()));
			return false;
		}
		blog(LOG_INFO, "[MyOBS Encoder] %lld clip(s) sent to MyOBS Encoder", (long long)files.size());
		if (myobs::enclink::Wake())
			return true;
		const QString exe = QCoreApplication::applicationDirPath() + "/" + myobs::enclink::EncoderExeName();
		if (!QFileInfo::exists(exe) || !QProcess::startDetached(exe, {})) {
			QMessageBox::warning(panel_, "MyOBS", TR("Encoder", "MyOBS Encoder is not found next to MyOBS (%1). Install MyOBS again.").arg(exe));
			return false;
		}
		return true;
	}

	/* the badge of a file (cached; "" while it is being probed) */
	Codec CodecOf(const QString &file)
	{
		if (file.isEmpty())
			return {};
		const QFileInfo fi(file);
		const qint64 stamp = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() ^ fi.size() : -1;
		std::lock_guard<std::mutex> lock(*cacheMutex_);
		auto it = cache_->find(file);
		if (it != cache_->end() && it->second.first == stamp)
			return it->second.second;
		(*cache_)[file] = {stamp, Codec{}};
		std::thread([file, stamp, cache = cache_, m = cacheMutex_]() {
			const myobs::enc::MediaInfo info = myobs::enc::Probe(file.toStdString());
			std::vector<std::string> why;
			Codec c;
			c.known = true;
			c.working = myobs::enc::IsWorkingCodec(info, &why);
			if (!info.ok) {
				c.badge = QString::fromUtf8("⚠");
				c.tip = TR("Encoder", "The file does not read: %1").arg(QString::fromStdString(info.error));
			} else if (c.working) {
				c.badge = QString::fromStdString(myobs::enc::ShortCodecName(info.vcodec)) + QString::fromUtf8(" ✓");
				c.tip = TR("Encoder", "Working codec: %1 — instant seeking").arg(QString::fromStdString(myobs::enc::VideoSummary(info)));
			} else {
				c.badge = QString::fromUtf8("⟳ ") + QString::fromStdString(myobs::enc::ShortCodecName(info.vcodec));
				QStringList reasons;
				for (const std::string &w : why)
					reasons << QString::fromStdString(w);
				c.tip = TR("Encoder", "Not in the working codec: %1.\n%2\nRight click → «Encode to the working codec…»")
						.arg(reasons.join(", "), QString::fromStdString(myobs::enc::VideoSummary(info)));
			}
			std::lock_guard<std::mutex> lock(*m);
			(*cache)[file] = {stamp, c};
		}).detach();
		return {};
	}

	/* a finished file: the swap (asked from the operator first) - tests and the demo call it directly */
	void Offer(const myobs::enclink::Done &d)
	{
		ClipRef clip;
		for (const ClipRef &c : clips_())
			if (QString::fromUtf8(obs_source_get_uuid(c.source)) == d.clip)
				clip = c;
		if (!clip.source) {
			blog(LOG_INFO, "[MyOBS Encoder] finished file %s: its clip is not in the project any more", d.output.toUtf8().constData());
			return;
		}
		if (QFileInfo(ClipFile(clip.source)).absoluteFilePath() != QFileInfo(d.source).absoluteFilePath()) {
			blog(LOG_INFO, "[MyOBS Encoder] finished file %s: clip '%s' has another file now", d.output.toUtf8().constData(),
			     clip.name.toUtf8().constData());
			return;
		}
		auto *box = new QMessageBox(QMessageBox::Question, TR("Encoder", "MyOBS Encoder: the file is ready"),
					    TR("Encoder", "Clip «%1»: its file in the working codec is ready:\n%2\n\nSwap the clip's source for it? In / out are "
						      "recomputed, every setting stays, the old file is not deleted.")
						    .arg(clip.name, d.output),
					    QMessageBox::Yes | QMessageBox::No, panel_);
		box->setAttribute(Qt::WA_DeleteOnClose);
		box->setWindowModality(Qt::NonModal); /* the switcher stays usable */
		QPointer<Link> self(this);
		const QString clipId = d.clip;
		connect(box, &QMessageBox::finished, this, [self, d, clipId](int r) {
			if (self && r == QMessageBox::Yes)
				self->Swap(d);
		});
		box->open();
	}

	/* the swap now, or when the clip leaves the air (true: done now) */
	bool Swap(const myobs::enclink::Done &d)
	{
		for (const ClipRef &c : clips_()) {
			if (QString::fromUtf8(obs_source_get_uuid(c.source)) != d.clip)
				continue;
			const myobs::clip::Info info = myobs::clip::Get(c.source);
			obs_data_t *s = obs_source_get_settings(c.source);
			const long long in = info.ok ? info.in : obs_data_get_int(s, "in_frame");
			const long long out = info.ok ? info.out : obs_data_get_int(s, "out_frame");
			obs_data_release(s);
			const double fps = info.ok && info.fps > 0 ? info.fps : 25.0;
			const double newFps = d.fpsDen > 0 && d.fpsNum > 0 ? (double)d.fpsNum / d.fpsDen : fps;
			const myobs::clipswap::Range r = myobs::clipswap::Remap(in, out, fps, d.segStart, d.segEnd, newFps, d.frames);
			const bool now = pending_.Request(c.source, d.output.toStdString(), r, sw_, c.index, c.name.toStdString());
			UpdateNote();
			if (now && onSwapped)
				onSwapped(c.index);
			return now;
		}
		return false;
	}

	/* the project changed after a swap (saved by the panel) */
	std::function<void(int index)> onSwapped;

private:
	std::vector<ClipRef> NotWorking()
	{
		std::vector<ClipRef> out;
		for (const ClipRef &c : clips_()) {
			const Codec k = CodecOf(ClipFile(c.source));
			if (k.known && !k.working)
				out.push_back(c);
		}
		return out;
	}

	std::vector<ClipRef> ChooseSeveral()
	{
		QDialog dlg(panel_);
		dlg.setWindowTitle(TR("Encoder", "Encode clips to the working codec"));
		auto *v = new QVBoxLayout(&dlg);
		auto *hint = new QLabel(TR("Encoder", "Tick the clips: their files go into the MyOBS Encoder queue with their in / out."), &dlg);
		hint->setWordWrap(true);
		v->addWidget(hint);
		auto *list = new QListWidget(&dlg);
		const std::vector<ClipRef> clips = clips_();
		for (const ClipRef &c : clips) {
			const Codec k = CodecOf(ClipFile(c.source));
			auto *item = new QListWidgetItem(QString("%1. %2   %3").arg(c.index + 1).arg(c.name, k.badge), list);
			item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
			item->setCheckState(c.index == menuIndex_ || (k.known && !k.working) ? Qt::Checked : Qt::Unchecked);
			item->setToolTip(QFileInfo(ClipFile(c.source)).fileName() + (k.tip.isEmpty() ? QString() : "\n" + k.tip));
		}
		v->addWidget(list, 1);
		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
		buttons->button(QDialogButtonBox::Ok)->setText(TR("Encoder", "To the Encoder"));
		connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
		connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
		v->addWidget(buttons);
		dlg.resize(460, 420);
		std::vector<ClipRef> chosen;
		if (dlg.exec() != QDialog::Accepted)
			return chosen;
		for (int i = 0; i < list->count() && i < (int)clips.size(); i++)
			if (list->item(i)->checkState() == Qt::Checked)
				chosen.push_back(clips[(size_t)i]);
		return chosen;
	}

	void Tick()
	{
		myobs::enclink::Status st = status_ ? status_() : myobs::enclink::Status();
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi)) {
			st.width = (int)ovi.base_width;
			st.height = (int)ovi.base_height;
			st.fpsNum = (int)ovi.fps_num;
			st.fpsDen = (int)ovi.fps_den;
		}
		st.running = true;
		myobs::enclink::WriteStatus(st, QCoreApplication::applicationPid());

		for (const myobs::enclink::Done &d : myobs::enclink::TakeDone())
			Offer(d);
		const auto swapped = pending_.Poll(sw_, [this](obs_source_t *s) {
			for (const ClipRef &c : clips_())
				if (c.source == s)
					return c.index;
			return -1;
		});
		for (const std::string &name : swapped) {
			blog(LOG_INFO, "[MyOBS Encoder] clip '%s' left the air: source swapped", name.c_str());
			if (onSwapped)
				onSwapped(-1);
		}
		UpdateNote();
		Badges();
	}

	void UpdateNote()
	{
		const auto names = pending_.Names();
		if (names.empty()) {
			note_->hide();
			return;
		}
		QStringList n;
		for (const std::string &s : names)
			n << QString::fromStdString(s);
		note_->setText(QString::fromUtf8("⟳ ") + TR("Encoder", "new file after the air: %1").arg(n.join(", ")));
		note_->setToolTip(TR("Encoder", "These clips are on air or in an overlay: their source is swapped for the encoded file as soon as they leave the air."));
		note_->show();
	}

	/* the codec badge in the clip row of the tile (next to the in / out badge) */
	void Badges()
	{
		for (const ClipRef &c : clips_()) {
			if (!c.tile)
				continue;
			QLabel *badge = c.tile->findChild<QLabel *>("tileCodec");
			if (!badge) {
				QLabel *anchor = c.tile->findChild<QLabel *>("tileBadgeLive");
				QWidget *row = anchor ? anchor->parentWidget() : nullptr;
				auto *layout = row ? qobject_cast<QHBoxLayout *>(row->layout()) : nullptr;
				if (!layout)
					continue;
				badge = new QLabel(row);
				badge->setObjectName("tileCodec");
				layout->insertWidget(std::max(0, layout->count() - 1), badge); /* before the stretch */
			}
			const Codec k = CodecOf(ClipFile(c.source));
			const bool waiting = pending_.Waiting(c.source);
			const QString text = waiting ? QString::fromUtf8("⟳ ") + TR("Encoder", "after the air") : k.badge;
			if (badge->text() != text)
				badge->setText(text);
			const QString color = waiting ? "#f28c1e" : !k.known ? "#6b7079" : k.working ? "#6fbf73" : "#f2b01e";
			const QString style = QString("color: %1; font-size: 10px;").arg(color);
			if (badge->styleSheet() != style)
				badge->setStyleSheet(style);
			const QString tip = waiting ? TR("Encoder", "The encoded file replaces this clip's source when it leaves the air") : k.tip;
			if (badge->toolTip() != tip)
				badge->setToolTip(tip);
			badge->setVisible(!text.isEmpty());
		}
	}

	QWidget *panel_;
	myobs::Switcher *sw_;
	Clips clips_;
	StatusFn status_;
	QLabel *note_;
	QTimer timer_;
	myobs::clipswap::Pending pending_;
	QAction *one_ = nullptr, *several_ = nullptr, *all_ = nullptr;
	int menuIndex_ = -1;
	std::shared_ptr<std::map<QString, std::pair<qint64, Codec>>> cache_ = std::make_shared<std::map<QString, std::pair<qint64, Codec>>>();
	std::shared_ptr<std::mutex> cacheMutex_ = std::make_shared<std::mutex>();
	std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

} // namespace encoderui
