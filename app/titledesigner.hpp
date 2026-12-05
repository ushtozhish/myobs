/* Title Designer: the editor of a title document (core/titledoc.hpp) - the window that opens for a «Титр» /
 * «Таймер» input (titlesui::TitleEditor).
 *
 *  ┌ tool bar: templates, open / save «.myobstitle», + layer, undo / redo, align / distribute, zoom, background
 *  ├ layers (order, groups, visible, locked) │ the picture (drag, handles, rotation, safe areas) │ tabs:
 *  │                                         │                                                 │ Layer / Animation /
 *  │                                         │                                                 │ Data / Title
 *  └ time line: phases In / Hold / Out (markers), tracks of key frames (diamonds), play In / Out
 *
 * The window edits a copy: a private «Титр» source shows it at the time line's time (TitleScrub) or plays it
 * (TitlePreviewPlay); «Применить» / «OK» put the document into the input (on air it changes at once),
 * «Отмена» puts back what the input had. A title made before the designer is converted on opening (it
 * looks the same) and keeps its old form until «OK».
 * Undo / redo: the document as JSON before every change (Ctrl+Z, Ctrl+Y / Ctrl+Shift+Z). */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "dialogfit.hpp"
#include "gradient_ui.hpp"
#include "knob.hpp"
#include "props.hpp"
#include "titles.hpp"
#include "titledoc.hpp"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace titlesui {

namespace td = myobs::title;

inline QString TT(const char *s)
{
	return QCoreApplication::translate("Titles", s);
}
inline QString Q(const std::string &s)
{
	return QString::fromUtf8(s.c_str());
}
inline std::string S(const QString &s)
{
	return s.toUtf8().toStdString();
}
inline QColor Abgr(uint32_t c)
{
	return QColor((int)(c & 0xFF), (int)((c >> 8) & 0xFF), (int)((c >> 16) & 0xFF), (int)((c >> 24) & 0xFF));
}
inline uint32_t ToAbgrU(const QColor &c)
{
	return ((uint32_t)c.alpha() << 24) | ((uint32_t)c.blue() << 16) | ((uint32_t)c.green() << 8) | (uint32_t)c.red();
}

/* the library of the operator's own templates (all projects) */
inline QString TemplateFolder()
{
	const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/titles";
	QDir().mkpath(dir);
	return dir;
}

/* what the windows of the designer share: the document, the selection, the time */
struct DesignState {
	td::Doc doc;
	std::vector<std::string> sel; /* selected layer ids, the first = the main one */
	double time = 1.0;
	std::map<std::string, std::pair<double, double>> fitSizes; /* W, H of layers that follow their text */
	uint32_t cw = 1920, ch = 1080;                            /* the project's canvas */
	double fps = 30.0;
	enum Change { Values = 1, Structure = 2, Selection = 4, Time = 8 };
	std::function<void(const QString &key)> snapshot; /* before an edit (undo); the same key in a row = one step */
	std::function<void(int what)> changed;

	int Index(const std::string &id) const { return doc.Find(id); }
	td::Layer *Sel()
	{
		const int i = sel.empty() ? -1 : doc.Find(sel.front());
		return i >= 0 ? &doc.layers[i] : nullptr;
	}
	bool IsSel(const std::string &id) const { return std::find(sel.begin(), sel.end(), id) != sel.end(); }
	void Select(const std::string &id, bool add = false)
	{
		if (!add)
			sel.clear();
		if (!id.empty()) {
			auto it = std::find(sel.begin(), sel.end(), id);
			if (it != sel.end()) {
				if (add)
					sel.erase(it);
			} else {
				sel.push_back(id);
			}
		}
	}
	/* document units -> the project canvas (px), as the engine draws it */
	td::Affine DocToCanvas() const
	{
		const double dw = std::max(16, doc.w), dh = std::max(16, doc.h);
		const double s = std::min(cw / dw, ch / dh);
		td::Affine m;
		m.a = m.d = s;
		m.e = (cw - dw * s) / 2.0;
		m.f = (ch - dh * s) / 2.0;
		return m;
	}
	std::array<double, td::kProps> Vals(int i) const
	{
		std::array<double, td::kProps> v = td::Values(doc.layers[i], time);
		auto it = fitSizes.find(doc.layers[i].id);
		if (it != fitSizes.end() && !doc.layers[i].fitIds.empty())
			v[(int)td::Prop::W] = it->second.first;
		return v;
	}
	/* the layer's box -> document units, through its groups */
	td::Affine Matrix(int i) const
	{
		std::map<std::string, std::pair<double, double>> sizes;
		for (const auto &kv : fitSizes) {
			const int k = doc.Find(kv.first);
			if (k >= 0 && !doc.layers[k].fitIds.empty())
				sizes[kv.first] = kv.second;
		}
		return td::CanvasMatrix(doc, i, time, &sizes);
	}
	td::Affine ParentMatrix(int i) const
	{
		const int p = i >= 0 && !doc.layers[i].parent.empty() ? doc.Find(doc.layers[i].parent) : -1;
		return p >= 0 ? Matrix(p) : td::Affine();
	}
	/* hidden or locked, also through its groups */
	bool Hidden(int i) const
	{
		for (int k = i, n = 0; k >= 0 && n < 32; n++) {
			if (!doc.layers[k].visible)
				return true;
			k = doc.layers[k].parent.empty() ? -1 : doc.Find(doc.layers[k].parent);
		}
		return false;
	}
	bool Locked(int i) const
	{
		for (int k = i, n = 0; k >= 0 && n < 32; n++) {
			if (doc.layers[k].locked)
				return true;
			k = doc.layers[k].parent.empty() ? -1 : doc.Find(doc.layers[k].parent);
		}
		return false;
	}
	/* the layer's box in document units (axis-aligned around its corners) */
	QRectF Bounds(int i) const
	{
		const td::Affine m = Matrix(i);
		const auto v = Vals(i);
		const double W = v[(int)td::Prop::W], H = v[(int)td::Prop::H];
		double xs[4], ys[4];
		m.Map(0, 0, xs[0], ys[0]);
		m.Map(W, 0, xs[1], ys[1]);
		m.Map(W, H, xs[2], ys[2]);
		m.Map(0, H, xs[3], ys[3]);
		const double x0 = *std::min_element(xs, xs + 4), x1 = *std::max_element(xs, xs + 4);
		const double y0 = *std::min_element(ys, ys + 4), y1 = *std::max_element(ys, ys + 4);
		return QRectF(x0, y0, x1 - x0, y1 - y0);
	}
	/* moves a layer by (dx, dy) document units (its parent may be a turned group) */
	void MoveBy(int i, double dx, double dy)
	{
		const td::Affine inv = ParentMatrix(i).Inverse();
		const double px = inv.a * dx + inv.c * dy, py = inv.b * dx + inv.d * dy;
		td::Layer &l = doc.layers[i];
		const auto v = td::Values(l, time);
		td::EditValue(doc, l, td::Prop::X, time, v[(int)td::Prop::X] + px);
		td::EditValue(doc, l, td::Prop::Y, time, v[(int)td::Prop::Y] + py);
	}
	void Snapshot(const QString &key)
	{
		if (snapshot)
			snapshot(key);
	}
	void Changed(int what)
	{
		if (changed)
			changed(what);
	}
};

/* ---------------------------------------------------------------------------------------------- */
/* the picture: the title at the time line's time; layers moved, sized and turned with the mouse    */

class DesignCanvas : public QWidget {
public:
	DesignCanvas(DesignState *st, QWidget *parent) : QWidget(parent), st_(st)
	{
		setObjectName("titleCanvas");
		setMouseTracking(true);
		setFocusPolicy(Qt::StrongFocus);
		setMinimumSize(320, 180);
	}
	double zoom = 0.0; /* 0 = fit the window, else canvas px -> widget px */
	bool safeAreas = true;
	QImage picture;
	std::function<void(double)> onZoom; /* Ctrl + wheel */

	QRectF CanvasRect() const
	{
		const double cw = st_->cw, ch = st_->ch;
		const double m = 12.0;
		double z = zoom;
		if (z <= 0.0) {
			const QWidget *vp = parentWidget() ? parentWidget() : this;
			z = std::max(0.05, std::min((vp->width() - 2 * m) / cw, (vp->height() - 2 * m) / ch));
		}
		const double w = cw * z, h = ch * z;
		const double x = std::max(m, (width() - w) / 2.0), y = std::max(m, (height() - h) / 2.0);
		return QRectF(x, y, w, h);
	}
	double Scale() const { return CanvasRect().width() / std::max(1u, st_->cw); }
	/* document units -> widget px */
	td::Affine DocToWidget() const
	{
		const QRectF r = CanvasRect();
		const double k = r.width() / std::max(1u, st_->cw);
		td::Affine w;
		w.a = w.d = k;
		w.e = r.x();
		w.f = r.y();
		return w * st_->DocToCanvas();
	}
	QSize PictureSize() const
	{
		const QRectF r = CanvasRect();
		const qreal dpr = devicePixelRatioF();
		int w = (int)std::lround(r.width() * dpr), h = (int)std::lround(r.height() * dpr);
		if (w > 1920) {
			h = h * 1920 / w;
			w = 1920;
		}
		return QSize(std::max(16, w), std::max(9, h));
	}
	QSize sizeHint() const override
	{
		if (zoom <= 0.0)
			return QSize(640, 360);
		return QSize((int)(st_->cw * zoom + 24), (int)(st_->ch * zoom + 24));
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.fillRect(rect(), QColor("#1b1e21"));
		const QRectF r = CanvasRect();
		if (!picture.isNull())
			g.drawImage(r, picture);
		else
			g.fillRect(r, QColor("#2b3033"));
		g.setPen(QPen(QColor("#5a6068"), 1));
		g.drawRect(r.adjusted(-0.5, -0.5, 0.5, 0.5));
		if (safeAreas) { /* action safe 90 %, title safe 80 %, the centre */
			QPen p(QColor(255, 255, 255, 110), 1, Qt::DashLine);
			g.setPen(p);
			for (double m : {0.05, 0.10})
				g.drawRect(QRectF(r.x() + r.width() * m, r.y() + r.height() * m, r.width() * (1 - 2 * m), r.height() * (1 - 2 * m)));
			g.setPen(QPen(QColor(255, 255, 255, 70), 1, Qt::DotLine));
			g.drawLine(QPointF(r.center().x(), r.y()), QPointF(r.center().x(), r.bottom()));
			g.drawLine(QPointF(r.x(), r.center().y()), QPointF(r.right(), r.center().y()));
		}
		const td::Affine dw = DocToWidget();
		auto quad = [&](int i) {
			const td::Affine m = dw * st_->Matrix(i);
			const auto v = st_->Vals(i);
			const double W = v[(int)td::Prop::W], H = v[(int)td::Prop::H];
			QPolygonF q;
			for (auto c : {std::pair<double, double>{0, 0}, {W, 0}, {W, H}, {0, H}}) {
				double x, y;
				m.Map(c.first, c.second, x, y);
				q << QPointF(x, y);
			}
			return q;
		};
		if (hover_ >= 0 && hover_ < (int)st_->doc.layers.size() && !st_->IsSel(st_->doc.layers[hover_].id)) {
			g.setPen(QPen(QColor(200, 210, 220, 150), 1));
			g.drawPolygon(quad(hover_));
		}
		for (const std::string &id : st_->sel) {
			const int i = st_->Index(id);
			if (i < 0)
				continue;
			g.setPen(QPen(QColor("#4aa3ff"), 1));
			g.setBrush(Qt::NoBrush);
			g.drawPolygon(quad(i));
		}
		if (st_->sel.size() == 1) {
			const int i = st_->Index(st_->sel.front());
			if (i >= 0 && !st_->Locked(i)) {
				g.setPen(QPen(QColor("#4aa3ff"), 1));
				g.setBrush(QColor("#ffffff"));
				for (const Handle &h : Handles(i))
					g.drawRect(QRectF(h.pos.x() - 4, h.pos.y() - 4, 8, 8));
				/* the anchor point */
				const auto v = st_->Vals(i);
				double ax, ay;
				(dw * st_->Matrix(i)).Map(v[(int)td::Prop::AnchorX] / 100.0 * v[(int)td::Prop::W],
							 v[(int)td::Prop::AnchorY] / 100.0 * v[(int)td::Prop::H], ax, ay);
				g.setPen(QPen(QColor("#ff9f1a"), 1.5));
				g.drawLine(QPointF(ax - 6, ay), QPointF(ax + 6, ay));
				g.drawLine(QPointF(ax, ay - 6), QPointF(ax, ay + 6));
			}
		}
		if (band_) {
			g.setPen(QPen(QColor("#4aa3ff"), 1, Qt::DashLine));
			g.setBrush(QColor(74, 163, 255, 40));
			g.drawRect(QRectF(pressPos_, lastPos_).normalized());
		}
		g.setPen(QPen(QColor("#ff3df2"), 1));
		for (double x : guideX_)
			g.drawLine(QPointF(x, 0), QPointF(x, height()));
		for (double y : guideY_)
			g.drawLine(QPointF(0, y), QPointF(width(), y));
	}

	struct Handle {
		int hx = 0, hy = 0; /* -1 left / top, 0 middle, 1 right / bottom; rotate: hy = -2 */
		QPointF pos;
	};
	std::vector<Handle> Handles(int i) const
	{
		std::vector<Handle> out;
		const td::Affine m = DocToWidget() * st_->Matrix(i);
		const auto v = st_->Vals(i);
		const double W = v[(int)td::Prop::W], H = v[(int)td::Prop::H];
		for (int hy = -1; hy <= 1; hy++)
			for (int hx = -1; hx <= 1; hx++) {
				if (!hx && !hy)
					continue;
				double x, y;
				m.Map((hx + 1) / 2.0 * W, (hy + 1) / 2.0 * H, x, y);
				out.push_back({hx, hy, QPointF(x, y)});
			}
		/* rotation: above the top middle, 26 px away on the screen */
		double tx, ty, ux, uy;
		m.Map(W / 2, 0, tx, ty);
		m.Map(W / 2, H, ux, uy);
		double dx = tx - ux, dy = ty - uy;
		const double len = std::max(1e-6, std::hypot(dx, dy));
		out.push_back({0, -2, QPointF(tx + dx / len * 26, ty + dy / len * 26)});
		return out;
	}

	int HitLayer(const QPointF &p, bool groups) const
	{
		const td::Affine dw = DocToWidget();
		const std::vector<int> order = td::DrawOrder(st_->doc);
		for (auto it = order.rbegin(); it != order.rend(); ++it) {
			const int i = *it;
			const td::Layer &l = st_->doc.layers[i];
			if (st_->Hidden(i) || st_->Locked(i) || (l.type == td::LayerType::Group && !groups))
				continue;
			const td::Affine inv = (dw * st_->Matrix(i)).Inverse();
			double x, y;
			inv.Map(p.x(), p.y(), x, y);
			const auto v = st_->Vals(i);
			if (x >= 0 && y >= 0 && x <= v[(int)td::Prop::W] && y <= v[(int)td::Prop::H])
				return i;
		}
		return -1;
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		setFocus();
		pressPos_ = lastPos_ = e->position();
		mode_ = Mode::None;
		moved_ = false;
		if (e->button() != Qt::LeftButton)
			return;
		/* a handle of the one selected layer */
		if (st_->sel.size() == 1) {
			const int i = st_->Index(st_->sel.front());
			if (i >= 0 && !st_->Locked(i))
				for (const Handle &h : Handles(i))
					if (std::hypot(h.pos.x() - pressPos_.x(), h.pos.y() - pressPos_.y()) <= 7.0) {
						mode_ = h.hy == -2 ? Mode::Rotate : Mode::Resize;
						hx_ = h.hx;
						hy_ = h.hy;
						Begin();
						return;
					}
		}
		const bool add = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
		const int hit = HitLayer(pressPos_, e->modifiers() & Qt::AltModifier);
		if (hit >= 0) {
			const std::string &id = st_->doc.layers[hit].id;
			if (add)
				st_->Select(id, true);
			else if (!st_->IsSel(id))
				st_->Select(id);
			else { /* the clicked one becomes the main one */
				st_->sel.erase(std::find(st_->sel.begin(), st_->sel.end(), id));
				st_->sel.insert(st_->sel.begin(), id);
			}
			st_->Changed(DesignState::Selection);
			if (st_->IsSel(id)) {
				mode_ = Mode::Move;
				Begin();
			}
		} else {
			if (!add) {
				st_->sel.clear();
				st_->Changed(DesignState::Selection);
			}
			mode_ = Mode::Band;
			band_ = true;
		}
		update();
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		lastPos_ = e->position();
		if (mode_ == Mode::None) {
			const int h = HitLayer(lastPos_, false);
			if (h != hover_) {
				hover_ = h;
				update();
			}
			/* the cursor over a handle */
			Qt::CursorShape cur = Qt::ArrowCursor;
			if (st_->sel.size() == 1) {
				const int i = st_->Index(st_->sel.front());
				if (i >= 0 && !st_->Locked(i))
					for (const Handle &hd : Handles(i))
						if (std::hypot(hd.pos.x() - lastPos_.x(), hd.pos.y() - lastPos_.y()) <= 7.0)
							cur = hd.hy == -2 ? Qt::CrossCursor : (hd.hx && hd.hy ? (hd.hx == hd.hy ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor)
												   : hd.hx ? Qt::SizeHorCursor : Qt::SizeVerCursor);
			}
			setCursor(cur);
			return;
		}
		if (!moved_ && std::hypot(lastPos_.x() - pressPos_.x(), lastPos_.y() - pressPos_.y()) < 2.0)
			return;
		if (!moved_ && mode_ != Mode::Band)
			st_->Snapshot("canvas"); /* one undo step for the whole drag */
		moved_ = true;
		const bool shift = e->modifiers() & Qt::ShiftModifier;
		switch (mode_) {
		case Mode::Move:
			DoMove(shift);
			break;
		case Mode::Resize:
			DoResize(shift);
			break;
		case Mode::Rotate:
			DoRotate(shift);
			break;
		case Mode::Band:
			update();
			break;
		case Mode::None:
			break;
		}
	}
	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (mode_ == Mode::Band && band_) {
			const QRectF br = QRectF(pressPos_, lastPos_).normalized();
			if (br.width() > 3 && br.height() > 3) {
				const td::Affine dw = DocToWidget();
				for (size_t i = 0; i < st_->doc.layers.size(); i++) {
					const td::Layer &l = st_->doc.layers[i];
					if (st_->Hidden((int)i) || st_->Locked((int)i) || l.type == td::LayerType::Group)
						continue;
					const QRectF b = st_->Bounds((int)i);
					double x0, y0, x1, y1;
					dw.Map(b.left(), b.top(), x0, y0);
					dw.Map(b.right(), b.bottom(), x1, y1);
					if (br.intersects(QRectF(QPointF(x0, y0), QPointF(x1, y1)).normalized()) && !st_->IsSel(l.id))
						st_->sel.push_back(l.id);
				}
				st_->Changed(DesignState::Selection);
			}
		}
		band_ = false;
		mode_ = Mode::None;
		guideX_.clear();
		guideY_.clear();
		update();
	}
	void wheelEvent(QWheelEvent *e) override
	{
		if (e->modifiers() & Qt::ControlModifier) {
			const double z = Scale() * (e->angleDelta().y() > 0 ? 1.15 : 1 / 1.15);
			if (onZoom)
				onZoom(std::clamp(z, 0.05, 4.0));
			e->accept();
			return;
		}
		QWidget::wheelEvent(e);
	}
	void keyPressEvent(QKeyEvent *e) override
	{
		double dx = 0, dy = 0;
		const double step = (e->modifiers() & Qt::ShiftModifier) ? 10.0 : 1.0;
		switch (e->key()) {
		case Qt::Key_Left: dx = -step; break;
		case Qt::Key_Right: dx = step; break;
		case Qt::Key_Up: dy = -step; break;
		case Qt::Key_Down: dy = step; break;
		default: QWidget::keyPressEvent(e); return;
		}
		if (st_->sel.empty())
			return;
		st_->Snapshot("arrows");
		for (const std::string &id : st_->sel) {
			const int i = st_->Index(id);
			if (i >= 0 && !st_->Locked(i))
				st_->MoveBy(i, dx, dy);
		}
		st_->Changed(DesignState::Values);
	}
	void leaveEvent(QEvent *) override
	{
		hover_ = -1;
		update();
	}

