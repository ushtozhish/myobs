/* MyOBS Encoder: preview player with a seek bar and in / out brackets (header-only, Qt Widgets).
 *
 * Keys as in editing programs (the window passes them here while no text field has the focus):
 *   Space play / pause; J / K / L back / pause / forward, J or L again: faster (2x, 4x, 8x);
 *   ← → one frame, Shift + ← → ten frames; I / O in / out here, Alt + I / Alt + O cleared;
 *   Home / End the first / the last frame.
 * Frames are decoded on a thread of their own (FrameReader): the newest wish wins, the window never waits. */
#pragma once

#include "frames.hpp"
#include "media.hpp"
#include "texts.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace encui {

/* the seek bar: the play head, the in..out range between two brackets; drag a bracket to move it */
class Timeline : public QWidget {
public:
	explicit Timeline(QWidget *parent) : QWidget(parent)
	{
		setMinimumHeight(36);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setCursor(Qt::PointingHandCursor);
		setFocusPolicy(Qt::NoFocus);
	}
	QSize sizeHint() const override { return {400, 36}; }

	std::function<void(int64_t)> onSeek;
	std::function<void(int64_t)> onIn, onOut;

	void SetCount(int64_t count)
	{
		count_ = std::max<int64_t>(1, count);
		update();
	}
	void SetPos(int64_t pos)
	{
		if (pos != pos_) {
			pos_ = pos;
			update();
		}
	}
	void SetInOut(int64_t in, int64_t out)
	{
		in_ = in;
		out_ = out;
		update();
	}

protected:
	int X(int64_t f) const { return kPad + (int)std::llround((double)f / std::max<int64_t>(1, count_ - 1) * (width() - 2 * kPad)); }
	int64_t F(int x) const
	{
		const double k = (double)(x - kPad) / std::max(1, width() - 2 * kPad);
		return std::clamp<int64_t>((int64_t)std::llround(k * (count_ - 1)), 0, count_ - 1);
	}
	int64_t OutF() const { return out_ < 0 ? count_ - 1 : std::min(out_, count_ - 1); }

	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		const int h = height(), bar = h / 2 - 6, barH = 12;
		p.fillRect(rect(), QColor("#15171a"));
		p.fillRect(QRect(kPad, bar, width() - 2 * kPad, barH), QColor("#2a2e34"));
		const int xi = X(in_), xo = X(OutF());
		p.fillRect(QRect(xi, bar, std::max(1, xo - xi), barH), QColor("#3a5068"));
		/* seconds ticks */
		p.setPen(QColor("#4a4f57"));
		for (int i = 1; i < 10; i++) {
			const int x = kPad + i * (width() - 2 * kPad) / 10;
			p.drawLine(x, bar + barH, x, bar + barH + 4);
		}
		/* brackets: orange, the in [ and the out ] */
		p.setPen(QPen(QColor("#f28c1e"), 3));
		p.drawLine(xi, 3, xi, h - 4);
		p.drawLine(xi, 3, xi + 6, 3);
		p.drawLine(xi, h - 4, xi + 6, h - 4);
		p.drawLine(xo, 3, xo, h - 4);
		p.drawLine(xo, 3, xo - 6, 3);
		p.drawLine(xo, h - 4, xo - 6, h - 4);
		/* the play head */
		const int xp = X(pos_);
		p.setPen(QPen(QColor("#e0312b"), 2));
		p.drawLine(xp, 1, xp, h - 2);
		p.setBrush(QColor("#e0312b"));
		p.setPen(Qt::NoPen);
		const QPoint tri[3] = {QPoint(xp - 5, 0), QPoint(xp + 5, 0), QPoint(xp, 6)};
		p.drawPolygon(tri, 3);
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		const int x = (int)e->position().x();
		drag_ = std::abs(x - X(in_)) <= 6 ? 1 : std::abs(x - X(OutF())) <= 6 ? 2 : 0;
		Move(x);
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (e->buttons() & Qt::LeftButton)
			Move((int)e->position().x());
	}
	void mouseReleaseEvent(QMouseEvent *) override { drag_ = 0; }

	void Move(int x)
	{
		const int64_t f = F(x);
		if (drag_ == 1 && onIn)
			onIn(std::min(f, OutF()));
		else if (drag_ == 2 && onOut)
			onOut(std::max(f, in_));
		else if (onSeek)
			onSeek(f);
	}