private:
	enum class Mode { None, Move, Resize, Rotate, Band };
	struct Start {
		std::string id;
		std::array<double, td::kProps> v{};
	};
	void Begin()
	{
		starts_.clear();
		for (const std::string &id : st_->sel) {
			const int i = st_->Index(id);
			if (i >= 0 && !st_->Locked(i))
				starts_.push_back({id, st_->Vals(i)});
		}
	}
	/* parent (document units) -> widget px of a layer */
	td::Affine ParentToWidget(int i) const { return DocToWidget() * st_->ParentMatrix(i); }

	void DoMove(bool lock)
	{
		double dx = lastPos_.x() - pressPos_.x(), dy = lastPos_.y() - pressPos_.y();
		if (lock) {
			if (std::fabs(dx) >= std::fabs(dy))
				dy = 0;
			else
				dx = 0;
		}
		guideX_.clear();
		guideY_.clear();
		/* snapping of the main layer's edges / centre to the canvas, the safe areas and the other layers */
		if (!starts_.empty()) {
			const int i = st_->Index(starts_.front().id);
			if (i >= 0) {
				const td::Affine dw = DocToWidget();
				const td::Affine pm = ParentToWidget(i);
				const td::Affine m0 = pm * td::LocalMatrix(starts_.front().v);
				const double W = starts_.front().v[(int)td::Prop::W], H = starts_.front().v[(int)td::Prop::H];
				double xs[4], ys[4];
				m0.Map(0, 0, xs[0], ys[0]);
				m0.Map(W, 0, xs[1], ys[1]);
				m0.Map(W, H, xs[2], ys[2]);
				m0.Map(0, H, xs[3], ys[3]);
				const double l = *std::min_element(xs, xs + 4) + dx, r = *std::max_element(xs, xs + 4) + dx;
				const double t = *std::min_element(ys, ys + 4) + dy, b = *std::max_element(ys, ys + 4) + dy;
				std::vector<double> gx, gy;
				const QRectF cr = CanvasRect();
				for (double f : {0.0, 0.05, 0.10, 0.5, 0.90, 0.95, 1.0}) {
					gx.push_back(cr.x() + cr.width() * f);
					gy.push_back(cr.y() + cr.height() * f);
				}
				for (size_t k = 0; k < st_->doc.layers.size(); k++) {
					if (st_->IsSel(st_->doc.layers[k].id) || st_->Hidden((int)k) || st_->doc.layers[k].type == td::LayerType::Group)
						continue;
					const QRectF bb = st_->Bounds((int)k);
					double x0, y0, x1, y1;
					dw.Map(bb.left(), bb.top(), x0, y0);
					dw.Map(bb.right(), bb.bottom(), x1, y1);
					gx.insert(gx.end(), {x0, (x0 + x1) / 2, x1});
					gy.insert(gy.end(), {y0, (y0 + y1) / 2, y1});
				}
				auto snap = [](double a, double c, double z, const std::vector<double> &lines, double &best, double &guide) {
					best = 7.0;
					double shift = 0.0;
					guide = -1;
					for (double ln : lines)
						for (double e : {a, c, z})
							if (std::fabs(ln - e) < best) {
								best = std::fabs(ln - e);
								shift = ln - e;
								guide = ln;
							}
					return shift;
				};
				double best, guide;
				if (!lock || dx != 0) {
					const double s = snap(l, (l + r) / 2, r, gx, best, guide);
					if (guide >= 0) {
						dx += s;
						guideX_.push_back(guide);
					}
				}
				if (!lock || dy != 0) {
					const double s = snap(t, (t + b) / 2, b, gy, best, guide);
					if (guide >= 0) {
						dy += s;
						guideY_.push_back(guide);
					}
				}
			}
		}
		for (const Start &s : starts_) {
			const int i = st_->Index(s.id);
			if (i < 0)
				continue;
			const td::Affine inv = ParentToWidget(i).Inverse();
			const double px = inv.a * dx + inv.c * dy, py = inv.b * dx + inv.d * dy;
			td::Layer &l = st_->doc.layers[i];
			td::EditValue(st_->doc, l, td::Prop::X, st_->time, std::round((s.v[(int)td::Prop::X] + px) * 10) / 10);
			td::EditValue(st_->doc, l, td::Prop::Y, st_->time, std::round((s.v[(int)td::Prop::Y] + py) * 10) / 10);
		}
		st_->Changed(DesignState::Values);
	}

	void DoResize(bool keepAspect)
	{
		if (starts_.empty())
			return;
		const Start &s = starts_.front();
		const int i = st_->Index(s.id);
		if (i < 0)
			return;
		const td::Affine pm = ParentToWidget(i);
		const td::Affine m0 = pm * td::LocalMatrix(s.v);
		double px, py;
		m0.Inverse().Map(lastPos_.x(), lastPos_.y(), px, py); /* the mouse in the layer's box (as it was) */
		const double W0 = s.v[(int)td::Prop::W], H0 = s.v[(int)td::Prop::H];
		double W = W0, H = H0;
		if (hx_ == 1)
			W = px;
		else if (hx_ == -1)
			W = W0 - px;
		if (hy_ == 1)
			H = py;
		else if (hy_ == -1)
			H = H0 - py;
		W = std::max(1.0, W);
		H = std::max(1.0, H);
		if (keepAspect && W0 > 0 && H0 > 0) {
			double k = hx_ && hy_ ? std::max(W / W0, H / H0) : hx_ ? W / W0 : H / H0;
			W = W0 * k;
			H = H0 * k;
		}
		/* the opposite side (or the anchor's line) stays where it is */
		const double fx = hx_ == 1 ? 0.0 : hx_ == -1 ? 1.0 : s.v[(int)td::Prop::AnchorX] / 100.0;
		const double fy = hy_ == 1 ? 0.0 : hy_ == -1 ? 1.0 : s.v[(int)td::Prop::AnchorY] / 100.0;
		std::array<double, td::kProps> v1 = s.v;
		v1[(int)td::Prop::W] = W;
		v1[(int)td::Prop::H] = H;
		double x0, y0, x1, y1;
		m0.Map(fx * W0, fy * H0, x0, y0);
		(pm * td::LocalMatrix(v1)).Map(fx * W, fy * H, x1, y1);
		const td::Affine inv = pm.Inverse();
		const double ddx = inv.a * (x0 - x1) + inv.c * (y0 - y1), ddy = inv.b * (x0 - x1) + inv.d * (y0 - y1);
		td::Layer &l = st_->doc.layers[i];
		td::EditValue(st_->doc, l, td::Prop::W, st_->time, std::round(W * 10) / 10);
		td::EditValue(st_->doc, l, td::Prop::H, st_->time, std::round(H * 10) / 10);
		td::EditValue(st_->doc, l, td::Prop::X, st_->time, std::round((s.v[(int)td::Prop::X] + ddx) * 10) / 10);
		td::EditValue(st_->doc, l, td::Prop::Y, st_->time, std::round((s.v[(int)td::Prop::Y] + ddy) * 10) / 10);
		st_->Changed(DesignState::Values);
	}

	void DoRotate(bool snap15)
	{
		if (starts_.empty())
			return;
		const Start &s = starts_.front();
		const int i = st_->Index(s.id);
		if (i < 0)
			return;
		double cx, cy;
		ParentToWidget(i).Map(s.v[(int)td::Prop::X], s.v[(int)td::Prop::Y], cx, cy);
		const double a0 = std::atan2(pressPos_.y() - cy, pressPos_.x() - cx), a1 = std::atan2(lastPos_.y() - cy, lastPos_.x() - cx);
		double r = s.v[(int)td::Prop::Rotation] + (a1 - a0) * 180.0 / M_PI;
		if (snap15)
			r = std::round(r / 15.0) * 15.0;
		else
			r = std::round(r * 10) / 10;
		td::EditValue(st_->doc, st_->doc.layers[i], td::Prop::Rotation, st_->time, r);
		st_->Changed(DesignState::Values);
	}

	DesignState *st_;
	Mode mode_ = Mode::None;
	QPointF pressPos_, lastPos_;
	bool moved_ = false, band_ = false;
	int hx_ = 0, hy_ = 0, hover_ = -1;
	std::vector<Start> starts_;
	std::vector<double> guideX_, guideY_;
};

/* ---------------------------------------------------------------------------------------------- */
/* the time line: phases, tracks, key frames                                                       */

class Timeline : public QWidget {
public:
	Timeline(DesignState *st, QWidget *parent) : QWidget(parent), st_(st)
	{
		setObjectName("titleTimeline");
		setMouseTracking(true);
		setFocusPolicy(Qt::StrongFocus);
		setMinimumHeight(150);
	}
	QSize sizeHint() const override { return QSize(900, std::max(150, kRuler + (int)Rows().size() * RowH() + 8)); }
	QSize minimumSizeHint() const override { return QSize(400, 150); }

	struct Row {
		int layer = -1;
		int prop = -1; /* -1: the layer's own row (all its keys) */
	};
	std::vector<Row> Rows() const
	{
		std::vector<Row> out;
		for (int i : td::DrawOrder(st_->doc)) {
			out.push_back({i, -1});
			const td::Layer &l = st_->doc.layers[i];
			std::vector<int> props;
			for (const td::Track &t : l.tracks)
				if (!t.keys.empty())
					props.push_back((int)t.prop);
			std::sort(props.begin(), props.end());
			for (int p : props)
				out.push_back({i, p});
		}
		return out;
	}
	void Refresh()
	{
		updateGeometry();
		setMinimumHeight(std::min(420, std::max(150, kRuler + (int)Rows().size() * RowH() + 8)));
		update();
	}