private:
	static constexpr int kPad = 8;
	int64_t count_ = 1, pos_ = 0, in_ = 0, out_ = -1;
	int drag_ = 0;
};

/* the frames come from a thread: the latest frame asked for is decoded, older wishes are dropped */
class FrameThread {
public:
	FrameThread() : thread_([this]() { Run(); }) {}
	~FrameThread()
	{
		{
			std::lock_guard<std::mutex> lock(m_);
			quit_ = true;
		}
		cv_.notify_all();
		thread_.join();
	}
	/* the callback runs on this thread: hand the picture over to the window */
	std::function<void(const myobs::enc::Picture &)> onPicture;

	void Open(const std::string &path)
	{
		std::lock_guard<std::mutex> lock(m_);
		path_ = path;
		reopen_ = true;
		want_ = 0;
		cv_.notify_all();
	}
	void Want(int64_t n)
	{
		std::lock_guard<std::mutex> lock(m_);
		want_ = n;
		cv_.notify_all();
	}

private:
	void Run()
	{
		myobs::enc::FrameReader reader;
		int64_t shown = -2;
		for (;;) {
			std::string path;
			bool reopen = false;
			int64_t n = -1;
			{
				std::unique_lock<std::mutex> lock(m_);
				cv_.wait(lock, [&]() { return quit_ || reopen_ || (want_ >= 0 && want_ != shown); });
				if (quit_)
					return;
				reopen = reopen_;
				reopen_ = false;
				path = path_;
				n = want_;
			}
			if (reopen) {
				reader.Close();
				shown = -2;
				if (!path.empty())
					reader.Open(path, 960, 540);
			}
			if (!reader.IsOpen() || n < 0)
				continue;
			myobs::enc::Picture pic;
			if (reader.Read(n, pic) && onPicture)
				onPicture(pic);
			shown = n;
		}
	}
	std::mutex m_;
	std::condition_variable cv_;
	std::string path_;
	bool reopen_ = false, quit_ = false;
	int64_t want_ = -1;
	std::thread thread_;
};

class Player : public QWidget {
public:
	explicit Player(QWidget *parent) : QWidget(parent)
	{
		setObjectName("player");
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(0, 0, 0, 0);
		root->setSpacing(4);
		view_ = new QLabel(this);
		view_->setObjectName("playerView");
		view_->setAlignment(Qt::AlignCenter);
		view_->setMinimumSize(320, 180);
		view_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored); /* the picture follows the box, never the other way */
		root->addWidget(view_, 1);
		timeline_ = new Timeline(this);
		root->addWidget(timeline_);
		auto *times = new QHBoxLayout();
		times->setSpacing(10);
		posLabel_ = new QLabel(this);
		posLabel_->setObjectName("playerTime");
		inLabel_ = new QLabel(this);
		outLabel_ = new QLabel(this);
		lenLabel_ = new QLabel(this);
		speedLabel_ = new QLabel(this);
		speedLabel_->setObjectName("playerSpeed");
		for (QLabel *l : {posLabel_, inLabel_, outLabel_, lenLabel_, speedLabel_})
			l->setTextInteractionFlags(Qt::NoTextInteraction);
		times->addWidget(posLabel_);
		times->addStretch(1);
		times->addWidget(speedLabel_);
		times->addWidget(inLabel_);
		times->addWidget(outLabel_);
		times->addWidget(lenLabel_);
		root->addLayout(times);

		auto *buttons = new FlowRow(this);
		auto add = [&](const QString &text, const char *tipKey, std::function<void()> run) {
			auto *b = new QPushButton(text, this);
			b->setFocusPolicy(Qt::NoFocus);
			tips_.push_back({b, tipKey});
			connect(b, &QPushButton::clicked, this, [run]() { run(); });
			buttons->Add(b);
			return b;
		};
		add(QString::fromUtf8("|◀"), "First frame (Home)", [this]() { Go(0); });
		add(QString::fromUtf8("◀◀ J"), "Play backwards (J; again: faster)", [this]() { Key(Qt::Key_J, {}); });
		add(QString::fromUtf8("◀|"), "One frame back (←; Shift + ←: ten)", [this]() { Step(-1); });
		play_ = add(QString::fromUtf8("▶"), "Play / pause (Space)", [this]() { Key(Qt::Key_Space, {}); });
		add(QString::fromUtf8("|▶"), "One frame forward (→; Shift + →: ten)", [this]() { Step(1); });
		add(QString::fromUtf8("L ▶▶"), "Play forward (L; again: faster)", [this]() { Key(Qt::Key_L, {}); });
		add(QString::fromUtf8("▶|"), "Last frame (End)", [this]() { Go(count_ - 1); });
		inButton_ = add(QString(), "In point here (I); Alt + I: from the start", [this]() { SetIn(Frame()); });
		outButton_ = add(QString(), "Out point here (O); Alt + O: to the end", [this]() { SetOut(Frame()); });
		resetButton_ = add(QString(), "Whole file: in and out cleared (Alt + I, Alt + O)", [this]() {
			SetIn(0);
			SetOut(-1);
		});
		root->addWidget(buttons);
		keysHelp_ = new QLabel(this);
		keysHelp_->setObjectName("hint");
		keysHelp_->setWordWrap(true);
		root->addWidget(keysHelp_);