	/* copy / paste of key frames (Ctrl+C / Ctrl+V), delete */
	void CopyKeys()
	{
		clip_.clear();
		double t0 = 1e9;
		for (const KeyRef &k : selKeys_)
			t0 = std::min(t0, k.t);
		for (const KeyRef &k : selKeys_) {
			const td::Keyframe *kf = Find(k);
			if (kf)
				clip_.push_back({k.layer, k.prop, kf->t - t0, kf->v, kf->ease});
		}
	}
	void PasteKeys()
	{
		if (clip_.empty())
			return;
		st_->Snapshot("paste keys");
		for (const Clip &c : clip_) {
			/* into the selected layers (the same property), else where they came from */
			std::vector<std::string> into = st_->sel.empty() ? std::vector<std::string>{c.layer} : st_->sel;
			for (const std::string &id : into) {
				const int i = st_->Index(id);
				if (i >= 0)
					td::SetKey(st_->doc.layers[i], c.prop, st_->time + c.dt, c.v, c.ease);
			}
		}
		st_->Changed(DesignState::Values);
	}
	void DeleteKeys()
	{
		if (selKeys_.empty())
			return;
		st_->Snapshot("delete keys");
		for (const KeyRef &k : selKeys_) {
			const int i = st_->Index(k.layer);
			if (i >= 0) {
				td::Track *t = st_->doc.layers[i].FindTrack(k.prop);
				if (t) /* the generated keys of the track become own ones: deleting one is a choice */
					for (td::Keyframe &kf : t->keys)
						kf.gen = false;
				td::RemoveKey(st_->doc.layers[i], k.prop, k.t);
			}
		}
		selKeys_.clear();
		st_->Changed(DesignState::Values);
	}
	bool HasSelectedKeys() const { return !selKeys_.empty(); }

protected:
	static constexpr int kRuler = 24;
	int RowH() const { return std::max(18, fontMetrics().height() + 4); }
	int NameW() const { return std::max(170, fontMetrics().horizontalAdvance("M") * 16); }
	double Span() const { return std::max(td::Duration(st_->doc), st_->doc.end) + 0.5; }
	double PxPerSec() const { return std::max(20.0, (width() - NameW() - 16) / Span()) * zoom_; }
	double X(double t) const { return NameW() + 8 + t * PxPerSec() - scroll_; }
	double T(double x) const { return std::max(0.0, (x - NameW() - 8 + scroll_) / PxPerSec()); }
	double SnapT(double t, bool fine) const
	{
		if (fine)
			return t;
		const double fps = std::max(1.0, st_->fps);
		double best = std::round(t * fps) / fps; /* whole frames */
		for (double m : {0.0, st_->doc.inEnd, st_->doc.outStart, st_->doc.end, st_->time})
			if (std::fabs(X(m) - X(t)) < 6.0)
				best = m;
		return best;
	}

	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.fillRect(rect(), QColor("#1f2226"));
		const int nameW = NameW(), rh = RowH();
		const td::Doc &d = st_->doc;
		/* phases on the ruler */
		auto band = [&](double a, double b, const QColor &c, const QString &label) {
			const QRectF r(QPointF(X(a), 0), QPointF(X(b), kRuler));
			g.fillRect(r.intersected(QRectF(nameW, 0, width() - nameW, kRuler)), c);
			g.setPen(QColor("#dfe3e8"));
			if (r.width() > g.fontMetrics().horizontalAdvance(label) + 6)
				g.drawText(r.adjusted(4, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, label);
		};
		band(0, d.inEnd, QColor("#24513a"), TT("In"));
		band(d.inEnd, d.outStart, QColor("#2c3440"), d.loopHold ? TT("Hold (loop)") : TT("Hold"));
		band(d.outStart, d.end, QColor("#5a2a2a"), TT("Out"));
		/* seconds */
		g.setPen(QColor("#8c939b"));
		const double pps = PxPerSec();
		const double step = pps > 160 ? 0.25 : pps > 60 ? 0.5 : pps > 25 ? 1.0 : 2.0;
		for (double t = 0; X(t) < width(); t += step) {
			const double x = X(t);
			if (x < nameW)
				continue;
			g.drawLine(QPointF(x, kRuler - 6), QPointF(x, kRuler));
			if (std::fabs(t - std::round(t)) < 1e-6)
				g.drawText(QPointF(x + 2, kRuler - 8), QString::number((int)std::round(t)) + TT(" s"));
		}
		/* rows */
		const std::vector<Row> rows = Rows();
		int y = kRuler;
		for (size_t r = 0; r < rows.size(); r++, y += rh) {
			const Row &row = rows[r];
			const td::Layer &l = d.layers[row.layer];
			const bool sel = st_->IsSel(l.id);
			g.fillRect(QRect(0, y, width(), rh), row.prop < 0 ? (sel ? QColor("#2d3d52") : QColor("#262a2f")) : QColor("#202328"));
			g.setPen(QColor("#33383e"));
			g.drawLine(0, y + rh - 1, width(), y + rh - 1);
			g.setPen(row.prop < 0 ? QColor("#e6e8eb") : QColor("#aab1b8"));
			const int indent = 6 + td::Depth(d, row.layer) * 12 + (row.prop < 0 ? 0 : 14);
			const QString name = row.prop < 0 ? Q(l.name) : TT(td::PropName((td::Prop)row.prop));
			g.drawText(QRect(indent, y, nameW - indent - 4, rh), Qt::AlignVCenter | Qt::AlignLeft,
				   g.fontMetrics().elidedText(name, Qt::ElideRight, nameW - indent - 4));
			g.save();
			g.setClipRect(QRect(nameW, y, width() - nameW, rh));
			g.setRenderHint(QPainter::Antialiasing, true);
			auto diamond = [&](double t, bool gen, bool selected, double size) {
				const double x = X(t), cy = y + rh / 2.0;
				QPolygonF p;
				p << QPointF(x, cy - size) << QPointF(x + size, cy) << QPointF(x, cy + size) << QPointF(x - size, cy);
				g.setPen(QPen(selected ? QColor("#ffd23f") : QColor("#c9d1d9"), 1.2));
				g.setBrush(gen ? QBrush(Qt::NoBrush) : QBrush(selected ? QColor("#ffd23f") : QColor("#9fb4c8")));
				g.drawPolygon(p);
			};
			for (const td::Track &t : l.tracks) {
				if (row.prop >= 0 && (int)t.prop != row.prop)
					continue;
				for (const td::Keyframe &k : t.keys)
					diamond(k.t, k.gen, IsSelKey({l.id, t.prop, k.t}), row.prop < 0 ? 4.0 : 5.5);
			}
			g.restore();
		}
		/* markers and the play head */
		g.setRenderHint(QPainter::Antialiasing, false);
		auto marker = [&](double t, const QColor &c) {
			const double x = X(t);
			if (x < nameW)
				return;
			g.setPen(QPen(c, 2));
			g.drawLine(QPointF(x, 0), QPointF(x, height()));
		};
		marker(d.inEnd, QColor("#3fd17a"));
		marker(d.outStart, QColor("#ff5a5a"));
		marker(d.end, QColor("#9aa0a6"));
		marker(st_->time, QColor("#ffd23f"));
		g.setPen(QColor("#3a4047"));
		g.drawLine(nameW, 0, nameW, height());
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		setFocus();
		const QPointF p = e->position();
		drag_ = Drag::None;
		pressX_ = p.x();
		if (p.x() < NameW()) { /* a layer's name: select it */
			const int r = (int)((p.y() - kRuler) / RowH());
			const std::vector<Row> rows = Rows();
			if (p.y() >= kRuler && r >= 0 && r < (int)rows.size()) {
				st_->Select(st_->doc.layers[rows[r].layer].id, e->modifiers() & Qt::ControlModifier);
				st_->Changed(DesignState::Selection);
				if (e->button() == Qt::RightButton)
					LayerMenu(rows[r].layer, e->globalPosition().toPoint());
			}
			return;
		}
		if (p.y() < kRuler) {
			/* a marker, else the play head */
			const double ms[3] = {st_->doc.inEnd, st_->doc.outStart, st_->doc.end};
			for (int k = 0; k < 3; k++)
				if (std::fabs(X(ms[k]) - p.x()) < 6.0) {
					drag_ = (Drag)((int)Drag::InEnd + k);
					st_->Snapshot("marker");
					return;
				}
			drag_ = Drag::Time;
			SetTime(SnapT(T(p.x()), e->modifiers() & Qt::ShiftModifier));
			return;
		}
		KeyRef hit;
		if (HitKey(p, hit)) {
			if (e->modifiers() & Qt::ControlModifier) {
				if (IsSelKey(hit))
					selKeys_.erase(std::remove_if(selKeys_.begin(), selKeys_.end(), [&](const KeyRef &k) { return Same(k, hit); }), selKeys_.end());
				else
					selKeys_.push_back(hit);
			} else if (!IsSelKey(hit)) {
				selKeys_ = {hit};
			}
			if (e->button() == Qt::RightButton) {
				KeyMenu(e->globalPosition().toPoint());
				return;
			}
			drag_ = Drag::Keys;
			dragStarted_ = false;
			update();
			return;
		}
		if (!(e->modifiers() & Qt::ControlModifier))
			selKeys_.clear();
		drag_ = Drag::Time;
		SetTime(SnapT(T(p.x()), e->modifiers() & Qt::ShiftModifier));
		update();
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		const QPointF p = e->position();
		const bool fine = e->modifiers() & Qt::ShiftModifier;
		switch (drag_) {
		case Drag::Time:
			SetTime(SnapT(T(p.x()), fine));
			break;
		case Drag::InEnd:
		case Drag::OutStart:
		case Drag::End: {
			td::Doc &d = st_->doc;
			const double t = SnapT(T(p.x()), fine);
			if (drag_ == Drag::InEnd)
				d.inEnd = std::clamp(t, 0.0, d.outStart);
			else if (drag_ == Drag::OutStart) {
				const double len = d.end - d.outStart;
				d.outStart = std::max(d.inEnd, t);
				d.end = d.outStart + len;
			} else
				d.end = std::max(d.outStart, t);
			td::RegenerateAll(d);
			st_->Changed(DesignState::Values);
			break;
		}
		case Drag::Keys: {
			if (!dragStarted_) {
				if (std::fabs(p.x() - pressX_) < 3)
					return;
				dragStarted_ = true;
				st_->Snapshot("move keys");
				/* the tracks of the keys moved become the layer's own keys */
				for (const KeyRef &k : selKeys_) {
					const int i = st_->Index(k.layer);
					if (td::Track *t = i >= 0 ? st_->doc.layers[i].FindTrack(k.prop) : nullptr)
						for (td::Keyframe &kf : t->keys)
							kf.gen = false;
				}
				dragOrig_ = selKeys_;
			}
			double dt = T(p.x()) - T(pressX_);
			if (!fine && !dragOrig_.empty())
				dt = SnapT(dragOrig_.front().t + dt, false) - dragOrig_.front().t;
			for (size_t k = 0; k < selKeys_.size() && k < dragOrig_.size(); k++) {
				const int i = st_->Index(selKeys_[k].layer);
				td::Keyframe *kf = i >= 0 ? Find(selKeys_[k]) : nullptr;
				if (!kf)
					continue;
				kf->t = std::max(0.0, dragOrig_[k].t + dt);
				selKeys_[k].t = kf->t;
				td::Track *t = st_->doc.layers[i].FindTrack(selKeys_[k].prop);
				std::stable_sort(t->keys.begin(), t->keys.end(), [](const td::Keyframe &a, const td::Keyframe &b) { return a.t < b.t; });
			}
			st_->Changed(DesignState::Values);
			break;
		}
		case Drag::None: {
			const double ms[3] = {st_->doc.inEnd, st_->doc.outStart, st_->doc.end};
			bool nearMarker = false;
			if (p.y() < kRuler)
				for (double m : ms)
					nearMarker = nearMarker || std::fabs(X(m) - p.x()) < 6.0;
			setCursor(nearMarker ? Qt::SizeHorCursor : Qt::ArrowCursor);
			break;
		}
		}
	}
	void mouseReleaseEvent(QMouseEvent *) override { drag_ = Drag::None; }
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		/* on a property's row: a key there with the value it has now */
		const QPointF p = e->position();
		const int r = (int)((p.y() - kRuler) / RowH());
		const std::vector<Row> rows = Rows();
		if (p.x() < NameW() || p.y() < kRuler || r < 0 || r >= (int)rows.size() || rows[r].prop < 0)
			return;
		td::Layer &l = st_->doc.layers[rows[r].layer];
		const double t = SnapT(T(p.x()), e->modifiers() & Qt::ShiftModifier);
		st_->Snapshot("add key");
		td::SetKey(l, (td::Prop)rows[r].prop, t, td::Value(l, (td::Prop)rows[r].prop, t));
		st_->Changed(DesignState::Values);
	}
	void wheelEvent(QWheelEvent *e) override
	{
		if (e->modifiers() & Qt::ControlModifier) {
			zoom_ = std::clamp(zoom_ * (e->angleDelta().y() > 0 ? 1.2 : 1 / 1.2), 0.25, 20.0);
		} else if (e->modifiers() & Qt::ShiftModifier || e->angleDelta().x() != 0) {
			scroll_ = std::max(0.0, scroll_ - (e->angleDelta().x() ? e->angleDelta().x() : e->angleDelta().y()) / 2.0);
		} else {
			QWidget::wheelEvent(e);
			return;
		}
		e->accept();
		update();
	}
	void keyPressEvent(QKeyEvent *e) override
	{
		if (e->matches(QKeySequence::Copy))
			CopyKeys();
		else if (e->matches(QKeySequence::Paste))
			PasteKeys();
		else if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace)
			DeleteKeys();
		else if (e->key() == Qt::Key_Left || e->key() == Qt::Key_Right) /* a frame back / forward */
			SetTime(std::max(0.0, st_->time + (e->key() == Qt::Key_Left ? -1.0 : 1.0) / std::max(1.0, st_->fps)));
		else
			QWidget::keyPressEvent(e);
	}

private:
	enum class Drag { None, Time, InEnd, OutStart, End, Keys };
	struct KeyRef {
		std::string layer;
		td::Prop prop = td::Prop::X;
		double t = 0;
	};
	struct Clip {
		std::string layer;
		td::Prop prop;
		double dt, v;
		td::Ease ease;
	};
	static bool Same(const KeyRef &a, const KeyRef &b) { return a.layer == b.layer && a.prop == b.prop && std::fabs(a.t - b.t) < 1e-4; }
	bool IsSelKey(const KeyRef &k) const
	{
		return std::any_of(selKeys_.begin(), selKeys_.end(), [&](const KeyRef &s) { return Same(s, k); });
	}
	td::Keyframe *Find(const KeyRef &k)
	{
		const int i = st_->Index(k.layer);
		td::Track *t = i >= 0 ? st_->doc.layers[i].FindTrack(k.prop) : nullptr;
		if (!t)
			return nullptr;
		for (td::Keyframe &kf : t->keys)
			if (std::fabs(kf.t - k.t) < 1e-4)
				return &kf;
		return nullptr;
	}
	bool HitKey(const QPointF &p, KeyRef &out) const
	{
		const int r = (int)((p.y() - kRuler) / RowH());
		const std::vector<Row> rows = Rows();
		if (r < 0 || r >= (int)rows.size())
			return false;
		const td::Layer &l = st_->doc.layers[rows[r].layer];
		double best = 7.0;
		bool found = false;
		for (const td::Track &t : l.tracks) {
			if (rows[r].prop >= 0 && (int)t.prop != rows[r].prop)
				continue;
			for (const td::Keyframe &k : t.keys)
				if (std::fabs(X(k.t) - p.x()) < best) {
					best = std::fabs(X(k.t) - p.x());
					out = {l.id, t.prop, k.t};
					found = true;
				}
		}
		return found;
	}
	void SetTime(double t)
	{
		st_->time = t;
		st_->Changed(DesignState::Time);
	}
	void KeyMenu(const QPoint &at)
	{
		QMenu m(this);
		QMenu *curve = m.addMenu(TT("Curve to the next key"));
		for (int e = 0; e < td::kEases; e++) {
			QAction *a = curve->addAction(TT(td::EaseName((td::Ease)e)));
			connect(a, &QAction::triggered, this, [this, e]() {
				st_->Snapshot("ease");
				for (const KeyRef &k : selKeys_) {
					const int i = st_->Index(k.layer);
					if (td::Track *t = i >= 0 ? st_->doc.layers[i].FindTrack(k.prop) : nullptr)
						for (td::Keyframe &kf : t->keys)
							kf.gen = false;
					if (td::Keyframe *kf = Find(k))
						kf->ease = (td::Ease)e;
				}
				st_->Changed(DesignState::Values);
			});
		}
		m.addAction(TT("Copy keys") + "\tCtrl+C", this, [this]() { CopyKeys(); });
		m.addAction(TT("Paste at the play head") + "\tCtrl+V", this, [this]() { PasteKeys(); })->setEnabled(!clip_.empty());
		m.addAction(TT("Delete keys") + "\tDel", this, [this]() { DeleteKeys(); });
		m.exec(at);
	}
	void LayerMenu(int layer, const QPoint &at)
	{
		QMenu m(this);
		QMenu *add = m.addMenu(TT("Add a key at the play head"));
		for (int p = 0; p < td::kProps; p++) {
			QAction *a = add->addAction(TT(td::PropName((td::Prop)p)));
			connect(a, &QAction::triggered, this, [this, layer, p]() {
				if (layer < 0 || layer >= (int)st_->doc.layers.size())
					return;
				st_->Snapshot("add key");
				td::Layer &l = st_->doc.layers[layer];
				td::SetKey(l, (td::Prop)p, st_->time, td::Value(l, (td::Prop)p, st_->time));
				st_->Changed(DesignState::Values);
			});
		}
		m.addAction(TT("Paste at the play head") + "\tCtrl+V", this, [this]() { PasteKeys(); })->setEnabled(!clip_.empty());
		m.exec(at);
	}

	DesignState *st_;
	Drag drag_ = Drag::None;
	double pressX_ = 0, zoom_ = 1.0, scroll_ = 0.0;
	bool dragStarted_ = false;
	std::vector<KeyRef> selKeys_, dragOrig_;
	static inline std::vector<Clip> clip_;
};

/* ---------------------------------------------------------------------------------------------- */
/* the designer window                                                                              */

class TitleEditor : public QDialog {
public:
	TitleEditor(obs_source_t *source, const QString &title, QWidget *parent) : QDialog(parent), source_(source)
	{
		setObjectName("titleDesigner");
		setWindowTitle(TT("Title Designer — %1").arg(title));
		setWindowFlag(Qt::WindowMaximizeButtonHint, true);
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi)) {
			st_.cw = ovi.base_width;
			st_.ch = ovi.base_height;
			if (ovi.fps_den)
				st_.fps = (double)ovi.fps_num / ovi.fps_den;
		}
		backup_ = obs_source_get_settings(source_);
		{
			OBSDataAutoRelease copy = obs_data_create();
			obs_data_apply(copy, backup_);
			settings_ = obs_data_create();
			obs_data_apply(settings_, copy);
		}
		st_.doc = myobs::TitleDocument(source_);
		if (st_.doc.projectSize) {
			st_.doc.w = (int)st_.cw;
			st_.doc.h = (int)st_.ch;
		}
		st_.time = st_.doc.inEnd;
		/* the preview: a private title with the same settings (timer...) and this document */
		{
			OBSDataAutoRelease ps = obs_data_create();
			obs_data_apply(ps, settings_);
			myobs::TitleWriteDocument(ps, st_.doc);
			preview_ = obs_source_create_private(myobs::kTitleSourceId, "title designer preview", ps);
		}
		st_.snapshot = [this](const QString &key) { Snapshot(key); };
		st_.changed = [this](int what) { OnChanged(what); };
		for (const td::Layer &l : st_.doc.layers) /* a text layer selected: its properties show */
			if (td::IsTextLayer(l.type)) {
				st_.sel = {l.id};
				break;
			}
		if (st_.sel.empty() && !st_.doc.layers.empty())
			st_.sel = {st_.doc.layers.front().id};
		Build();
		RebuildLayers();
		RebuildProps();
		PushPreview();
		refresh_.setInterval(40);
		connect(&refresh_, &QTimer::timeout, this, [this]() { Tick(); });
		refresh_.start();
		resize(1560, 940);
	}
	~TitleEditor() override
	{
		refresh_.stop();
		if (preview_) {
			obs_source_release(preview_);
			preview_ = nullptr;
		}
	}
	/* 3 = the timer's settings (as the editor before it): the «Title» tab */
	void ShowTab(int i)
	{
		if (i == 3 && tabs_)
			tabs_->setCurrentIndex(3);
	}

	/* the demo: the window keeps its (private) title; a layer selected, a tab shown */
	void Own(obs_source_t *s) { owned_ = obs_source_get_ref(s); }
	void DemoShow(const std::string &layer, int tab, double time)
	{
		if (st_.Index(layer) >= 0)
			st_.sel = {layer};
		st_.time = time;
		OnChanged(DesignState::Selection | DesignState::Time);
		tabs_->setCurrentIndex(tab);
	}

	void accept() override
	{
		Apply();
		QDialog::accept();
	}
	void reject() override
	{
		if (applied_) /* what the input had before the window */
			obs_source_reset_settings(source_, backup_);
		QDialog::reject();
	}