		timeline_->onSeek = [this](int64_t f) {
			speed_ = 0;
			Go(f);
		};
		timeline_->onIn = [this](int64_t f) { SetIn(f); };
		timeline_->onOut = [this](int64_t f) { SetOut(f); };
		frames_.onPicture = [p = QPointer<Player>(this)](const myobs::enc::Picture &pic) {
			QImage img(pic.rgb.data(), pic.width, pic.height, pic.width * 3, QImage::Format_RGB888);
			QImage copy = img.copy();
			QMetaObject::invokeMethod(qApp, [p, copy]() {
				if (p)
					p->Show(copy);
			});
		};
		timer_.setInterval(15);
		connect(&timer_, &QTimer::timeout, this, [this]() { Tick(); });
		Retranslate();
		Clear();
	}

	/* in / out changed by the player (keys, brackets): the window keeps them for the file */
	std::function<void(int64_t in, int64_t out)> onRange;

	void Load(const QString &path, int64_t count, double fps, int64_t in, int64_t out)
	{
		path_ = path;
		count_ = std::max<int64_t>(1, count);
		fps_ = fps > 0 ? fps : 25.0;
		in_ = std::clamp<int64_t>(in, 0, count_ - 1);
		out_ = out;
		speed_ = 0;
		pos_ = (double)in_;
		timeline_->SetCount(count_);
		timeline_->SetInOut(in_, out_);
		frames_.Open(path.toStdString());
		setEnabled(true);
		Go(in_);
	}
	void Clear()
	{
		path_.clear();
		count_ = 1;
		speed_ = 0;
		timer_.stop();
		frames_.Open(std::string());
		image_ = QImage();
		view_->setPixmap(QPixmap());
		view_->setText(T("Choose a file in the queue: its picture is shown here"));
		timeline_->SetCount(1);
		timeline_->SetInOut(0, -1);
		setEnabled(false);
		UpdateLabels();
	}
	QString Path() const { return path_; }
	int64_t In() const { return in_; }
	int64_t Out() const { return out_; }
	int64_t Frame() const { return (int64_t)std::floor(pos_ + 1e-6); }
	int Speed() const { return speed_; }

	/* the keys of the player; false: not one of them */
	bool Key(int key, Qt::KeyboardModifiers mods)
	{
		if (path_.isEmpty())
			return false;
		const bool shift = mods & Qt::ShiftModifier, alt = mods & Qt::AltModifier;
		switch (key) {
		case Qt::Key_Space:
			SetSpeed(speed_ != 0 ? 0 : 1);
			return true;
		case Qt::Key_L:
			SetSpeed(speed_ <= 0 ? 1 : std::min(speed_ * 2, 8));
			return true;
		case Qt::Key_J:
			SetSpeed(speed_ >= 0 ? -1 : std::max(speed_ * 2, -8));
			return true;
		case Qt::Key_K:
			SetSpeed(0);
			return true;
		case Qt::Key_Left:
			Step(shift ? -10 : -1);
			return true;
		case Qt::Key_Right:
			Step(shift ? 10 : 1);
			return true;
		case Qt::Key_I:
			SetIn(alt ? 0 : Frame());
			return true;
		case Qt::Key_O:
			SetOut(alt ? -1 : Frame());
			return true;
		case Qt::Key_Home:
			SetSpeed(0);
			Go(0);
			return true;
		case Qt::Key_End:
			SetSpeed(0);
			Go(count_ - 1);
			return true;
		default:
			return false;
		}
	}

	void SetIn(int64_t f)
	{
		in_ = std::clamp<int64_t>(f, 0, count_ - 1);
		if (out_ >= 0 && out_ < in_)
			out_ = -1;
		timeline_->SetInOut(in_, out_);
		UpdateLabels();
		if (onRange)
			onRange(in_, out_);
	}
	void SetOut(int64_t f)
	{
		out_ = f < 0 || f >= count_ - 1 ? -1 : std::max(f, in_);
		timeline_->SetInOut(in_, out_);
		UpdateLabels();
		if (onRange)
			onRange(in_, out_);
	}

	void Retranslate()
	{
		for (auto &[b, key] : tips_)
			b->setToolTip(T(key));
		inButton_->setText("[ " + T("In") + "  I");
		outButton_->setText(T("Out") + "  O ]");
		resetButton_->setText(T("Whole file"));
		keysHelp_->setText(T("Keys: Space — play / pause; J K L — back / pause / forward (again — faster); ← → — a frame, "
				     "with Shift — ten; I / O — in / out, Alt + I / Alt + O — clear; Home / End — first / last frame. "
				     "Only the range from in to out is encoded, exact to the frame."));
		if (path_.isEmpty())
			view_->setText(T("Choose a file in the queue: its picture is shown here"));
		UpdateLabels();
	}

protected:
	void resizeEvent(QResizeEvent *e) override
	{
		QWidget::resizeEvent(e);
		if (!image_.isNull())
			Show(image_);
	}