private:
	/* ---- building the window ---- */
	void Build()
	{
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(8, 8, 8, 8);
		root->setSpacing(6);
		root->addLayout(Toolbar());

		auto *vsplit = new QSplitter(Qt::Vertical, this);
		vsplit->setChildrenCollapsible(false);
		auto *hsplit = new QSplitter(Qt::Horizontal, vsplit);
		hsplit->setChildrenCollapsible(false);
		hsplit->addWidget(LayersPanel());
		canvas_ = new DesignCanvas(&st_, nullptr);
		canvasScroll_ = new QScrollArea(hsplit);
		canvasScroll_->setObjectName("titleCanvasScroll");
		canvasScroll_->setWidget(canvas_);
		canvasScroll_->setWidgetResizable(true);
		canvasScroll_->setAlignment(Qt::AlignCenter);
		canvasScroll_->setMinimumWidth(340);
		canvas_->onZoom = [this](double z) { SetZoom(z); };
		hsplit->addWidget(canvasScroll_);
		tabs_ = new QTabWidget(hsplit);
		tabs_->setObjectName("titleTabs");
		tabs_->setMinimumWidth(520);
		propsScroll_ = Scroller();
		animScroll_ = Scroller();
		tabs_->addTab(propsScroll_, TT("Layer"));
		tabs_->addTab(animScroll_, TT("Animation"));
		tabs_->addTab(DataTab(), TT("Data"));
		tabs_->addTab(Scroll(DocTab()), TT("Title and timer"));
		hsplit->addWidget(tabs_);
		hsplit->setStretchFactor(0, 0);
		hsplit->setStretchFactor(1, 1);
		hsplit->setStretchFactor(2, 0);
		hsplit->setSizes({240, 760, 540});

		auto *tlBox = new QWidget(vsplit);
		auto *tl = new QVBoxLayout(tlBox);
		tl->setContentsMargins(0, 0, 0, 0);
		tl->setSpacing(4);
		tl->addLayout(Transport());
		timeline_ = new Timeline(&st_, tlBox);
		auto *tlScroll = new QScrollArea(tlBox);
		tlScroll->setWidget(timeline_);
		tlScroll->setWidgetResizable(true);
		tlScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		tl->addWidget(tlScroll, 1);
		vsplit->addWidget(hsplit);
		vsplit->addWidget(tlBox);
		vsplit->setStretchFactor(0, 3);
		vsplit->setStretchFactor(1, 1);
		vsplit->setSizes({600, 250});
		root->addWidget(vsplit, 1);

		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
		bb->button(QDialogButtonBox::Apply)->setText(TT("Apply"));
		bb->button(QDialogButtonBox::Apply)->setToolTip(TT("Put the title into the input now (on air it changes at once); the window stays"));
		connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
		connect(bb->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this]() { Apply(); });
		root->addWidget(bb);

		auto key = [this](const QKeySequence &k, std::function<void()> f) {
			auto *sc = new QShortcut(k, this);
			sc->setContext(Qt::WindowShortcut);
			connect(sc, &QShortcut::activated, this, f);
		};
		key(QKeySequence::Undo, [this]() { Undo(); });
		key(QKeySequence::Redo, [this]() { Redo(); });
		key(QKeySequence(Qt::CTRL | Qt::Key_Y), [this]() { Redo(); });
		key(QKeySequence(Qt::CTRL | Qt::Key_D), [this]() { Duplicate(); });
		key(QKeySequence(Qt::Key_Delete), [this]() {
			if (timeline_->hasFocus() && timeline_->HasSelectedKeys())
				timeline_->DeleteKeys();
			else if (canvas_->hasFocus() || layers_->hasFocus())
				DeleteLayers();
		});
		key(QKeySequence(Qt::Key_Space), [this]() {
			if (QApplication::focusWidget() && (qobject_cast<QLineEdit *>(QApplication::focusWidget()) ||
							    qobject_cast<QPlainTextEdit *>(QApplication::focusWidget())))
				return;
			Play(!myobsPlaying_);
		});
	}

	QScrollArea *Scroller()
	{
		auto *sa = new QScrollArea(this);
		sa->setWidgetResizable(true);
		sa->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		return sa;
	}
	QScrollArea *Scroll(QWidget *w)
	{
		QScrollArea *sa = Scroller();
		sa->setWidget(w);
		return sa;
	}
	QPushButton *Button(const QString &text, const QString &tip, QWidget *parent = nullptr)
	{
		auto *b = new QPushButton(text, parent ? parent : this);
		b->setToolTip(tip);
		b->setFocusPolicy(Qt::NoFocus);
		b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
		return b;
	}

	QLayout *Toolbar()
	{
		auto *bar = new QHBoxLayout();
		bar->setSpacing(4);
		auto *tpl = Button(TT("Templates ▾"), TT("Ready titles and your own saved ones; open / save a «.myobstitle» file"));
		connect(tpl, &QPushButton::clicked, this, [this, tpl]() { TemplatesMenu(tpl->mapToGlobal(QPoint(0, tpl->height()))); });
		bar->addWidget(tpl);
		auto *add = Button(TT("+ Layer ▾"), TT("A new layer: text, rectangle, ellipse, line, picture, logo, timer / clock, group"));
		connect(add, &QPushButton::clicked, this, [this, add]() { AddMenu(add->mapToGlobal(QPoint(0, add->height()))); });
		bar->addWidget(add);
		undoBtn_ = Button(TT("Undo"), TT("Undo the last change (Ctrl+Z)"));
		redoBtn_ = Button(TT("Redo"), TT("Redo (Ctrl+Y, Ctrl+Shift+Z)"));
		connect(undoBtn_, &QPushButton::clicked, this, [this]() { Undo(); });
		connect(redoBtn_, &QPushButton::clicked, this, [this]() { Redo(); });
		bar->addWidget(undoBtn_);
		bar->addWidget(redoBtn_);
		bar->addSpacing(10);
		auto *alignLbl = new QLabel(TT("Align:"), this);
		bar->addWidget(alignLbl);
		struct A {
			const char *text, *tip;
			int how;
		};
		const A aligns[] = {
			{"⇤", "Align the left edges (one layer: to the canvas)", 0},
			{"↔", "Align the centres across (one layer: to the canvas)", 1},
			{"⇥", "Align the right edges (one layer: to the canvas)", 2},
			{"⤒", "Align the top edges (one layer: to the canvas)", 3},
			{"↕", "Align the middles (one layer: to the canvas)", 4},
			{"⤓", "Align the bottom edges (one layer: to the canvas)", 5},
			{"|||", "Distribute across: equal gaps between three or more layers", 6},
			{"☰", "Distribute down: equal gaps between three or more layers", 7},
		};
		for (const A &a : aligns) {
			auto *b = Button(QString::fromUtf8(a.text), TT(a.tip));
			b->setMinimumWidth(30);
			const int how = a.how;
			connect(b, &QPushButton::clicked, this, [this, how]() { Align(how); });
			bar->addWidget(b);
		}
		bar->addStretch(1);
		bar->addWidget(new QLabel(TT("Zoom"), this));
		zoomBox_ = new QComboBox(this);
		zoomBox_->addItem(TT("Fit"), 0.0);
		for (int z : {25, 50, 75, 100, 150, 200})
			zoomBox_->addItem(QString("%1 %").arg(z), z / 100.0);
		zoomBox_->setToolTip(TT("The picture's size; Ctrl + wheel on the picture also zooms"));
		connect(zoomBox_, &QComboBox::currentIndexChanged, this, [this]() {
			const double z = zoomBox_->currentData().toDouble();
			if (z >= 0.0)
				SetZoom(z, false);
		});
		bar->addWidget(zoomBox_);
		bar->addWidget(new QLabel(TT("Background"), this));
		bgBox_ = new QComboBox(this);
		bgBox_->addItem(TT("Checkerboard"));
		bgBox_->addItem(TT("Program"));
		bgBox_->setToolTip(TT("What is under the title in the picture"));
		bar->addWidget(bgBox_);
		auto *safe = new QCheckBox(TT("Safe areas"), this);
		safe->setChecked(true);
		safe->setToolTip(TT("Dashed frames: 90 % (action safe) and 80 % (title safe) of the picture, the centre lines"));
		connect(safe, &QCheckBox::toggled, this, [this](bool on) {
			canvas_->safeAreas = on;
			canvas_->update();
		});
		bar->addWidget(safe);
		return bar;
	}

	QWidget *LayersPanel()
	{
		auto *w = new QWidget(this);
		auto *v = new QVBoxLayout(w);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(4);
		auto *lbl = new QLabel(TT("Layers (top = in front)"), w);
		lbl->setWordWrap(true);
		v->addWidget(lbl);
		layers_ = new QTreeWidget(w);
		layers_->setObjectName("titleLayers");
		layers_->setColumnCount(3);
		layers_->setHeaderLabels({TT("Layer"), TT("Shown"), TT("Lock")});
		layers_->header()->setStretchLastSection(false);
		layers_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
		layers_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
		layers_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
		layers_->setSelectionMode(QAbstractItemView::ExtendedSelection);
		layers_->setMinimumWidth(200);
		layers_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
		v->addWidget(layers_, 1);
		auto *grid = new QGridLayout();
		grid->setSpacing(4);
		auto *up = Button(TT("Up"), TT("Move the layer up (in front of the one above)"), w);
		auto *down = Button(TT("Down"), TT("Move the layer down (behind)"), w);
		auto *dup = Button(TT("Duplicate"), TT("A copy of the selected layers (Ctrl+D)"), w);
		auto *del = Button(TT("Delete"), TT("Delete the selected layers (Del)"), w);
		auto *grp = Button(TT("Group"), TT("Put the selected layers into a new group (moved, faded and cropped together)"), w);
		auto *ungrp = Button(TT("Ungroup"), TT("Take the layers out of the selected group"), w);
		grid->addWidget(up, 0, 0);
		grid->addWidget(down, 0, 1);
		grid->addWidget(dup, 1, 0);
		grid->addWidget(del, 1, 1);
		grid->addWidget(grp, 2, 0);
		grid->addWidget(ungrp, 2, 1);
		v->addLayout(grid);
		connect(up, &QPushButton::clicked, this, [this]() { MoveLayers(+1); });
		connect(down, &QPushButton::clicked, this, [this]() { MoveLayers(-1); });
		connect(dup, &QPushButton::clicked, this, [this]() { Duplicate(); });
		connect(del, &QPushButton::clicked, this, [this]() { DeleteLayers(); });
		connect(grp, &QPushButton::clicked, this, [this]() { GroupLayers(); });
		connect(ungrp, &QPushButton::clicked, this, [this]() { Ungroup(); });
		connect(layers_, &QTreeWidget::itemSelectionChanged, this, [this]() {
			if (syncing_)
				return;
			std::vector<std::string> sel;
			for (QTreeWidgetItem *it : layers_->selectedItems())
				sel.push_back(S(it->data(0, Qt::UserRole).toString()));
			/* the main one first: the current item */
			if (QTreeWidgetItem *cur = layers_->currentItem()) {
				const std::string id = S(cur->data(0, Qt::UserRole).toString());
				auto it = std::find(sel.begin(), sel.end(), id);
				if (it != sel.end()) {
					sel.erase(it);
					sel.insert(sel.begin(), id);
				}
			}
			st_.sel = sel;
			OnChanged(DesignState::Selection | 0x100);
		});
		connect(layers_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *it, int col) {
			if (syncing_)
				return;
			const int i = st_.Index(S(it->data(0, Qt::UserRole).toString()));
			if (i < 0)
				return;
			td::Layer &l = st_.doc.layers[i];
			Snapshot("layer list");
			if (col == 0)
				l.name = S(it->text(0));
			else if (col == 1)
				l.visible = it->checkState(1) == Qt::Checked;
			else if (col == 2)
				l.locked = it->checkState(2) == Qt::Checked;
			const int what = DesignState::Values | (col == 0 ? DesignState::Structure : 0);
			QTimer::singleShot(0, this, [this, what]() { OnChanged(what); }); /* not while the list is in its signal */
		});
		return w;
	}

	QVBoxLayout *Transport()
	{
		auto *h = new QHBoxLayout();
		h->setSpacing(4);
		playIn_ = Button(TT("▶ Play In"), TT("Plays the title as on air: In, then Hold (Space)"));
		auto *out = Button(TT("Play Out ▶"), TT("Plays the Out from the Hold, as when the title leaves the air"));
		auto *stop = Button(TT("■ Stop"), TT("Stops; the picture shows the play head's time again"));
		connect(playIn_, &QPushButton::clicked, this, [this]() { Play(true); });
		connect(out, &QPushButton::clicked, this, [this]() {
			if (!myobsPlaying_)
				Play(true);
			myobs::TitleShow(preview_, false);
		});
		connect(stop, &QPushButton::clicked, this, [this]() { Play(false); });
		h->addWidget(playIn_);
		h->addWidget(out);
		h->addWidget(stop);
		auto toMarker = [this, h](const QString &text, const QString &tip, std::function<double()> t) {
			auto *b = Button(text, tip);
			connect(b, &QPushButton::clicked, this, [this, t]() {
				Play(false);
				st_.time = t();
				OnChanged(DesignState::Time);
			});
			h->addWidget(b);
		};
		toMarker(TT("|◀ Start"), TT("The play head to 0"), []() { return 0.0; });
		toMarker(TT("In end"), TT("The play head to the end of the In (the title as it stands)"), [this]() { return st_.doc.inEnd; });
		toMarker(TT("Out start"), TT("The play head to the start of the Out"), [this]() { return st_.doc.outStart; });
		timeLabel_ = new QLabel(this);
		timeLabel_->setMinimumWidth(timeLabel_->fontMetrics().horizontalAdvance("00:00.000  ·  000") + 12);
		h->addSpacing(10);
		h->addWidget(timeLabel_);
		h->addStretch(1);
		auto *v = new QVBoxLayout();
		v->setSpacing(2);
		v->addLayout(h);
		/* the help of the time line: its tool tip (a wrapped line under the splitter could be squeezed) */
		timeHelp_ = TT("Diamonds — key frames (hollow: made by «Animation»). Drag them; Ctrl+C / Ctrl+V; double click on a row — a key; right click — curve. The green / red lines end the In / start the Out.");
		timeLabel_->setToolTip(timeHelp_);
		return v;
	}

	/* ---- the layer's properties ---- */
	struct Ctl {
		std::function<void()> sync;
	};
	std::vector<std::function<void()>> sync_;

	knobui::Knob *PropKnob(QFormLayout *f, QWidget *w, td::Prop p, const QString &label, double lo, double hi, int dec = 1,
			       knobui::Look look = knobui::Look::Slider)
	{
		const td::PropRange r = td::PropLimits(p);
		knobui::Spec sp;
		sp.lo = lo;
		sp.hi = hi;
		sp.def = std::clamp(r.def, lo, hi);
		sp.dec = dec;
		sp.unit = TT(r.unit);
		auto *row = new QWidget(w);
		auto *h = new QHBoxLayout(row);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(4);
		auto *k = new knobui::Knob(QString(), sp, row, look);
		k->FaceWidget()->setMinimumWidth(look == knobui::Look::Slider ? 90 : k->FaceWidget()->minimumWidth());
		h->addWidget(k, 1);
		/* the key at the play head: set / take away (◆ lit = a key here) */
		auto *key = new QPushButton(QString::fromUtf8("◆"), row);
		key->setObjectName("titleKeyBtn");
		key->setCheckable(true);
		key->setFocusPolicy(Qt::NoFocus);
		key->setFixedWidth(key->fontMetrics().horizontalAdvance(QString::fromUtf8("◆")) + 16);
		key->setToolTip(TT("A key frame of this property at the play head: set (lit) / take away"));
		h->addWidget(key);
		f->addRow(RowLabel(label, w), row);
		k->onChanged = [this, p](double v) {
			Snapshot(QString("prop %1").arg((int)p));
			for (const std::string &id : st_.sel) {
				const int i = st_.Index(id);
				if (i >= 0)
					td::EditValue(st_.doc, st_.doc.layers[i], p, st_.time, v);
			}
			OnChanged(DesignState::Values | 0x200);
		};
		connect(key, &QPushButton::clicked, this, [this, p, key]() {
			td::Layer *l = st_.Sel();
			if (!l)
				return;
			Snapshot("key");
			const double v = td::Value(*l, p, st_.time);
			for (const std::string &id : st_.sel) {
				const int i = st_.Index(id);
				if (i < 0)
					continue;
				td::Layer &x = st_.doc.layers[i];
				if (key->isChecked())
					td::SetKey(x, p, st_.time, td::Value(x, p, st_.time));
				else
					td::RemoveKey(x, p, st_.time);
			}
			(void)v;
			OnChanged(DesignState::Values);
		});
		sync_.push_back([this, k, key, p]() {
			const td::Layer *l = st_.Sel();
			if (!l)
				return;
			const int i = st_.Index(l->id);
			const double v = p == td::Prop::W && i >= 0 && !l->fitIds.empty() ? st_.Vals(i)[(int)p] : td::Value(*l, p, st_.time);
			if (!k->NumberField()->hasFocus())
				k->SetValue(v);
			bool here = false;
			if (const td::Track *t = l->FindTrack(p))
				for (const td::Keyframe &kf : t->keys)
					here = here || (std::fabs(kf.t - st_.time) < 0.001 && !kf.gen);
			QSignalBlocker b(key);
			key->setChecked(here);
		});
		return k;
	}

	QWidget *Section(QVBoxLayout *v, QWidget *parent, const QString &title, QFormLayout *&f)
	{
		auto *box = new QGroupBox(title, parent);
		f = new QFormLayout(box);
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		v->addWidget(box);
		return box;
	}

	/* an edit of the selected layers (not animated: style) */
	void Style(const QString &key, const std::function<void(td::Layer &)> &f, int what = DesignState::Values)
	{
		Snapshot(key);
		for (const std::string &id : st_.sel) {
			const int i = st_.Index(id);
			if (i >= 0) {
				f(st_.doc.layers[i]);
				td::Regenerate(st_.doc, st_.doc.layers[i]);
			}
		}
		OnChanged(what | 0x200);
	}

	gradui::ColorField *ColorRow(QFormLayout *f, QWidget *w, const QString &label, std::function<uint32_t(const td::Layer &)> get,
				     std::function<void(td::Layer &, uint32_t)> set)
	{
		td::Layer *l = st_.Sel();
		auto *c = new gradui::ColorField(Abgr(l ? get(*l) : 0xFFFFFFFF), w);
		f->addRow(RowLabel(label, w), c);
		c->onChanged = [this, set, label](const QColor &q) { Style("colour " + label, [&](td::Layer &x) { set(x, ToAbgrU(q)); }); };
		return c;
	}

	knobui::Knob *NumRow(QFormLayout *f, QWidget *w, const QString &label, double lo, double hi, double def, int dec, const QString &unit,
			     std::function<double(const td::Layer &)> get, std::function<void(td::Layer &, double)> set,
			     knobui::Look look = knobui::Look::Slider)
	{
		knobui::Spec sp;
		sp.lo = lo;
		sp.hi = hi;
		sp.def = def;
		sp.dec = dec;
		sp.unit = unit;
		auto *k = new knobui::Knob(QString(), sp, w, look);
		if (look == knobui::Look::Slider)
			k->FaceWidget()->setMinimumWidth(90);
		if (td::Layer *l = st_.Sel())
			k->SetValue(get(*l));
		f->addRow(RowLabel(label, w), k);
		k->onChanged = [this, set, label](double v) { Style("num " + label, [&](td::Layer &x) { set(x, v); }); };
		return k;
	}

	QCheckBox *Check(QFormLayout *f, QWidget *w, const QString &text, bool on, std::function<void(td::Layer &, bool)> set,
			 int what = DesignState::Values)
	{
		auto *c = new QCheckBox(text, w);
		c->setChecked(on);
		f->addRow("", c);
		connect(c, &QCheckBox::toggled, this, [this, set, text, what](bool v) { Style("check " + text, [&](td::Layer &x) { set(x, v); }, what); });
		return c;
	}

	void RebuildProps()
	{
		sync_.clear();
		auto *w = new QWidget();
		auto *v = new QVBoxLayout(w);
		v->setContentsMargins(6, 6, 6, 6);
		v->setSpacing(8);
		td::Layer *l = st_.Sel();
		if (!l) {
			auto *hint = new QLabel(TT("Select a layer on the picture or in the list. «+ Layer» adds one."), w);
			hint->setWordWrap(true);
			v->addWidget(hint);
			v->addStretch(1);
			propsScroll_->setWidget(w);
			RebuildAnim();
			return;
		}
		if (st_.sel.size() > 1) {
			auto *hint = new QLabel(TT("%1 layers selected: the values below change all of them; «Align» lines them up.").arg(st_.sel.size()), w);
			hint->setWordWrap(true);
			v->addWidget(hint);
		}
		const td::LayerType type = l->type;
		QFormLayout *f = nullptr;
		Section(v, w, TT(td::LayerTypeName(type)), f);
		auto *name = new QLineEdit(Q(l->name), w);
		f->addRow(RowLabel(TT("Name"), w), name);
		connect(name, &QLineEdit::editingFinished, this, [this, name]() {
			td::Layer *x = st_.Sel();
			if (!x || Q(x->name) == name->text())
				return;
			Snapshot("name");
			x->name = S(name->text());
			OnChanged(DesignState::Structure);
		});

		/* text */
		if (td::IsTextLayer(type)) {
			auto *text = new QPlainTextEdit(Q(l->text), w);
			text->setFixedHeight(text->fontMetrics().lineSpacing() * 3 + 14);
			text->setToolTip(TT("The text; a new line — Enter. {timer} — the input's timer, {clock} — the time of day"));
			f->addRow(RowLabel(TT("Text"), w), text);
			connect(text, &QPlainTextEdit::textChanged, this, [this, text]() {
				Style("text", [&](td::Layer &x) { x.text = S(text->toPlainText()); });
			});
			auto *tokens = new QHBoxLayout();
			auto *it = Button(TT("+ {timer}"), TT("Insert the timer (its settings: «Title and timer» tab)"), w);
			auto *ic = Button(TT("+ {clock}"), TT("Insert the time of day"), w);
			connect(it, &QPushButton::clicked, this, [text]() { text->insertPlainText("{timer}"); });
			connect(ic, &QPushButton::clicked, this, [text]() { text->insertPlainText("{clock}"); });
			tokens->addWidget(it);
			tokens->addWidget(ic);
			tokens->addStretch(1);
			f->addRow("", tokens);
			auto *field = new QLineEdit(Q(l->field), w);
			field->setPlaceholderText(TT("not a field"));
			field->setToolTip(TT("A data field: its name («Name», «Position»). The text then changes without the designer: the tile's «Text» button, command title/set, the data rows."));
			f->addRow(RowLabel(TT("Data field"), w), field);
			connect(field, &QLineEdit::editingFinished, this, [this, field]() {
				td::Layer *x = st_.Sel();
				if (!x || Q(x->field) == field->text().trimmed())
					return;
				Style("field", [&](td::Layer &y) { y.field = S(field->text().trimmed()); }, DesignState::Values | DesignState::Structure);
			});
			auto *font = new QFontComboBox(w);
			font->setCurrentFont(QFont(Q(l->font)));
			f->addRow(RowLabel(TT("Font"), w), font);
			connect(font, &QFontComboBox::currentFontChanged, this, [this](const QFont &fnt) {
				Style("font", [&](td::Layer &x) { x.font = S(fnt.family()); });
			});
			NumRow(f, w, TT("Size"), 6, 600, 54, 0, TT(" px"), [](const td::Layer &x) { return x.size; }, [](td::Layer &x, double v) { x.size = v; });
			auto *styleRow = new QHBoxLayout();
			auto *bold = new QCheckBox(TT("Bold"), w);
			bold->setChecked(l->bold);
			auto *italic = new QCheckBox(TT("Italic"), w);
			italic->setChecked(l->italic);
			auto *caps = new QCheckBox(TT("CAPITALS"), w);
			caps->setChecked(l->caps);
			styleRow->addWidget(bold);
			styleRow->addWidget(italic);
			styleRow->addWidget(caps);
			styleRow->addStretch(1);
			f->addRow("", styleRow);
			connect(bold, &QCheckBox::toggled, this, [this](bool on) { Style("bold", [&](td::Layer &x) { x.bold = on; }); });
			connect(italic, &QCheckBox::toggled, this, [this](bool on) { Style("italic", [&](td::Layer &x) { x.italic = on; }); });
			connect(caps, &QCheckBox::toggled, this, [this](bool on) { Style("caps", [&](td::Layer &x) { x.caps = on; }); });
			ColorRow(f, w, TT("Colour"), [](const td::Layer &x) { return x.fill; }, [](td::Layer &x, uint32_t c) { x.fill = c; });
			NumRow(f, w, TT("Letter spacing"), -20, 100, 0, 1, TT(" px"), [](const td::Layer &x) { return x.letter; },
			       [](td::Layer &x, double v) { x.letter = v; });
			NumRow(f, w, TT("Line spacing"), 0.5, 3.0, 1.0, 2, TT(" ×"), [](const td::Layer &x) { return x.line; },
			       [](td::Layer &x, double v) { x.line = v; });
			auto *align = new QComboBox(w);
			align->addItems({TT("left"), TT("centre"), TT("right")});
			align->setCurrentIndex(l->align);
			f->addRow(RowLabel(TT("Alignment"), w), align);
			connect(align, &QComboBox::currentIndexChanged, this, [this](int i) { Style("align", [&](td::Layer &x) { x.align = i; }); });
			auto *valign = new QComboBox(w);
			valign->addItems({TT("top"), TT("middle"), TT("bottom")});
			valign->setCurrentIndex(l->valign);
			f->addRow(RowLabel(TT("Vertical"), w), valign);
			connect(valign, &QComboBox::currentIndexChanged, this, [this](int i) { Style("valign", [&](td::Layer &x) { x.valign = i; }); });
			Check(f, w, TT("Smaller until it fits the box"), l->shrink, [](td::Layer &x, bool v) { x.shrink = v; });
			Check(f, w, TT("Word wrap"), l->wrap, [](td::Layer &x, bool v) { x.wrap = v; });
		}

		/* shape */
		if (td::IsShapeLayer(type)) {
			ColorRow(f, w, type == td::LayerType::Line ? TT("Colour") : TT("Fill"), [](const td::Layer &x) { return x.fill; },
				 [](td::Layer &x, uint32_t c) { x.fill = c; });
			if (type != td::LayerType::Line) {
				auto *gOn = new QCheckBox(TT("Gradient fill"), w);
				gOn->setChecked(l->grad.on);
				f->addRow("", gOn);
				auto *ge = new gradui::GradientEditor(w);
				myobs::Gradient g;
				g.type = (myobs::GradientType)l->grad.type;
				g.angle = (float)l->grad.angle;
				g.cx = (float)l->grad.cx;
				g.cy = (float)l->grad.cy;
				g.scale = (float)l->grad.scale;
				for (const auto &s : l->grad.stops)
					g.stops.push_back({(float)s.first, s.second});
				if (g.stops.size() < 2)
					g.stops = {{0.0f, l->fill}, {1.0f, 0xFF402020}};
				ge->SetGradient(g);
				const auto v = st_.Vals(st_.Index(l->id));
				ge->SetBoxAspect((float)(v[(int)td::Prop::W] / std::max(1.0, v[(int)td::Prop::H])));
				ge->setVisible(l->grad.on);
				f->addRow(ge);
				auto put = [this](const myobs::Gradient &gg, bool on) {
					Style("gradient", [&](td::Layer &x) {
						x.grad.on = on;
						x.grad.type = (int)gg.type;
						x.grad.angle = gg.angle;
						x.grad.cx = gg.cx;
						x.grad.cy = gg.cy;
						x.grad.scale = gg.scale;
						x.grad.stops.clear();
						for (const auto &s : gg.stops)
							x.grad.stops.push_back({s.pos, s.color});
					});
				};
				ge->onChanged = [put, gOn](const myobs::Gradient &gg) { put(gg, gOn->isChecked()); };
				connect(gOn, &QCheckBox::toggled, this, [this, ge, put](bool on) {
					ge->setVisible(on);
					put(ge->Gradient(), on);
					QTimer::singleShot(0, this, [this]() { dialogfit::Fit(this, true); });
				});
				ColorRow(f, w, TT("Stroke"), [](const td::Layer &x) { return x.stroke; }, [](td::Layer &x, uint32_t c) { x.stroke = c; });
				NumRow(f, w, TT("Stroke width"), 0, 100, 0, 1, TT(" px"), [](const td::Layer &x) { return x.strokeW; },
				       [](td::Layer &x, double v) { x.strokeW = v; });
			}
			if (type == td::LayerType::Rect)
				NumRow(f, w, TT("Rounded corners"), 0, 500, 0, 0, TT(" px"), [](const td::Layer &x) { return x.radius; },
				       [](td::Layer &x, double v) { x.radius = v; });
		}

		/* picture / logo */
		if (type == td::LayerType::Image || type == td::LayerType::Logo) {
			auto *pick = Button(TT("Choose a picture…"), TT("PNG, JPG, BMP, GIF, WebP: it is kept inside the title (and the template file)"), w);
			const td::Asset *a = st_.doc.FindAsset(l->asset);
			auto *file = new QLabel(a ? Q(a->name) : TT("no picture"), w);
			file->setWordWrap(true);
			f->addRow(RowLabel(TT("Picture"), w), pick);
			f->addRow("", file);
			connect(pick, &QPushButton::clicked, this, [this]() { ChoosePicture(); });
			auto *fit = new QComboBox(w);
			fit->addItems({TT("stretch to the box"), TT("fit inside the box"), TT("fill the box (crop)")});
			fit->setCurrentIndex(l->fit);
			f->addRow(RowLabel(TT("Picture in the box"), w), fit);
			connect(fit, &QComboBox::currentIndexChanged, this, [this](int i) { Style("fit", [&](td::Layer &x) { x.fit = i; }); });
		}

		/* place and look (animatable) */
		QFormLayout *pf = nullptr;
		Section(v, w, TT("Position and size"), pf);
		const double dw = st_.doc.w, dh = st_.doc.h;
		PropKnob(pf, w, td::Prop::X, TT("Position X"), -dw, 2 * dw);
		PropKnob(pf, w, td::Prop::Y, TT("Position Y"), -dh, 2 * dh);
		PropKnob(pf, w, td::Prop::W, TT("Width"), 0, 3 * dw);
		PropKnob(pf, w, td::Prop::H, TT("Height"), 0, 3 * dh);
		PropKnob(pf, w, td::Prop::Rotation, TT("Rotation"), -360, 360, 1, knobui::Look::Dial);
		PropKnob(pf, w, td::Prop::AnchorX, TT("Anchor X"), -100, 200);
		PropKnob(pf, w, td::Prop::AnchorY, TT("Anchor Y"), -100, 200);
		auto *anchors = new QGridLayout();
		anchors->setSpacing(2);
		for (int ay = 0; ay < 3; ay++)
			for (int ax = 0; ax < 3; ax++) {
				auto *b = new QPushButton(w);
				b->setFixedSize(22, 18);
				b->setFocusPolicy(Qt::NoFocus);
				b->setToolTip(TT("The anchor point here (the layer stays where it is)"));
				anchors->addWidget(b, ay, ax);
				connect(b, &QPushButton::clicked, this, [this, ax, ay]() { SetAnchor(ax * 50.0, ay * 50.0); });
			}
		auto *anchorBox = new QWidget(w);
		auto *ah = new QHBoxLayout(anchorBox);
		ah->setContentsMargins(0, 0, 0, 0);
		ah->addLayout(anchors);
		ah->addStretch(1);
		pf->addRow(RowLabel(TT("Anchor"), w), anchorBox);
		PropKnob(pf, w, td::Prop::ScaleX, TT("Scale X"), 0, 400);
		PropKnob(pf, w, td::Prop::ScaleY, TT("Scale Y"), 0, 400);
		PropKnob(pf, w, td::Prop::Opacity, TT("Opacity"), 0, 100);
		QFormLayout *cf = nullptr;
		Section(v, w, TT("Crop, blur, typewriter"), cf);
		PropKnob(cf, w, td::Prop::CropL, TT("Crop left"), 0, 100);
		PropKnob(cf, w, td::Prop::CropT, TT("Crop top"), 0, 100);
		PropKnob(cf, w, td::Prop::CropR, TT("Crop right"), 0, 100);
		PropKnob(cf, w, td::Prop::CropB, TT("Crop bottom"), 0, 100);
		PropKnob(cf, w, td::Prop::Blur, TT("Blur"), 0, 100);
		if (td::IsTextLayer(type))
			PropKnob(cf, w, td::Prop::Reveal, TT("Letters shown"), 0, 100);

		/* width that follows a text */
		if (type == td::LayerType::Rect || type == td::LayerType::Group || type == td::LayerType::Ellipse) {
			QFormLayout *ff = nullptr;
			Section(v, w, TT("Width follows the text"), ff);
			int n = 0;
			for (const td::Layer &x : st_.doc.layers) {
				if (!td::IsTextLayer(x.type))
					continue;
				n++;
				auto *c = new QCheckBox(Q(x.name), w);
				c->setChecked(std::find(l->fitIds.begin(), l->fitIds.end(), x.id) != l->fitIds.end());
				ff->addRow("", c);
				const std::string id = x.id;
				connect(c, &QCheckBox::toggled, this, [this, id](bool on) {
					Style("fit text", [&](td::Layer &y) {
						auto it = std::find(y.fitIds.begin(), y.fitIds.end(), id);
						if (on && it == y.fitIds.end())
							y.fitIds.push_back(id);
						else if (!on && it != y.fitIds.end())
							y.fitIds.erase(it);
					});
				});
			}
			if (n == 0)
				ff->addRow(new QLabel(TT("(no text layers)"), w));
			NumRow(ff, w, TT("Space on each side"), 0, 400, 0, 0, TT(" px"), [](const td::Layer &x) { return x.fitPad; },
			       [](td::Layer &x, double v) { x.fitPad = v; });
			NumRow(ff, w, TT("Extra width"), 0, 400, 0, 0, TT(" px"), [](const td::Layer &x) { return x.fitExtra; },
			       [](td::Layer &x, double v) { x.fitExtra = v; });
		}

		/* effects */
		QFormLayout *ef = nullptr;
		Section(v, w, TT("Shadow and outline"), ef);
		Check(ef, w, TT("Shadow"), l->shadow, [](td::Layer &x, bool on) { x.shadow = on; });
		ColorRow(ef, w, TT("Shadow colour"), [](const td::Layer &x) { return x.shadowColor; }, [](td::Layer &x, uint32_t c) { x.shadowColor = c; });
		NumRow(ef, w, TT("Shadow distance"), 0, 200, 4, 1, TT(" px"), [](const td::Layer &x) { return x.shadowDist; },
		       [](td::Layer &x, double v) { x.shadowDist = v; });
		NumRow(ef, w, TT("Shadow direction"), 0, 359, 45, 0, TT("°"), [](const td::Layer &x) { return x.shadowAngle; },
		       [](td::Layer &x, double v) { x.shadowAngle = v; }, knobui::Look::Dial);
		NumRow(ef, w, TT("Shadow softness"), 0, 100, 4, 1, TT(" px"), [](const td::Layer &x) { return x.shadowBlur; },
		       [](td::Layer &x, double v) { x.shadowBlur = v; });
		Check(ef, w, TT("Outline"), l->outline, [](td::Layer &x, bool on) { x.outline = on; });
		ColorRow(ef, w, TT("Outline colour"), [](const td::Layer &x) { return x.outlineColor; }, [](td::Layer &x, uint32_t c) { x.outlineColor = c; });
		NumRow(ef, w, TT("Outline width"), 0, 40, 3, 1, TT(" px"), [](const td::Layer &x) { return x.outlineW; },
		       [](td::Layer &x, double v) { x.outlineW = v; });
		v->addStretch(1);
		propsScroll_->setWidget(w);
		SyncProps();
		RebuildAnim();
	}

	void RebuildPropsLater()
	{
		if (propsPending_)
			return;
		propsPending_ = true;
		QTimer::singleShot(0, this, [this]() {
			propsPending_ = false;
			RebuildProps();
		});
	}
	void SyncProps()
	{
		for (auto &f : sync_)
			f();
	}

	/* ---- the simple animation of the layer ---- */
	void RebuildAnim()
	{
		auto *w = new QWidget();
		auto *v = new QVBoxLayout(w);
		v->setContentsMargins(6, 6, 6, 6);
		v->setSpacing(8);
		td::Layer *l = st_.Sel();
		if (!l) {
			auto *hint = new QLabel(TT("Select a layer: its appearing, leaving and loop are set here."), w);
			hint->setWordWrap(true);
			v->addWidget(hint);
			v->addStretch(1);
			animScroll_->setWidget(w);
			return;
		}
		auto *hint = new QLabel(TT("The simple level: a ready motion for In, Out and the Hold loop. It makes key frames on the time line (hollow diamonds) - move one and it becomes your own key."), w);
		hint->setWordWrap(true);
		v->addWidget(hint);
		auto phase = [&](const QString &title, int which) {
			QFormLayout *f = nullptr;
			Section(v, w, title, f);
			td::SimpleAnim &a = which == 0 ? l->in : which == 1 ? l->out : l->loop;
			auto *preset = new QComboBox(w);
			if (which < 2)
				for (int p = 0; p < td::kPresets; p++)
					preset->addItem(TT(td::PresetName((td::Preset)p, which == 1)), p);
			else
				for (int p = 0; p < td::kLoopPresets; p++)
					preset->addItem(TT(td::LoopPresetName((td::LoopPreset)p)), p);
			preset->setCurrentIndex(std::max(0, preset->findData(a.preset)));
			f->addRow(RowLabel(TT("Motion"), w), preset);
			auto set = [this, which](const std::function<void(td::SimpleAnim &)> &fn) {
				Style(QString("anim %1").arg(which), [&](td::Layer &x) { fn(which == 0 ? x.in : which == 1 ? x.out : x.loop); });
			};
			connect(preset, &QComboBox::currentIndexChanged, this, [set, preset]() {
				const int p = preset->currentData().toInt();
				set([p](td::SimpleAnim &x) { x.preset = p; });
			});
			knobui::Spec ds;
			ds.lo = 0.04;
			ds.hi = 10.0;
			ds.def = which == 2 ? 1.0 : 0.5;
			ds.dec = 2;
			ds.unit = TT(" s");
			auto *dur = new knobui::Knob(QString(), ds, w, knobui::Look::Slider);
			dur->SetValue(a.dur);
			f->addRow(RowLabel(which == 2 ? TT("One cycle") : TT("Duration"), w), dur);
			dur->onChanged = [set](double x) { set([x](td::SimpleAnim &y) { y.dur = x; }); };
			if (which < 2) {
				knobui::Spec dl = ds;
				dl.lo = 0.0;
				dl.def = 0.0;
				auto *delay = new knobui::Knob(QString(), dl, w, knobui::Look::Slider);
				delay->SetValue(a.delay);
				f->addRow(RowLabel(TT("Delay"), w), delay);
				delay->onChanged = [set](double x) { set([x](td::SimpleAnim &y) { y.delay = x; }); };
			} else {
				knobui::Spec am;
				am.lo = 0.0;
				am.hi = 200.0;
				am.def = 0.0;
				am.dec = 0;
				auto *amount = new knobui::Knob(QString(), am, w, knobui::Look::Slider);
				amount->SetValue(a.amount);
				amount->SetToolTip(TT("How big the motion is: % for pulse / blink, px for floating, degrees for sway; 0 — the motion's own"));
				f->addRow(RowLabel(TT("Amount"), w), amount);
				amount->onChanged = [set](double x) { set([x](td::SimpleAnim &y) { y.amount = x; }); };
			}
			auto *ease = new QComboBox(w);
			for (int e = 0; e < td::kSimpleEases; e++)
				ease->addItem(TT(td::SimpleEaseName((td::SimpleEase)e)), e);
			ease->setCurrentIndex((int)a.ease);
			f->addRow(RowLabel(TT("Curve"), w), ease);
			connect(ease, &QComboBox::currentIndexChanged, this, [set](int e) { set([e](td::SimpleAnim &y) { y.ease = (td::SimpleEase)e; }); });
		};
		phase(TT("Appearing (In)"), 0);
		phase(TT("Leaving (Out)"), 1);
		phase(TT("Loop while it stands (Hold)"), 2);
		auto *apply = Button(TT("Same animation for all layers"), TT("The selected layer's In, Out and loop go to every layer of the title"), w);
		connect(apply, &QPushButton::clicked, this, [this]() {
			td::Layer *x = st_.Sel();
			if (!x)
				return;
			Snapshot("anim all");
			const td::SimpleAnim in = x->in, out = x->out, loop = x->loop;
			for (td::Layer &y : st_.doc.layers) {
				y.in = in;
				y.out = out;
				y.loop = loop;
			}
			td::RegenerateAll(st_.doc);
			OnChanged(DesignState::Values);
			RebuildPropsLater();
		});
		v->addWidget(apply);
		v->addStretch(1);
		animScroll_->setWidget(w);
	}

	/* ---- data: fields and rows ---- */
	QWidget *DataTab()
	{
		auto *w = new QWidget(this);
		auto *v = new QVBoxLayout(w);
		v->setContentsMargins(6, 6, 6, 6);
		auto *hint = new QLabel(TT("Fields: text layers with a field name. Their text changes without the designer — the tile's «Text», hot keys, OSC / commands «title/set <input> <field> <text>», triggers. Rows: a list of names; «title/next» / «title/prev» show the next / previous row."), w);
		hint->setWordWrap(true);
		v->addWidget(hint);
		rows_ = new QTableWidget(w);
		rows_->setObjectName("titleRows");
		rows_->setSelectionBehavior(QAbstractItemView::SelectRows);
		rows_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
		v->addWidget(rows_, 1);
		auto *grid = new QGridLayout();
		auto *addRow = Button(TT("+ Row"), TT("A new row at the end"), w);
		auto *delRow = Button(TT("Delete row"), TT("Delete the selected row"), w);
		auto *csv = Button(TT("Load CSV…"), TT("Rows from a CSV file (first line: the field names; separator , ; or tab)"), w);
		auto *show = Button(TT("Show this row"), TT("The selected row's values into the fields (in the picture and, after «Apply», on air)"), w);
		grid->addWidget(addRow, 0, 0);
		grid->addWidget(delRow, 0, 1);
		grid->addWidget(csv, 1, 0);
		grid->addWidget(show, 1, 1);
		v->addLayout(grid);
		connect(addRow, &QPushButton::clicked, this, [this]() {
			Snapshot("rows");
			SyncColumns();
			st_.doc.data.rows.push_back(std::vector<std::string>(st_.doc.data.columns.size()));
			RebuildRows();
		});
		connect(delRow, &QPushButton::clicked, this, [this]() {
			const int r = rows_->currentRow();
			if (r < 0 || r >= (int)st_.doc.data.rows.size())
				return;
			Snapshot("rows");
			st_.doc.data.rows.erase(st_.doc.data.rows.begin() + r);
			RebuildRows();
		});
		connect(csv, &QPushButton::clicked, this, [this]() { LoadCsv(); });
		connect(show, &QPushButton::clicked, this, [this]() {
			const int r = rows_->currentRow();
			const auto vals = td::RowValues(st_.doc.data, r);
			if (vals.empty())
				return;
			Snapshot("show row");
			for (td::Layer &l : st_.doc.layers) {
				auto it = l.field.empty() ? vals.end() : vals.find(td::Lower(l.field));
				if (it != vals.end())
					l.text = it->second;
			}
			OnChanged(DesignState::Values | DesignState::Structure);
		});
		connect(rows_, &QTableWidget::cellChanged, this, [this](int r, int c) {
			if (syncing_ || r < 0 || r >= (int)st_.doc.data.rows.size())
				return;
			Snapshot("cell");
			auto &row = st_.doc.data.rows[r];
			if ((int)row.size() <= c)
				row.resize(c + 1);
			row[c] = S(rows_->item(r, c)->text());
		});
		RebuildRows();
		return w;
	}
	/* the rows' columns: the document's fields (columns of a CSV kept too) */
	void SyncColumns()
	{
		auto &d = st_.doc.data;
		for (const std::string &f : st_.doc.Fields())
			if (std::none_of(d.columns.begin(), d.columns.end(), [&](const std::string &c) { return td::Lower(c) == td::Lower(f); }))
				d.columns.push_back(f);
		for (auto &r : d.rows)
			r.resize(d.columns.size());
	}
	void RebuildRows()
	{
		if (!rows_)
			return;
		syncing_ = true;
		SyncColumns();
		const auto &d = st_.doc.data;
		rows_->clear();
		rows_->setColumnCount((int)d.columns.size());
		QStringList head;
		for (const std::string &c : d.columns)
			head << Q(c);
		rows_->setHorizontalHeaderLabels(head);
		rows_->setRowCount((int)d.rows.size());
		for (int r = 0; r < (int)d.rows.size(); r++)
			for (int c = 0; c < (int)d.columns.size(); c++)
				rows_->setItem(r, c, new QTableWidgetItem(c < (int)d.rows[r].size() ? Q(d.rows[r][c]) : QString()));
		syncing_ = false;
	}
	void LoadCsv()
	{
		const QString file = QFileDialog::getOpenFileName(this, TT("Rows from a CSV file"), QString(), TT("CSV (*.csv *.txt);;All files (*)"));
		if (file.isEmpty())
			return;
		QFile f(file);
		if (!f.open(QIODevice::ReadOnly))
			return;
		td::DataRows rows;
		if (!td::ParseCsv(f.readAll().toStdString(), rows)) {
			QMessageBox::warning(this, TT("CSV"), TT("No rows in the file."));
			return;
		}
		Snapshot("csv");
		rows.csv = S(file);
		st_.doc.data = rows;
		RebuildRows();
	}

	/* ---- the title: canvas, phases, behaviour on air, timer ---- */
	QWidget *DocTab()
	{
		auto *w = new QWidget(this);
		auto *v = new QVBoxLayout(w);
		v->setContentsMargins(6, 6, 6, 6);
		QFormLayout *f = nullptr;
		Section(v, w, TT("Canvas"), f);
		auto *proj = new QCheckBox(TT("The project's format"), w);
		proj->setChecked(st_.doc.projectSize);
		f->addRow("", proj);
		auto *cw = new QSpinBox(w);
		auto *chh = new QSpinBox(w);
		for (QSpinBox *b : {cw, chh}) {
			b->setRange(16, 8192);
			b->setSuffix(TT(" px"));
		}
		cw->setValue(st_.doc.w);
		chh->setValue(st_.doc.h);
		cw->setEnabled(!st_.doc.projectSize);
		chh->setEnabled(!st_.doc.projectSize);
		f->addRow(RowLabel(TT("Width"), w), cw);
		f->addRow(RowLabel(TT("Height"), w), chh);
		auto canvas = [this, proj, cw, chh]() {
			Snapshot("canvas size");
			st_.doc.projectSize = proj->isChecked();
			if (st_.doc.projectSize) {
				cw->setValue((int)st_.cw);
				chh->setValue((int)st_.ch);
			}
			st_.doc.w = cw->value();
			st_.doc.h = chh->value();
			cw->setEnabled(!st_.doc.projectSize);
			chh->setEnabled(!st_.doc.projectSize);
			OnChanged(DesignState::Values);
		};
		connect(proj, &QCheckBox::toggled, this, canvas);
		connect(cw, &QSpinBox::editingFinished, this, canvas);
		connect(chh, &QSpinBox::editingFinished, this, canvas);

		QFormLayout *pf = nullptr;
		Section(v, w, TT("Phases"), pf);
		auto phaseKnob = [&](const QString &label, double *field) {
			knobui::Spec sp;
			sp.lo = 0.0;
			sp.hi = 60.0;
			sp.def = *field;
			sp.dec = 2;
			sp.unit = TT(" s");
			auto *k = new knobui::Knob(QString(), sp, w, knobui::Look::Slider);
			k->SetValue(*field);
			pf->addRow(RowLabel(label, w), k);
			k->onChanged = [this, field](double x) {
				Snapshot("phases");
				*field = x;
				td::Doc &d = st_.doc;
				d.inEnd = std::max(0.0, d.inEnd);
				d.outStart = std::max(d.inEnd, d.outStart);
				d.end = std::max(d.outStart, d.end);
				td::RegenerateAll(d);
				OnChanged(DesignState::Values);
			};
			phaseSync_.push_back([k, field]() { k->SetValue(*field); });
		};
		phaseKnob(TT("In ends at"), &st_.doc.inEnd);
		phaseKnob(TT("Out starts at"), &st_.doc.outStart);
		phaseKnob(TT("Out ends at"), &st_.doc.end);
		auto *loop = new QCheckBox(TT("Hold loops"), w);
		loop->setToolTip(TT("Hold plays its part of the time line again and again (the «Loop» motions of the layers)"));
		loop->setChecked(st_.doc.loopHold);
		pf->addRow("", loop);
		connect(loop, &QCheckBox::toggled, this, [this](bool on) {
			Snapshot("loop");
			st_.doc.loopHold = on;
			OnChanged(DesignState::Values);
		});

		QFormLayout *af = nullptr;
		Section(v, w, TT("On air"), af);
		auto *wait = new QComboBox(w);
		wait->addItem(TT("wait until its Out has played"), true);
		wait->addItem(TT("cut it off at once"), false);
		wait->setCurrentIndex(st_.doc.waitOut ? 0 : 1);
		wait->setToolTip(TT("The title is on the program and a CUT / FADE takes another input: the switch waits for the title's Out, or the title goes at once. An overlay channel always plays the Out."));
		af->addRow(RowLabel(TT("CUT / FADE away from the title"), w), wait);
		connect(wait, &QComboBox::currentIndexChanged, this, [this, wait]() {
			Snapshot("wait");
			st_.doc.waitOut = wait->currentData().toBool();
			OnChanged(DesignState::Values);
		});
		knobui::Spec xs;
		xs.lo = 0;
		xs.hi = 3000;
		xs.def = 300;
		xs.dec = 0;
		xs.unit = TT(" ms");
		auto *xf = new knobui::Knob(QString(), xs, w, knobui::Look::Slider);
		xf->SetValue(st_.doc.textFadeMs);
		af->addRow(RowLabel(TT("A new text crossfades"), w), xf);
		xf->onChanged = [this](double x) {
			Snapshot("xf");
			st_.doc.textFadeMs = (int)x;
		};

		/* the timer (the input's settings, as the timer had them) */
		QFormLayout *tf = nullptr;
		Section(v, w, TT("Timer ({timer})"), tf);
		auto *mode = new QComboBox(w);
		mode->addItems({TT("countdown of a duration"), TT("countdown to a time of day"), TT("count up (stopwatch)")});
		mode->setCurrentIndex((int)obs_data_get_int(settings_, "timer_mode"));
		tf->addRow(RowLabel(TT("Mode"), w), mode);
		connect(mode, &QComboBox::currentIndexChanged, this, [this](int i) { SetSetting("timer_mode", i); });
		auto *dur = new QLineEdit(QString::fromStdString(myobs::FormatTimer(obs_data_get_double(settings_, "timer_duration"), 0, true)), w);
		dur->setPlaceholderText("05:00");
		tf->addRow(RowLabel(TT("Duration"), w), dur);
		connect(dur, &QLineEdit::editingFinished, this, [this, dur]() {
			const double s = myobs::ParseTimerTime(S(dur->text()));
			if (s >= 0) {
				obs_data_set_double(settings_, "timer_duration", s);
				PushPreview();
			}
		});
		auto *target = new QLineEdit(QString::fromUtf8(obs_data_get_string(settings_, "timer_target")), w);
		target->setPlaceholderText("19:00");
		tf->addRow(RowLabel(TT("To the time"), w), target);
		connect(target, &QLineEdit::editingFinished, this, [this, target]() {
			obs_data_set_string(settings_, "timer_target", S(target->text()).c_str());
			PushPreview();
		});
		auto *fmt = new QComboBox(w);
		fmt->addItems({TT("auto (M:SS / H:MM:SS)"), "MM:SS", "HH:MM:SS", TT("seconds"), "MM:SS.t"});
		fmt->setCurrentIndex((int)obs_data_get_int(settings_, "timer_format"));
		tf->addRow(RowLabel(TT("Format"), w), fmt);
		connect(fmt, &QComboBox::currentIndexChanged, this, [this](int i) { SetSetting("timer_format", i); });
		auto *prefix = new QLineEdit(QString::fromUtf8(obs_data_get_string(settings_, "timer_prefix")), w);
		tf->addRow(RowLabel(TT("Before the time"), w), prefix);
		connect(prefix, &QLineEdit::editingFinished, this, [this, prefix]() {
			obs_data_set_string(settings_, "timer_prefix", S(prefix->text()).c_str());
			PushPreview();
		});
		auto *suffix = new QLineEdit(QString::fromUtf8(obs_data_get_string(settings_, "timer_suffix")), w);
		tf->addRow(RowLabel(TT("After the time"), w), suffix);
		connect(suffix, &QLineEdit::editingFinished, this, [this, suffix]() {
			obs_data_set_string(settings_, "timer_suffix", S(suffix->text()).c_str());
			PushPreview();
		});
		auto *end = new QComboBox(w);
		end->addItems({TT("shows 00:00"), TT("the title hides"), TT("counts on in red (+00:05)")});
		end->setCurrentIndex((int)obs_data_get_int(settings_, "timer_end"));
		tf->addRow(RowLabel(TT("At zero"), w), end);
		connect(end, &QComboBox::currentIndexChanged, this, [this](int i) { SetSetting("timer_end", i); });
		auto *warn = new QSpinBox(w);
		warn->setRange(0, 3600);
		warn->setSuffix(TT(" s"));
		warn->setValue((int)obs_data_get_int(settings_, "warn_sec"));
		tf->addRow(RowLabel(TT("Warning colour in the last"), w), warn);
		connect(warn, &QSpinBox::valueChanged, this, [this](int x) { SetSetting("warn_sec", x); });
		auto *warnColor = new gradui::ColorField(Abgr((uint32_t)obs_data_get_int(settings_, "warn_color")), w);
		tf->addRow(RowLabel(TT("Warning colour"), w), warnColor);
		warnColor->onChanged = [this](const QColor &c) { SetSetting("warn_color", ToAbgrU(c)); };
		auto *autostart = new QCheckBox(TT("Starts when the title goes on air"), w);
		autostart->setChecked(obs_data_get_bool(settings_, "autostart"));
		tf->addRow("", autostart);
		connect(autostart, &QCheckBox::toggled, this, [this](bool on) {
			obs_data_set_bool(settings_, "autostart", on);
			PushPreview();
		});
		auto *clock = new QComboBox(w);
		clock->addItems({"HH:MM:SS", "HH:MM"});
		clock->setCurrentIndex((int)obs_data_get_int(settings_, "clock_format"));
		tf->addRow(RowLabel(TT("Clock ({clock})"), w), clock);
		connect(clock, &QComboBox::currentIndexChanged, this, [this](int i) { SetSetting("clock_format", i); });
		v->addStretch(1);
		return w;
	}
	void SetSetting(const char *key, long long v)
	{
		obs_data_set_int(settings_, key, v);
		PushPreview();
	}

	/* ---- layers ---- */
	void RebuildLayers()
	{
		syncing_ = true;
		layers_->clear();
		std::map<std::string, QTreeWidgetItem *> items;
		/* top of the list = in front: the drawing order backwards, children under their group */
		std::function<void(const std::string &, QTreeWidgetItem *)> add = [&](const std::string &parent, QTreeWidgetItem *into) {
			for (int i = (int)st_.doc.layers.size() - 1; i >= 0; i--) {
				const td::Layer &l = st_.doc.layers[i];
				if (l.parent != parent)
					continue;
				auto *it = into ? new QTreeWidgetItem(into) : new QTreeWidgetItem(layers_);
				it->setText(0, Q(l.name));
				it->setToolTip(0, TT(td::LayerTypeName(l.type)) + (l.field.empty() ? QString() : TT(" · field «%1»").arg(Q(l.field))));
				it->setData(0, Qt::UserRole, Q(l.id));
				it->setFlags(it->flags() | Qt::ItemIsEditable | Qt::ItemIsUserCheckable);
				it->setCheckState(1, l.visible ? Qt::Checked : Qt::Unchecked);
				it->setCheckState(2, l.locked ? Qt::Checked : Qt::Unchecked);
				items[l.id] = it;
				if (l.type == td::LayerType::Group) {
					add(l.id, it);
					it->setExpanded(true);
				}
			}
		};
		add("", nullptr);
		for (const std::string &id : st_.sel)
			if (items.count(id))
				items[id]->setSelected(true);
		if (!st_.sel.empty() && items.count(st_.sel.front()))
			layers_->setCurrentItem(items[st_.sel.front()], 0, QItemSelectionModel::NoUpdate);
		syncing_ = false;
	}
	void SyncLayerSelection()
	{
		syncing_ = true;
		QTreeWidgetItemIterator it(layers_);
		while (*it) {
			const std::string id = S((*it)->data(0, Qt::UserRole).toString());
			(*it)->setSelected(st_.IsSel(id));
			if (!st_.sel.empty() && id == st_.sel.front())
				layers_->setCurrentItem(*it, 0, QItemSelectionModel::NoUpdate);
			++it;
		}
		syncing_ = false;
	}

	void AddMenu(const QPoint &at)
	{
		QMenu m(this);
		for (int t = 0; t < td::kLayerTypes; t++) {
			QAction *a = m.addAction(TT(td::LayerTypeName((td::LayerType)t)));
			connect(a, &QAction::triggered, this, [this, t]() { AddLayer((td::LayerType)t); });
		}
		m.exec(at);
	}
	void AddLayer(td::LayerType type)
	{
		Snapshot("add layer");
		td::Layer l = td::NewLayer(st_.doc, type);
		l.name = S(TT(td::LayerTypeName(type))) + " " + std::to_string(st_.doc.layers.size() + 1);
		/* into the selected group (or the group of the selected layer) */
		if (td::Layer *s = st_.Sel())
			l.parent = s->type == td::LayerType::Group ? s->id : s->parent;
		if (!l.parent.empty()) { /* centred in the group's box */
			const int g = st_.Index(l.parent);
			if (g >= 0) {
				l.Set(td::Prop::X, st_.doc.layers[g].Get(td::Prop::W) / 2);
				l.Set(td::Prop::Y, st_.doc.layers[g].Get(td::Prop::H) / 2);
			}
		}
		td::Regenerate(st_.doc, l);
		st_.doc.layers.push_back(l);
		st_.sel = {l.id};
		OnChanged(DesignState::Structure | DesignState::Selection | DesignState::Values);
		if (type == td::LayerType::Image || type == td::LayerType::Logo)
			ChoosePicture();
	}
	void ChoosePicture()
	{
		td::Layer *l = st_.Sel();
		if (!l || (l->type != td::LayerType::Image && l->type != td::LayerType::Logo))
			return;
		const QString file = QFileDialog::getOpenFileName(this, TT("A picture for the title"), QString(),
								  TT("Pictures (*.png *.jpg *.jpeg *.bmp *.gif *.webp *.tga);;All files (*)"));
		if (file.isEmpty())
			return;
		QFile f(file);
		if (!f.open(QIODevice::ReadOnly))
			return;
		const QByteArray bytes = f.readAll();
		Snapshot("picture");
		td::Asset a;
		a.id = "img" + std::to_string(st_.doc.assets.size() + 1);
		while (st_.doc.FindAsset(a.id))
			a.id += "x";
		a.name = S(QFileInfo(file).fileName());
		a.data = td::Base64Encode(std::vector<uint8_t>(bytes.begin(), bytes.end()));
		st_.doc.assets.push_back(a);
		l = st_.Sel();
		l->asset = a.id;
		/* the box takes the picture's proportions (its width stays) */
		QImage img;
		if (img.loadFromData(bytes) && img.width() > 0) {
			const double w = l->Get(td::Prop::W);
			td::EditValue(st_.doc, *l, td::Prop::H, st_.time, std::round(w * img.height() / img.width()));
		}
		OnChanged(DesignState::Values | DesignState::Structure);
	}
	/* all layers of the selection with their children (a group goes with what is in it) */
	std::vector<std::string> WithChildren(const std::vector<std::string> &ids) const
	{
		std::vector<std::string> out = ids;
		for (const td::Layer &l : st_.doc.layers)
			for (const std::string &g : ids)
				if (td::IsInside(st_.doc, st_.Index(l.id), g) && std::find(out.begin(), out.end(), l.id) == out.end())
					out.push_back(l.id);
		return out;
	}
	void DeleteLayers()
	{
		if (st_.sel.empty())
			return;
		Snapshot("delete");
		const std::vector<std::string> gone = WithChildren(st_.sel);
		auto &L = st_.doc.layers;
		L.erase(std::remove_if(L.begin(), L.end(), [&](const td::Layer &l) { return std::find(gone.begin(), gone.end(), l.id) != gone.end(); }), L.end());
		for (td::Layer &l : L) {
			l.fitIds.erase(std::remove_if(l.fitIds.begin(), l.fitIds.end(),
						      [&](const std::string &id) { return std::find(gone.begin(), gone.end(), id) != gone.end(); }),
				       l.fitIds.end());
		}
		st_.sel.clear();
		OnChanged(DesignState::Structure | DesignState::Selection | DesignState::Values);
	}
	void Duplicate()
	{
		if (st_.sel.empty())
			return;
		Snapshot("duplicate");
		const std::vector<std::string> ids = WithChildren(st_.sel);
		std::map<std::string, std::string> newIds;
		std::vector<td::Layer> copies;
		for (const td::Layer &l : st_.doc.layers)
			if (std::find(ids.begin(), ids.end(), l.id) != ids.end()) {
				td::Layer c = l;
				c.id = st_.doc.NewId(l.id + "_");
				while (std::any_of(copies.begin(), copies.end(), [&](const td::Layer &x) { return x.id == c.id; }))
					c.id += "c";
				newIds[l.id] = c.id;
				c.name = l.name + S(TT(" copy"));
				copies.push_back(c);
			}
		std::vector<std::string> sel;
		for (td::Layer &c : copies) {
			if (newIds.count(c.parent))
				c.parent = newIds[c.parent];
			for (std::string &f : c.fitIds)
				if (newIds.count(f))
					f = newIds[f];
			if (std::find(st_.sel.begin(), st_.sel.end(), c.id) == st_.sel.end() && !newIds.count(c.parent)) {
				/* a little aside so it is seen */
				c.Set(td::Prop::X, c.Get(td::Prop::X) + 20);
				c.Set(td::Prop::Y, c.Get(td::Prop::Y) + 20);
				td::Regenerate(st_.doc, c);
				sel.push_back(c.id);
			}
			st_.doc.layers.push_back(c);
		}
		st_.sel = sel;
		OnChanged(DesignState::Structure | DesignState::Selection | DesignState::Values);
	}
	/* up (+1) = in front: among the layers of the same parent */
	void MoveLayers(int dir)
	{
		td::Layer *s = st_.Sel();
		if (!s)
			return;
		Snapshot("order");
		auto &L = st_.doc.layers;
		const std::string id = s->id, parent = s->parent;
		const int i = st_.Index(id);
		int j = i + dir;
		while (j >= 0 && j < (int)L.size() && L[j].parent != parent)
			j += dir;
		if (j < 0 || j >= (int)L.size())
			return;
		std::swap(L[i], L[j]);
		OnChanged(DesignState::Structure | DesignState::Values);
	}
	void GroupLayers()
	{
		if (st_.sel.empty())
			return;
		Snapshot("group");
		/* the group's box: around the selected layers (as they stand) */
		QRectF box;
		std::string parent = st_.Sel()->parent;
		for (const std::string &id : st_.sel) {
			const int i = st_.Index(id);
			if (i >= 0)
				box = box.isNull() ? st_.Bounds(i) : box.united(st_.Bounds(i));
		}
		td::Layer g = td::NewLayer(st_.doc, td::LayerType::Group);
		g.name = S(TT("Group")) + " " + std::to_string(st_.doc.layers.size() + 1);
		g.in = g.out = td::SimpleAnim();
		g.parent.clear(); /* on the canvas (a group in a group: drag it in later) */
		(void)parent;
		g.Set(td::Prop::AnchorX, 0);
		g.Set(td::Prop::AnchorY, 0);
		g.Set(td::Prop::X, std::round(box.x()));
		g.Set(td::Prop::Y, std::round(box.y()));
		g.Set(td::Prop::W, std::max(1.0, std::round(box.width())));
		g.Set(td::Prop::H, std::max(1.0, std::round(box.height())));
		/* the layers into it: their positions in the group's units (canvas - the box's corner) */
		int first = (int)st_.doc.layers.size();
		for (const std::string &id : st_.sel) {
			const int i = st_.Index(id);
			if (i < 0)
				continue;
			first = std::min(first, i);
			td::Layer &l = st_.doc.layers[i];
			if (!l.parent.empty())
				continue; /* only layers of the canvas */
			l.parent = g.id;
			l.Set(td::Prop::X, l.Get(td::Prop::X) - box.x());
			l.Set(td::Prop::Y, l.Get(td::Prop::Y) - box.y());
			for (td::Track &t : l.tracks)
				if (t.prop == td::Prop::X || t.prop == td::Prop::Y)
					for (td::Keyframe &k : t.keys)
						k.v -= t.prop == td::Prop::X ? box.x() : box.y();
			td::Regenerate(st_.doc, l);
		}
		st_.doc.layers.insert(st_.doc.layers.begin() + std::min(first, (int)st_.doc.layers.size()), g);
		st_.sel = {g.id};
		OnChanged(DesignState::Structure | DesignState::Selection | DesignState::Values);
	}
	void Ungroup()
	{
		td::Layer *s = st_.Sel();
		if (!s || s->type != td::LayerType::Group)
			return;
		Snapshot("ungroup");
		const std::string gid = s->id;
		const int gi = st_.Index(gid);
		const td::Affine gm = td::LocalMatrix(td::Values(st_.doc.layers[gi], st_.time));
		const std::string up = st_.doc.layers[gi].parent;
		std::vector<std::string> sel;
		for (td::Layer &l : st_.doc.layers)
			if (l.parent == gid) {
				/* the anchor point keeps its place on the canvas (a turned / scaled group: position only) */
				double x, y;
				gm.Map(l.Get(td::Prop::X), l.Get(td::Prop::Y), x, y);
				const double dx = x - l.Get(td::Prop::X), dy = y - l.Get(td::Prop::Y);
				l.Set(td::Prop::X, x);
				l.Set(td::Prop::Y, y);
				for (td::Track &t : l.tracks)
					if (t.prop == td::Prop::X || t.prop == td::Prop::Y)
						for (td::Keyframe &k : t.keys)
							k.v += t.prop == td::Prop::X ? dx : dy;
				l.parent = up;
				sel.push_back(l.id);
			}
		st_.doc.layers.erase(st_.doc.layers.begin() + st_.Index(gid));
		for (td::Layer &l : st_.doc.layers)
			td::Regenerate(st_.doc, l);
		st_.sel = sel;
		OnChanged(DesignState::Structure | DesignState::Selection | DesignState::Values);
	}
	void SetAnchor(double ax, double ay)
	{
		td::Layer *l = st_.Sel();
		if (!l)
			return;
		Snapshot("anchor");
		/* the box stays where it is: the position moves with the anchor */
		const int i = st_.Index(l->id);
		const auto v = st_.Vals(i);
		const td::Affine m = td::LocalMatrix(v);
		double x, y;
		m.Map(ax / 100.0 * v[(int)td::Prop::W], ay / 100.0 * v[(int)td::Prop::H], x, y);
		const double dx = x - v[(int)td::Prop::X], dy = y - v[(int)td::Prop::Y];
		l->Set(td::Prop::AnchorX, ax);
		l->Set(td::Prop::AnchorY, ay);
		l->Set(td::Prop::X, l->Get(td::Prop::X) + dx);
		l->Set(td::Prop::Y, l->Get(td::Prop::Y) + dy);
		for (td::Track &t : l->tracks)
			if (t.prop == td::Prop::X || t.prop == td::Prop::Y)
				for (td::Keyframe &k : t.keys)
					k.v += t.prop == td::Prop::X ? dx : dy;
		td::Regenerate(st_.doc, *l);
		OnChanged(DesignState::Values);
	}
	/* 0..5 align left / centre / right / top / middle / bottom; 6 / 7 distribute across / down */
	void Align(int how)
	{
		std::vector<int> idx;
		for (const std::string &id : st_.sel) {
			const int i = st_.Index(id);
			if (i >= 0 && !st_.Locked(i))
				idx.push_back(i);
		}
		if (idx.empty())
			return;
		Snapshot("align");
		if (how >= 6) {
			if (idx.size() < 3)
				return;
			const bool across = how == 6;
			std::sort(idx.begin(), idx.end(), [&](int a, int b) {
				const QRectF ra = st_.Bounds(a), rb = st_.Bounds(b);
				return across ? ra.center().x() < rb.center().x() : ra.center().y() < rb.center().y();
			});
			double total = 0;
			for (int i : idx)
				total += across ? st_.Bounds(i).width() : st_.Bounds(i).height();
			const QRectF first = st_.Bounds(idx.front()), last = st_.Bounds(idx.back());
			const double span = across ? last.right() - first.left() : last.bottom() - first.top();
			const double gap = (span - total) / (idx.size() - 1);
			double pos = across ? first.left() : first.top();
			for (int i : idx) {
				const QRectF b = st_.Bounds(i);
				const double d = pos - (across ? b.left() : b.top());
				st_.MoveBy(i, across ? d : 0, across ? 0 : d);
				pos += (across ? b.width() : b.height()) + gap;
			}
			OnChanged(DesignState::Values);
			return;
		}
		QRectF ref;
		if (idx.size() == 1)
			ref = QRectF(0, 0, st_.doc.w, st_.doc.h);
		else
			for (int i : idx)
				ref = ref.isNull() ? st_.Bounds(i) : ref.united(st_.Bounds(i));
		for (int i : idx) {
			const QRectF b = st_.Bounds(i);
			double dx = 0, dy = 0;
			switch (how) {
			case 0: dx = ref.left() - b.left(); break;
			case 1: dx = ref.center().x() - b.center().x(); break;
			case 2: dx = ref.right() - b.right(); break;
			case 3: dy = ref.top() - b.top(); break;
			case 4: dy = ref.center().y() - b.center().y(); break;
			case 5: dy = ref.bottom() - b.bottom(); break;
			}
			st_.MoveBy(i, dx, dy);
		}
		OnChanged(DesignState::Values);
	}

	/* ---- templates ---- */
	void TemplatesMenu(const QPoint &at)
	{
		QMenu m(this);
		QMenu *ready = m.addMenu(TT("Ready templates"));
		for (const myobs::TitleTemplate &t : myobs::TitleTemplates()) {
			const std::string id = t.id;
			ready->addAction(TT(t.name), this, [this, id]() { UseTemplate(td::BuiltinTemplate(id, st_.cw, st_.ch)); });
		}
		QMenu *mine = m.addMenu(TT("My templates"));
		const QStringList files = QDir(TemplateFolder()).entryList({"*.myobstitle"}, QDir::Files, QDir::Name);
		for (const QString &f : files) {
			const QString path = TemplateFolder() + "/" + f;
			mine->addAction(QFileInfo(f).completeBaseName(), this, [this, path]() { OpenFile(path); });
		}
		if (files.isEmpty())
			mine->addAction(TT("(none yet: «Save as a template…»)"))->setEnabled(false);
		m.addSeparator();
		m.addAction(TT("Save as a template…"), this, [this]() { SaveTemplate(); });
		m.addAction(TT("Open a title file…"), this, [this]() {
			const QString f = QFileDialog::getOpenFileName(this, TT("Open a title"), TemplateFolder(), TT("MyOBS title (*.myobstitle)"));
			if (!f.isEmpty())
				OpenFile(f);
		});
		m.addAction(TT("Save to a file…"), this, [this]() {
			const QString f = QFileDialog::getSaveFileName(this, TT("Save the title"), TemplateFolder(), TT("MyOBS title (*.myobstitle)"));
			if (!f.isEmpty())
				SaveFile(f.endsWith(".myobstitle") ? f : f + ".myobstitle");
		});
		m.addAction(TT("Open the templates folder"), this, [this]() { QDesktopServices::openUrl(QUrl::fromLocalFile(TemplateFolder())); });
		m.exec(at);
	}
	void UseTemplate(td::Doc d)
	{
		Snapshot("template");
		/* the values of fields with the same name stay */
		std::map<std::string, std::string> keep;
		for (const td::Layer &l : st_.doc.layers)
			if (!l.field.empty())
				keep[td::Lower(l.field)] = l.text;
		for (td::Layer &l : d.layers)
			if (!l.field.empty() && keep.count(td::Lower(l.field)))
				l.text = keep[td::Lower(l.field)];
		if (d.projectSize) {
			d.w = (int)st_.cw;
			d.h = (int)st_.ch;
		}
		st_.doc = d;
		st_.sel.clear();
		for (const td::Layer &l : st_.doc.layers)
			if (td::IsTextLayer(l.type)) {
				st_.sel = {l.id};
				break;
			}
		st_.time = st_.doc.inEnd;
		RebuildRows();
		OnChanged(DesignState::Structure | DesignState::Selection | DesignState::Values | DesignState::Time);
	}
	void OpenFile(const QString &path)
	{
		QFile f(path);
		td::Doc d;
		std::string err;
		if (!f.open(QIODevice::ReadOnly) || !td::FromJson(f.readAll().toStdString(), d, &err)) {
			QMessageBox::warning(this, TT("Open a title"), TT("Not a MyOBS title: %1").arg(path));
			return;
		}
		d.tpl = S(QFileInfo(path).completeBaseName());
		UseTemplate(d);
	}
	bool SaveFile(const QString &path)
	{
		td::Doc d = st_.doc;
		/* only the pictures still used */
		d.assets.erase(std::remove_if(d.assets.begin(), d.assets.end(),
					      [&](const td::Asset &a) {
						      return std::none_of(d.layers.begin(), d.layers.end(), [&](const td::Layer &l) { return l.asset == a.id; });
					      }),
			       d.assets.end());
		QFile f(path);
		if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			QMessageBox::warning(this, TT("Save the title"), TT("Cannot write %1").arg(path));
			return false;
		}
		f.write(QByteArray::fromStdString(td::ToJson(d, true)));
		return true;
	}
	void SaveTemplate()
	{
		bool ok = false;
		const QString name = QInputDialog::getText(this, TT("Save as a template"), TT("Template name:"), QLineEdit::Normal, Q(st_.doc.tpl), &ok).trimmed();
		if (!ok || name.isEmpty())
			return;
		QString safe = name;
		for (QChar c : QString("\\/:*?\"<>|"))
			safe.replace(c, '_');
		SaveFile(TemplateFolder() + "/" + safe + ".myobstitle");
	}

	/* ---- changes, undo, preview ---- */
	void Snapshot(const QString &key)
	{
		const std::string now = td::ToJson(st_.doc);
		const qint64 ms = clock_.isValid() ? clock_.elapsed() : 1000000;
		/* the same control changed again within a second (a drag, typing): one step */
		if (key == lastKey_ && ms < 1000 && !undo_.empty()) {
			clock_.restart();
			return;
		}
		if (undo_.empty() || undo_.back() != now)
			undo_.push_back(now);
		if (undo_.size() > 200)
			undo_.erase(undo_.begin());
		redo_.clear();
		lastKey_ = key;
		clock_.restart();
		UpdateUndo();
	}
	void Restore(const std::string &json)
	{
		td::Doc d;
		if (!td::FromJson(json, d))
			return;
		st_.doc = d;
		std::vector<std::string> sel;
		for (const std::string &id : st_.sel)
			if (st_.Index(id) >= 0)
				sel.push_back(id);
		st_.sel = sel;
		lastKey_.clear();
		RebuildRows();
		OnChanged(DesignState::Structure | DesignState::Selection | DesignState::Values);
	}
	void Undo()
	{
		if (undo_.empty())
			return;
		redo_.push_back(td::ToJson(st_.doc));
		const std::string j = undo_.back();
		undo_.pop_back();
		Restore(j);
		UpdateUndo();
	}
	void Redo()
	{
		if (redo_.empty())
			return;
		undo_.push_back(td::ToJson(st_.doc));
		const std::string j = redo_.back();
		redo_.pop_back();
		Restore(j);
		UpdateUndo();
	}
	void UpdateUndo()
	{
		if (undoBtn_)
			undoBtn_->setEnabled(!undo_.empty());
		if (redoBtn_)
			redoBtn_->setEnabled(!redo_.empty());
	}

	/* 0x100: from the layer list (no list rebuild); 0x200: from the property panel (no panel rebuild) */
	void OnChanged(int what)
	{
		if (what & DesignState::Values)
			PushPreview();
		if (what & DesignState::Structure)
			RebuildLayers();
		else if ((what & DesignState::Selection) && !(what & 0x100))
			SyncLayerSelection();
		/* the panels are made again after this event: the control that changed may be one of them */
		if (((what & (DesignState::Selection | DesignState::Structure)) && !(what & 0x200)))
			RebuildPropsLater();
		else
			SyncProps();
		if (what & DesignState::Time) {
			if (!myobsPlaying_)
				myobs::TitleScrub(preview_, st_.time);
		}
		for (auto &f : phaseSync_)
			f();
		timeline_->Refresh();
		canvas_->update();
		UpdateTime();
		dirty_ = true;
	}
	void PushPreview()
	{
		if (!preview_)
			return;
		OBSDataAutoRelease ps = obs_data_create();
		obs_data_apply(ps, settings_);
		myobs::TitleWriteDocument(ps, st_.doc);
		obs_source_update(preview_, ps);
		if (!myobsPlaying_)
			myobs::TitleScrub(preview_, st_.time);
		dirty_ = true;
	}
	void Play(bool on)
	{
		myobsPlaying_ = on;
		myobs::TitlePreviewPlay(preview_, on);
		if (on)
			myobs::TitleShow(preview_, true);
		else
			myobs::TitleScrub(preview_, st_.time);
		playIn_->setText(on ? TT("▶ Playing…") : TT("▶ Play In"));
	}
	void SetZoom(double z, bool fromWheel = true)
	{
		canvas_->zoom = z;
		canvasScroll_->setWidgetResizable(z <= 0.0);
		if (z > 0.0)
			canvas_->resize(canvas_->sizeHint());
		if (fromWheel) {
			QSignalBlocker b(zoomBox_);
			int best = 0;
			for (int i = 1; i < zoomBox_->count(); i++)
				if (std::fabs(zoomBox_->itemData(i).toDouble() - z) < 0.01)
					best = i;
			if (best == 0) {
				zoomBox_->setItemText(0, QString("%1 %").arg((int)std::lround(z * 100)));
				zoomBox_->setItemData(0, -1.0);
			}
			zoomBox_->setCurrentIndex(best);
		} else if (zoomBox_->itemData(0).toDouble() < 0.0) {
			QSignalBlocker b(zoomBox_);
			zoomBox_->setItemText(0, TT("Fit"));
			zoomBox_->setItemData(0, 0.0);
		}
		dirty_ = true;
		canvas_->update();
	}
	void UpdateTime()
	{
		const double t = st_.time;
		const int frame = (int)std::lround(t * st_.fps);
		timeLabel_->setText(QString("%1:%2  ·  %3").arg((int)(t / 60), 2, 10, QChar('0')).arg(std::fmod(t, 60.0), 6, 'f', 3, QChar('0')).arg(frame));
	}
	void Tick()
	{
		if (!isVisible())
			return;
		/* playing: the play head follows the preview */
		if (myobsPlaying_) {
			myobs::TitlePlayState ps;
			if (myobs::TitlePlayStateGet(preview_, ps)) {
				st_.time = ps.t;
				UpdateTime();
				timeline_->update();
				if (ps.phase == (int)td::Player::Phase::Hidden && ps.frames > 2)
					Play(false);
			}
			dirty_ = true;
		}
		/* the fitted sizes (boxes that follow their text) */
		auto sizes = myobs::TitleLayerSizes(preview_);
		if (sizes != st_.fitSizes) {
			st_.fitSizes = sizes;
			canvas_->update();
		}
		if (!dirty_ && ++idle_ < 6) /* still: a new picture 4 times a second (timer, clock) */
			return;
		dirty_ = false;
		idle_ = 0;
		const QSize ps = canvas_->PictureSize();
		obs_source_t *bg = bgBox_ && bgBox_->currentIndex() == 1 && PreviewBackground() ? PreviewBackground()() : nullptr;
		QImage pic = Picture(preview_, ps.width(), ps.height(), bg);
		canvas_->picture = pic;
		canvas_->update();
	}

	void Apply()
	{
		Play(false);
		td::Doc d = st_.doc;
		d.assets.erase(std::remove_if(d.assets.begin(), d.assets.end(),
					      [&](const td::Asset &a) {
						      return std::none_of(d.layers.begin(), d.layers.end(), [&](const td::Layer &l) { return l.asset == a.id; });
					      }),
			       d.assets.end());
		myobs::TitleWriteDocument(settings_, d);
		obs_source_update(source_, settings_);
		applied_ = true;
	}

	OBSSourceAutoRelease owned_; /* the demo's own title (declared first: released last) */
	obs_source_t *source_;
	obs_source_t *preview_ = nullptr;
	OBSDataAutoRelease backup_, settings_;
	DesignState st_;
	DesignCanvas *canvas_ = nullptr;
	QScrollArea *canvasScroll_ = nullptr, *propsScroll_ = nullptr, *animScroll_ = nullptr;
	Timeline *timeline_ = nullptr;
	QTreeWidget *layers_ = nullptr;
	QTableWidget *rows_ = nullptr;
	QTabWidget *tabs_ = nullptr;
	QComboBox *zoomBox_ = nullptr, *bgBox_ = nullptr;
	QPushButton *undoBtn_ = nullptr, *redoBtn_ = nullptr, *playIn_ = nullptr;
	QLabel *timeLabel_ = nullptr;
	QString timeHelp_;
	std::vector<std::function<void()>> phaseSync_;
	std::vector<std::string> undo_, redo_;
	QString lastKey_;
	QElapsedTimer clock_;
	QTimer refresh_;
	bool syncing_ = false, dirty_ = true, applied_ = false, myobsPlaying_ = false, propsPending_ = false;
	int idle_ = 0;
};