private:
	/* buttons in rows: a narrow player puts them on two lines (never cut) */
	class FlowRow : public QWidget {
	public:
		explicit FlowRow(QWidget *parent) : QWidget(parent) { setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred); }
		void Add(QWidget *w)
		{
			w->setParent(this);
			items_.push_back(w);
		}
		bool hasHeightForWidth() const override { return true; }
		int heightForWidth(int w) const override { return Place(w, false); }
		QSize sizeHint() const override { return {Place(100000, false) > 0 ? NaturalWidth() : 0, heightForWidth(width() > 0 ? width() : 600)}; }
		QSize minimumSizeHint() const override { return {Widest(), heightForWidth(width() > 0 ? width() : 600)}; }

	protected:
		void resizeEvent(QResizeEvent *) override { Place(width(), true); }
		void showEvent(QShowEvent *) override { Place(width(), true); }

	private:
		int Widest() const
		{
			int w = 0;
			for (QWidget *i : items_)
				w = std::max(w, i->sizeHint().width());
			return w;
		}
		int NaturalWidth() const
		{
			int w = 0;
			for (QWidget *i : items_)
				w += i->sizeHint().width() + kGap;
			return w;
		}
		int Place(int width, bool apply) const
		{
			int x = 0, y = 0, row = 0;
			for (QWidget *i : items_) {
				const QSize s = i->sizeHint();
				if (x > 0 && x + s.width() > width) {
					x = 0;
					y += row + kGap;
					row = 0;
				}
				if (apply)
					i->setGeometry(x, y, s.width(), s.height());
				x += s.width() + kGap;
				row = std::max(row, s.height());
			}
			return y + row;
		}
		static constexpr int kGap = 4;
		std::vector<QWidget *> items_;
	};

	void Show(const QImage &img)
	{
		image_ = img;
		const qreal dpr = devicePixelRatioF();
		QPixmap pm = QPixmap::fromImage(img.scaled(view_->size() * dpr, Qt::KeepAspectRatio, Qt::SmoothTransformation));
		pm.setDevicePixelRatio(dpr);
		view_->setPixmap(pm);
	}

	void SetSpeed(int s)
	{
		speed_ = s;
		if (speed_ != 0) {
			clock_.restart();
			timer_.start();
		} else {
			timer_.stop();
			pos_ = std::floor(pos_ + 1e-6);
		}
		UpdateLabels();
	}

	void Tick()
	{
		const double dt = clock_.restart() / 1000.0;
		double p = pos_ + speed_ * fps_ * dt;
		if (p >= count_ - 1 || p <= 0) {
			p = std::clamp(p, 0.0, (double)(count_ - 1));
			pos_ = p;
			SetSpeed(0);
		}
		pos_ = p;
		Want();
	}

	void Step(int64_t d)
	{
		SetSpeed(0);
		Go(Frame() + d);
	}

	void Go(int64_t f)
	{
		pos_ = (double)std::clamp<int64_t>(f, 0, count_ - 1);
		Want();
	}

	void Want()
	{
		const int64_t f = Frame();
		frames_.Want(f);
		timeline_->SetPos(f);
		UpdateLabels();
	}

	void UpdateLabels()
	{
		const int64_t out = out_ < 0 ? count_ - 1 : out_;
		posLabel_->setText(QString::fromStdString(myobs::enc::Timecode(Frame(), fps_)) + "  (" + T("frame") + " " +
				   QString::number(Frame()) + ")");
		inLabel_->setText(T("In") + " " + QString::fromStdString(myobs::enc::Timecode(in_, fps_)));
		outLabel_->setText(T("Out") + " " + QString::fromStdString(myobs::enc::Timecode(out, fps_)));
		lenLabel_->setText(T("Length") + " " + QString::fromStdString(myobs::enc::Timecode(out - in_ + 1, fps_)));
		speedLabel_->setText(speed_ == 0 ? QString() : QString("%1%2x").arg(speed_ < 0 ? QString::fromUtf8("◀ ") : QString::fromUtf8("▶ ")).arg(std::abs(speed_)));
		play_->setText(speed_ != 0 ? QString::fromUtf8("❚❚") : QString::fromUtf8("▶"));
	}

	QLabel *view_, *posLabel_, *inLabel_, *outLabel_, *lenLabel_, *speedLabel_, *keysHelp_;
	Timeline *timeline_;
	QPushButton *play_, *inButton_, *outButton_, *resetButton_;
	std::vector<std::pair<QPushButton *, const char *>> tips_;
	FrameThread frames_;
	QTimer timer_;
	QElapsedTimer clock_;
	QImage image_;
	QString path_;
	int64_t count_ = 1, in_ = 0, out_ = -1;
	double fps_ = 25.0, pos_ = 0.0;
	int speed_ = 0;
};

} // namespace encui