/* the demo's windows (main.cpp DemoDialogs, screenshots dpi<scale>_dlg_titledesigner*.png): a lower third
 * with a logo, a clock, a typewriter line in Kazakh, own key frames and data rows */
inline std::vector<std::pair<QString, QDialog *>> DesignerDemoDialogs(QWidget *parent)
{
	std::vector<std::pair<QString, QDialog *>> out;
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	const uint32_t cw = ovi.base_width ? ovi.base_width : 1920, ch = ovi.base_height ? ovi.base_height : 1080;
	td::Doc d = td::BuiltinTemplate("lower_modern", cw, ch);
	d.tpl = "demo";
	{ /* a logo: a picture made here */
		QImage logo(256, 256, QImage::Format_ARGB32_Premultiplied);
		logo.fill(Qt::transparent);
		QPainter g(&logo);
		g.setRenderHint(QPainter::Antialiasing, true);
		g.setBrush(QColor("#e0312b"));
		g.setPen(Qt::NoPen);
		g.drawEllipse(QRectF(8, 8, 240, 240));
		g.setPen(Qt::white);
		g.setFont(QFont("Segoe UI", 54, QFont::Bold));
		g.drawText(QRect(0, 0, 256, 256), Qt::AlignCenter, "TV");
		g.end();
		QByteArray png;
		QBuffer buf(&png);
		buf.open(QIODevice::WriteOnly);
		logo.save(&buf, "PNG");
		d.assets.push_back({"logo", "logo.png", td::Base64Encode(std::vector<uint8_t>(png.begin(), png.end()))});
		td::Layer l = td::NewLayer(d, td::LayerType::Logo);
		l.id = "logo";
		l.name = S(QString::fromUtf8("Логотип"));
		l.asset = "logo";
		l.Set(td::Prop::W, cw * 0.075);
		l.Set(td::Prop::H, cw * 0.075);
		l.Set(td::Prop::X, cw * 0.95 - cw * 0.0375);
		l.Set(td::Prop::Y, ch * 0.05 + cw * 0.0375);
		l.in.preset = (int)td::Preset::Scale;
		l.in.ease = td::SimpleEase::Back;
		l.loop.preset = (int)td::LoopPreset::Pulse;
		d.layers.push_back(l);
	}
	{
		td::Layer c = td::NewLayer(d, td::LayerType::Timer);
		c.id = "clock";
		c.name = S(QString::fromUtf8("Часы"));
		c.text = "{clock}";
		c.size = ch * 0.045;
		c.Set(td::Prop::W, cw * 0.15);
		c.Set(td::Prop::H, ch * 0.07);
		c.Set(td::Prop::X, cw * 0.95 - cw * 0.075 - cw * 0.09);
		c.Set(td::Prop::Y, ch * 0.05 + cw * 0.0375);
		c.shadow = true;
		d.layers.push_back(c);
	}
	{
		td::Layer t = td::NewLayer(d, td::LayerType::Text);
		t.id = "ticker";
		t.name = S(QString::fromUtf8("Строка"));
		t.text = S(QString::fromUtf8("Тікелей эфир · Прямой эфир · Алматы"));
		t.size = ch * 0.04;
		t.Set(td::Prop::W, cw * 0.6);
		t.Set(td::Prop::H, ch * 0.06);
		t.Set(td::Prop::AnchorX, 0);
		t.Set(td::Prop::X, cw * 0.05);
		t.Set(td::Prop::Y, ch * 0.08);
		t.in.preset = (int)td::Preset::TypeLetters;
		t.in.dur = 0.8;
		t.outline = true;
		t.outlineW = 2;
		d.layers.push_back(t);
		/* own key frames: a small sway in the Hold */
		td::Layer &l = d.layers.back();
		td::SetKey(l, td::Prop::Rotation, d.inEnd, 0.0);
		td::SetKey(l, td::Prop::Rotation, d.inEnd + 0.6, -3.0, td::Ease::BackOut);
		td::SetKey(l, td::Prop::Rotation, d.inEnd + 1.4, 0.0);
	}
	td::RegenerateAll(d);
	d.data.columns = {S(QString::fromUtf8("Имя")), S(QString::fromUtf8("Должность"))};
	d.data.rows = {{S(QString::fromUtf8("Анна Иванова")), S(QString::fromUtf8("Режиссёр"))},
		       {S(QString::fromUtf8("Ерлан Сапаров")), S(QString::fromUtf8("Оператор"))},
		       {S(QString::fromUtf8("Әсел Қанатқызы")), S(QString::fromUtf8("Продюсер"))}};
	struct View {
		const char *tag;
		const char *layer;
		int tab;
	};
	for (const View &v : {View{"titledesigner", "title_text", 0}, View{"titledesigner_anim", "title", 1}, View{"titledesigner_data", "ticker", 2}}) {
		OBSDataAutoRelease s = obs_data_create();
		myobs::TitleWriteDocument(s, d);
		OBSSourceAutoRelease src = obs_source_create_private(myobs::kTitleSourceId, "Title Designer demo", s);
		if (!src)
			continue;
		auto *dlg = new TitleEditor(src, QString::fromUtf8("Титр 1"), parent);
		dlg->Own(src);
		dlg->DemoShow(v.layer, v.tab, d.inEnd + 0.3);
		out.push_back({v.tag, dlg});
	}
	return out;
}

} // namespace titlesui
