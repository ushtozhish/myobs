/* Title Designer: the editor of a title document (core/titledoc.hpp) - the window that opens for a «Титр» /
 * «Таймер» input (titlesui::TitleEditor).
 *
 *  ┌ tool bar: style gallery (StyleGallery: ready titles with pictures), templates, open / save «.myobstitle»,
 *  │           + layer, animation of the whole title (motion presets), undo / redo; align / distribute, zoom,
 *  │           background, safe areas
 *  ├ layers (order, groups, visible, locked) │ the picture (drag, handles, rotation, safe areas) │ tabs:
 *  │                                         │                                                 │ Layer / Animation /
 *  │                                         │                                                 │ Data / Title
 *  └ time line: phases In / Hold / Out (markers), tracks of key frames (diamonds), play In / Out
 *
 * The window edits a copy: a private «Титр» source shows it at the time line's time (TitleScrub) or plays it
 * (TitlePreviewPlay); «Применить» / «OK» put the document into the input (on air it changes at once),
 * «Отмена» puts back what the input had. A title made before the designer is converted on opening (it
 * looks the same) and keeps its old form until «OK».
 * Undo / redo: the document as JSON before every change (Ctrl+Z, Ctrl+Y / Ctrl+Shift+Z).
 * 3D layers (RotX / RotY / Z, or in a 3D group): outlined and hit through td::CanvasHomography (the quad as seen),
 * no size / turn handles (the «Layer» tab's knobs). Keys: Ctrl+C / X / V layers (also between titles; on the
 * time line: key frames), Ctrl+A, Ctrl+G / Ctrl+Shift+G, Ctrl+] / Ctrl+[, Ctrl+0 / Ctrl+1, F2 (the text), Esc.
 * The window's size, panels and player options are kept (QSettings «titles/designer/...»). */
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
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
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
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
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
	/* the runtime sizes of the boxes that follow their text */
	std::map<std::string, std::pair<double, double>> Sizes() const
	{
		std::map<std::string, std::pair<double, double>> sizes;
		for (const auto &kv : fitSizes) {
			const int k = doc.Find(kv.first);
			if (k >= 0 && !doc.layers[k].fitIds.empty())
				sizes[kv.first] = kv.second;
		}
		return sizes;
	}
	/* the layer's box -> document units, through its groups */
	td::Affine Matrix(int i) const
	{
		const auto sizes = Sizes();
		return td::CanvasMatrix(doc, i, time, &sizes);
	}
	/* 3D: the layer or one of its groups is turned in space / moved in depth (now) */
	bool Is3D(int i) const
	{
		for (int k = i, n = 0; k >= 0 && k < (int)doc.layers.size() && n < 32; n++) {
			if (td::Has3D(td::Values(doc.layers[k], time)))
				return true;
			k = doc.layers[k].parent.empty() ? -1 : doc.Find(doc.layers[k].parent);
		}
		return false;
	}
	/* the layer's box -> document units with 3D (perspective) */
	td::Homography Homo(int i) const
	{
		const auto sizes = Sizes();
		return td::CanvasHomography(doc, i, time, &sizes);
	}
	/* a point of the layer's box -> document units (3D: as seen in perspective); false: behind the viewer */
	bool MapPoint(int i, double x, double y, double &ox, double &oy) const
	{
		if (Is3D(i))
			return Homo(i).Map(x, y, ox, oy);
		Matrix(i).Map(x, y, ox, oy);
		return true;
	}
	/* the four corners of the layer's box in document units; false: a corner is behind the viewer */
	bool Corners(int i, QPointF out[4]) const
	{
		const auto v = Vals(i);
		const double W = v[(int)td::Prop::W], H = v[(int)td::Prop::H];
		const double cx[4] = {0, W, W, 0}, cy[4] = {0, 0, H, H};
		bool ok = true;
		if (Is3D(i)) {
			const td::Homography h = Homo(i);
			for (int k = 0; k < 4; k++) {
				double x = 0, y = 0;
				ok = h.Map(cx[k], cy[k], x, y) && ok;
				out[k] = QPointF(x, y);
			}
		} else {
			const td::Affine m = Matrix(i);
			for (int k = 0; k < 4; k++) {
				double x, y;
				m.Map(cx[k], cy[k], x, y);
				out[k] = QPointF(x, y);
			}
		}
		return ok;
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
		QPointF c[4];
		Corners(i, c);
		double x0 = c[0].x(), x1 = x0, y0 = c[0].y(), y1 = y0;
		for (int k = 1; k < 4; k++) {
			x0 = std::min(x0, c[k].x());
			x1 = std::max(x1, c[k].x());
			y0 = std::min(y0, c[k].y());
			y1 = std::max(y1, c[k].y());
		}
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
	QScrollArea *scroll = nullptr;                      /* the scroll area around (middle button: move the picture) */
	std::function<void(double, QPointF)> onZoom;        /* Ctrl + wheel: the new zoom, the point under the mouse */
	std::function<void()> onFit;                        /* right click on an empty place of a zoomed picture */
	std::function<void(int, const QPoint &)> onMenu;    /* right click: the layer (-1: none), where */
	std::function<void(int)> onEditText;                /* double click on a text layer */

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
		/* the box as seen (3D: the projected quad) */
		auto quad = [&](int i) {
			QPointF c[4];
			st_->Corners(i, c);
			QPolygonF q;
			for (const QPointF &p : c) {
				double x, y;
				dw.Map(p.x(), p.y(), x, y);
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
				double dx = 0, dy = 0, ax = 0, ay = 0;
				if (st_->MapPoint(i, v[(int)td::Prop::AnchorX] / 100.0 * v[(int)td::Prop::W], v[(int)td::Prop::AnchorY] / 100.0 * v[(int)td::Prop::H], dx, dy)) {
					dw.Map(dx, dy, ax, ay);
					g.setPen(QPen(QColor("#ff9f1a"), 1.5));
					g.drawLine(QPointF(ax - 6, ay), QPointF(ax + 6, ay));
					g.drawLine(QPointF(ax, ay - 6), QPointF(ax, ay + 6));
				}
				/* 3D: no size / turn handles (the box is seen in perspective): say how it is changed */
				if (st_->Is3D(i)) {
					const QString msg = QCoreApplication::translate("Titles", "3D layer: drag moves it (X / Y); size and turns — the «Layer» tab");
					const QRectF tr(r.x() + 6, r.y() + 6, std::max(60.0, r.width() - 12), g.fontMetrics().height() * 2.5);
					const QRectF br = g.fontMetrics().boundingRect(tr.toRect(), Qt::TextWordWrap, msg);
					g.setPen(Qt::NoPen);
					g.setBrush(QColor(0, 0, 0, 160));
					g.drawRect(br.adjusted(-4, -2, 4, 2));
					g.setPen(QColor("#ffd23f"));
					g.drawText(tr, Qt::TextWordWrap, msg);
				}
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
		if (st_->Is3D(i)) /* seen in perspective: sized and turned with the «Layer» tab's knobs */
			return out;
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
			double x = -1, y = -1;
			if (st_->Is3D(i)) { /* the point through the inverse of the perspective */
				if (!(td::Homography::From(dw) * st_->Homo(i)).Inverse().Map(p.x(), p.y(), x, y))
					continue;
			} else {
				(dw * st_->Matrix(i)).Inverse().Map(p.x(), p.y(), x, y);
			}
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
		if (e->button() == Qt::MiddleButton) { /* held: the picture moves (when it is larger than the window) */
			if (scroll) {
				mode_ = Mode::Pan;
				panGlobal_ = e->globalPosition();
				panH_ = scroll->horizontalScrollBar()->value();
				panV_ = scroll->verticalScrollBar()->value();
				setCursor(Qt::ClosedHandCursor);
			}
			return;
		}
		if (e->button() == Qt::RightButton) {
			const int hit = HitLayer(pressPos_, e->modifiers() & Qt::AltModifier);
			if (hit >= 0) {
				if (!st_->IsSel(st_->doc.layers[hit].id)) {
					st_->Select(st_->doc.layers[hit].id);
					st_->Changed(DesignState::Selection);
				}
				if (onMenu)
					onMenu(hit, e->globalPosition().toPoint());
			} else if (zoom > 0.0 && onFit) { /* the program's rule: right click = back to the default (the whole picture) */
				onFit();
			} else if (onMenu) {
				onMenu(-1, e->globalPosition().toPoint());
			}
			return;
		}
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
		if (mode_ == Mode::Pan) {
			const QPointF d = e->globalPosition() - panGlobal_;
			scroll->horizontalScrollBar()->setValue(panH_ - (int)std::lround(d.x()));
			scroll->verticalScrollBar()->setValue(panV_ - (int)std::lround(d.y()));
			return;
		}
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
			DoMove(shift, !(e->modifiers() & Qt::AltModifier));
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
		case Mode::Pan:
		case Mode::None:
			break;
		}
	}
	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (mode_ == Mode::Pan) {
			mode_ = Mode::None;
			setCursor(Qt::ArrowCursor);
			return;
		}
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
		if (e->modifiers() & Qt::ControlModifier) { /* zoom at the mouse */
			const int dy = e->angleDelta().y();
			if (dy != 0) {
				const double z = Scale() * (dy > 0 ? 1.15 : 1 / 1.15);
				if (onZoom)
					onZoom(std::clamp(z, 0.05, 8.0), e->position());
			}
			e->accept();
			return;
		}
		QWidget::wheelEvent(e);
	}
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		/* a text: its text field gets the focus (typed at once); a group: the layer under the mouse inside it */
		if (e->button() != Qt::LeftButton)
			return;
		const int hit = HitLayer(e->position(), false);
		if (hit < 0)
			return;
		st_->Select(st_->doc.layers[hit].id);
		st_->Changed(DesignState::Selection);
		if (td::IsTextLayer(st_->doc.layers[hit].type) && onEditText)
			onEditText(hit);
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
		case Qt::Key_Escape:
			if (!st_->sel.empty()) {
				st_->sel.clear();
				st_->Changed(DesignState::Selection);
				update();
				return;
			}
			QWidget::keyPressEvent(e);
			return;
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
	enum class Mode { None, Move, Resize, Rotate, Band, Pan };
	struct Start {
		std::string id;
		std::array<double, td::kProps> v{};
		QRectF wb; /* its bounds on the widget when the drag began (3D: of the projected quad) */
	};
	void Begin()
	{
		starts_.clear();
		const td::Affine dw = DocToWidget();
		for (const std::string &id : st_->sel) {
			const int i = st_->Index(id);
			if (i < 0 || st_->Locked(i))
				continue;
			const QRectF b = st_->Bounds(i);
			double x0, y0, x1, y1;
			dw.Map(b.left(), b.top(), x0, y0);
			dw.Map(b.right(), b.bottom(), x1, y1);
			starts_.push_back({id, st_->Vals(i), QRectF(QPointF(x0, y0), QPointF(x1, y1)).normalized()});
		}
	}
	/* parent (document units) -> widget px of a layer */
	td::Affine ParentToWidget(int i) const { return DocToWidget() * st_->ParentMatrix(i); }

	void DoMove(bool lock, bool snapOn = true)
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
		/* snapping of the main layer's edges / centre to the canvas, the safe areas and the other layers
		 * (Alt held: no snapping) */
		if (!starts_.empty() && snapOn) {
			const int i = st_->Index(starts_.front().id);
			if (i >= 0) {
				const td::Affine dw = DocToWidget();
				const QRectF &wb = starts_.front().wb;
				const double l = wb.left() + dx, r = wb.right() + dx;
				const double t = wb.top() + dy, b = wb.bottom() + dy;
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
	QPointF panGlobal_;
	int panH_ = 0, panV_ = 0;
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
/* the style gallery: ready titles by category, each with its picture                              */

/* pictures of the styles, made once per session (key: style @ canvas size) */
inline std::map<QString, QImage> &StyleThumbCache()
{
	static std::map<QString, QImage> cache;
	return cache;
}

/* a 3D motion or a turn in space somewhere in the document */
inline bool DocIs3D(const td::Doc &d)
{
	for (const td::Layer &l : d.layers) {
		if (td::PresetIs3D((td::Preset)l.in.preset) || td::PresetIs3D((td::Preset)l.out.preset) || td::Has3D(l.v))
			return true;
		const td::LoopPreset lp = (td::LoopPreset)l.loop.preset;
		if (lp == td::LoopPreset::Swing3D || lp == td::LoopPreset::Float3D || lp == td::LoopPreset::Turn3D)
			return true;
	}
	return false;
}

class StyleGallery : public QDialog {
public:
	StyleGallery(uint32_t cw, uint32_t ch, QWidget *parent) : QDialog(parent), cw_(std::max(16u, cw)), ch_(std::max(9u, ch))
	{
		setObjectName("titleStyleGallery");
		setWindowTitle(TT("Style gallery"));
		setWindowFlag(Qt::WindowMaximizeButtonHint, true);
		tw_ = 240;
		th_ = std::clamp((int)std::lround(tw_ * (double)ch_ / cw_), 60, 240);
		Collect();

		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(8, 8, 8, 8);
		root->setSpacing(6);
		auto *top = new QHBoxLayout();
		top->addWidget(new QLabel(TT("Find:"), this));
		search_ = new QLineEdit(this);
		search_->setObjectName("titleStyleSearch");
		search_->setPlaceholderText(TT("a word of the name: news, timer, 3D…"));
		search_->setClearButtonEnabled(true);
		top->addWidget(search_, 1);
		root->addLayout(top);

		auto *split = new QSplitter(Qt::Horizontal, this);
		split->setChildrenCollapsible(false);
		cats_ = new QListWidget(split);
		cats_->setObjectName("titleStyleCategories");
		cats_->setMinimumWidth(180);
		cats_->setWordWrap(true);
		auto addCat = [this](const QString &text, const QString &key) {
			auto *it = new QListWidgetItem(text, cats_);
			it->setData(Qt::UserRole, key);
		};
		addCat(TT("All styles"), "*");
		std::vector<std::string> seen;
		for (const td::StyleInfo &s : td::Styles())
			if (std::find(seen.begin(), seen.end(), s.category) == seen.end()) {
				seen.push_back(s.category);
				addCat(TT(s.category), QString::fromUtf8(s.category));
			}
		addCat(TT("3D (all with depth and turns)"), "#3d");
		addCat(TT("Classic templates"), "#classic");
		addCat(TT("My templates"), "#mine");
		list_ = new QListWidget(split);
		list_->setObjectName("titleStyleList");
		list_->setViewMode(QListView::IconMode);
		list_->setIconSize(QSize(tw_, th_));
		list_->setResizeMode(QListView::Adjust);
		list_->setMovement(QListView::Static);
		list_->setWordWrap(true);
		list_->setSpacing(6);
		list_->setUniformItemSizes(true);
		list_->setGridSize(QSize(tw_ + 20, th_ + fontMetrics().lineSpacing() * 3 + 14));
		list_->setSelectionMode(QAbstractItemView::SingleSelection);
		list_->setMinimumWidth(tw_ * 2 + 80);
		for (size_t i = 0; i < entries_.size(); i++) {
			const Entry &e = entries_[i];
			auto *it = new QListWidgetItem(QIcon(QPixmap::fromImage(Thumb(i))), e.name, list_);
			it->setData(Qt::UserRole, (int)i);
			it->setTextAlignment(Qt::AlignHCenter | Qt::AlignTop);
			it->setToolTip(e.name + "\n" + e.catName + (e.is3D ? "\n" + TT("3D motion") : QString()) + "\n" +
				       TT("Double click — use it"));
		}
		split->addWidget(cats_);
		split->addWidget(list_);
		split->setStretchFactor(0, 0);
		split->setStretchFactor(1, 1);
		root->addWidget(split, 1);

		auto *hint = new QLabel(TT("Double click or «Use» — the title becomes this style. Texts of fields with the same name (Name, Position…) stay; Ctrl+Z in the designer brings back what was."), this);
		hint->setWordWrap(true);
		root->addWidget(hint);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
		use_ = bb->button(QDialogButtonBox::Ok);
		use_->setText(TT("Use"));
		use_->setEnabled(false);
		connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
		root->addWidget(bb);

		connect(cats_, &QListWidget::currentRowChanged, this, [this]() { Filter(); });
		connect(search_, &QLineEdit::textChanged, this, [this]() { Filter(); });
		connect(list_, &QListWidget::itemSelectionChanged, this, [this]() { use_->setEnabled(!list_->selectedItems().isEmpty()); });
		connect(list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *it) {
			list_->setCurrentItem(it);
			accept();
		});
		QSettings s;
		cats_->setCurrentRow(std::clamp(s.value("titles/gallery/category", 0).toInt(), 0, cats_->count() - 1));
		const QByteArray geo = s.value("titles/gallery/geometry").toByteArray();
		resize(1100, 760);
		if (!geo.isEmpty())
			restoreGeometry(geo);
		Filter();
		QTimer::singleShot(0, this, [this]() { Pump(); });
	}
	~StyleGallery() override
	{
		for (auto &f : inflight_)
			obs_source_release(f.second);
		inflight_.clear();
	}
	/* the chosen style's document; false: none */
	bool Chosen(td::Doc &out) const
	{
		const QListWidgetItem *it = list_->currentItem();
		if (!it || !it->isSelected())
			return false;
		const int i = it->data(Qt::UserRole).toInt();
		if (i < 0 || i >= (int)entries_.size())
			return false;
		out = entries_[i].doc;
		return true;
	}
	void done(int r) override
	{
		QSettings s;
		s.setValue("titles/gallery/category", cats_->currentRow());
		s.setValue("titles/gallery/geometry", saveGeometry());
		QDialog::done(r);
	}

private:
	struct Entry {
		QString key, name, cat, catName;
		td::Doc doc;
		bool is3D = false;
	};
	void Collect()
	{
		const QString size = QString("@%1x%2").arg(cw_).arg(ch_);
		for (const td::StyleInfo &s : td::Styles()) {
			Entry e;
			if (!td::StyleDoc(s.id, cw_, ch_, e.doc))
				continue;
			e.key = "style:" + QString::fromUtf8(s.id) + size;
			e.name = TT(s.name);
			e.cat = QString::fromUtf8(s.category);
			e.catName = TT(s.category);
			e.is3D = DocIs3D(e.doc);
			entries_.push_back(e);
		}
		for (const myobs::TitleTemplate &t : myobs::TitleTemplates()) {
			Entry e;
			e.doc = td::BuiltinTemplate(t.id, cw_, ch_);
			e.key = "classic:" + QString::fromUtf8(t.id) + size;
			e.name = TT(t.name);
			e.cat = "#classic";
			e.catName = TT("Classic templates");
			e.is3D = DocIs3D(e.doc);
			entries_.push_back(e);
		}
		const QString dir = TemplateFolder();
		for (const QFileInfo &fi : QDir(dir).entryInfoList({"*.myobstitle"}, QDir::Files, QDir::Name)) {
			QFile f(fi.absoluteFilePath());
			Entry e;
			if (!f.open(QIODevice::ReadOnly) || !td::FromJson(f.readAll().toStdString(), e.doc))
				continue;
			e.doc.tpl = S(fi.completeBaseName());
			if (e.doc.projectSize) {
				e.doc.w = (int)cw_;
				e.doc.h = (int)ch_;
			}
			e.key = "file:" + fi.absoluteFilePath() + "#" + QString::number(fi.lastModified().toMSecsSinceEpoch()) + size;
			e.name = fi.completeBaseName();
			e.cat = "#mine";
			e.catName = TT("My templates");
			e.is3D = DocIs3D(e.doc);
			entries_.push_back(e);
		}
	}
	/* the picture: rendered (cache) or a quick sketch of the boxes until it is */
	QImage Thumb(size_t i) const
	{
		auto it = StyleThumbCache().find(entries_[i].key);
		if (it != StyleThumbCache().end())
			return it->second;
		const qreal dpr = devicePixelRatioF();
		QImage img((int)(tw_ * dpr), (int)(th_ * dpr), QImage::Format_ARGB32_Premultiplied);
		img.setDevicePixelRatio(dpr);
		img.fill(QColor("#2b3033"));
		QPainter g(&img);
		g.setRenderHint(QPainter::Antialiasing, true);
		const td::Doc &d = entries_[i].doc;
		const double k = std::min((double)tw_ / std::max(16, d.w), (double)th_ / std::max(16, d.h));
		for (int li : td::DrawOrder(d)) {
			const td::Layer &l = d.layers[li];
			if (!l.visible || l.type == td::LayerType::Group)
				continue;
			const td::Affine m = td::CanvasMatrix(d, li, d.inEnd);
			const auto v = td::Values(l, d.inEnd);
			const double W = v[(int)td::Prop::W], H = v[(int)td::Prop::H];
			QPolygonF q;
			for (auto c : {std::pair<double, double>{0, 0}, {W, 0}, {W, H}, {0, H}}) {
				double x, y;
				m.Map(c.first, c.second, x, y);
				q << QPointF(x * k, y * k);
			}
			QColor col = Abgr(l.fill);
			col.setAlphaF(col.alphaF() * std::clamp(v[(int)td::Prop::Opacity] / 100.0, 0.0, 1.0));
			if (td::IsTextLayer(l.type)) {
				QFont f(Q(l.font));
				f.setPixelSize(std::max(4, (int)std::lround(l.size * k)));
				f.setBold(l.bold);
				g.setFont(f);
				g.setPen(col);
				const QRectF br = q.boundingRect();
				QString text = Q(l.text);
				text.replace("{timer}", "05:00").replace("{clock}", "12:00");
				g.drawText(br, (l.align == 1 ? Qt::AlignHCenter : l.align == 2 ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter | Qt::TextWordWrap,
					   l.caps ? text.toUpper() : text);
			} else if (l.type == td::LayerType::Image || l.type == td::LayerType::Logo) {
				g.setPen(QPen(QColor(255, 255, 255, 90), 1, Qt::DashLine));
				g.setBrush(Qt::NoBrush);
				g.drawPolygon(q);
			} else {
				g.setPen(Qt::NoPen);
				g.setBrush(col);
				if (l.type == td::LayerType::Ellipse)
					g.drawEllipse(q.boundingRect());
				else
					g.drawPolygon(q);
			}
		}
		return img;
	}
	void Filter()
	{
		const QString key = cats_->currentItem() ? cats_->currentItem()->data(Qt::UserRole).toString() : QString("*");
		const QString word = search_->text().trimmed();
		for (int r = 0; r < list_->count(); r++) {
			QListWidgetItem *it = list_->item(r);
			const int i = it->data(Qt::UserRole).toInt();
			const Entry &e = entries_[i];
			bool show = key == "*" || (key == "#3d" ? e.is3D : e.cat == key);
			if (show && !word.isEmpty())
				show = e.name.contains(word, Qt::CaseInsensitive) || e.catName.contains(word, Qt::CaseInsensitive) ||
				       (e.is3D && word.compare("3D", Qt::CaseInsensitive) == 0);
			it->setHidden(!show);
		}
	}
	/* real pictures: a few private titles at a time, shown at the end of their In after a few frames */
	void Pump()
	{
		if (!inflight_.empty())
			return;
		std::vector<int> todo;
		for (int pass = 0; pass < 2 && todo.size() < 6; pass++) /* the shown ones first */
			for (int r = 0; r < list_->count() && todo.size() < 6; r++) {
				QListWidgetItem *it = list_->item(r);
				const int i = it->data(Qt::UserRole).toInt();
				if ((pass == 0) == it->isHidden() || StyleThumbCache().count(entries_[i].key) || std::find(todo.begin(), todo.end(), i) != todo.end())
					continue;
				todo.push_back(i);
			}
		if (todo.empty())
			return;
		for (int i : todo) {
			const td::Doc &d = entries_[i].doc;
			double t = d.inEnd;
			for (const td::Layer &l : d.layers) /* a ticker / credits: a moment into its run */
				if (l.loop.preset == (int)td::LoopPreset::Crawl || l.loop.preset == (int)td::LoopPreset::Roll)
					t = std::max(t, d.inEnd + l.loop.dur * 0.35);
			OBSDataAutoRelease s = obs_data_create();
			myobs::TitleWriteDocument(s, d);
			obs_source_t *src = obs_source_create_private(myobs::kTitleSourceId, "title style picture", s);
			if (!src) {
				StyleThumbCache()[entries_[i].key] = Thumb(i); /* no title source: the sketch stays */
				continue;
			}
			myobs::TitleScrub(src, t);
			inflight_.push_back({i, src});
		}
		if (inflight_.empty())
			return;
		/* the source draws after its first ticks (texts, pictures) */
		QTimer::singleShot(450, this, [this]() { Finish(); });
	}
	void Finish()
	{
		const qreal dpr = devicePixelRatioF();
		for (auto &f : inflight_) {
			QImage img = Picture(f.second, (int)(tw_ * dpr), (int)(th_ * dpr));
			img.setDevicePixelRatio(dpr);
			StyleThumbCache()[entries_[f.first].key] = img;
			for (int r = 0; r < list_->count(); r++)
				if (list_->item(r)->data(Qt::UserRole).toInt() == f.first)
					list_->item(r)->setIcon(QIcon(QPixmap::fromImage(img)));
			obs_source_release(f.second);
		}
		inflight_.clear();
		QTimer::singleShot(0, this, [this]() { Pump(); });
	}

	uint32_t cw_, ch_;
	int tw_ = 240, th_ = 135;
	std::vector<Entry> entries_;
	std::vector<std::pair<int, obs_source_t *>> inflight_;
	QListWidget *cats_ = nullptr, *list_ = nullptr;
	QLineEdit *search_ = nullptr;
	QPushButton *use_ = nullptr;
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
		unapplied_ = false;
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
		demo_ = true; /* the screenshots: the operator's window sizes are not used / kept */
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
	void done(int r) override
	{
		SaveUi();
		QDialog::done(r);
	}

protected:
	/* the window as the operator left it last time: size, panels, tab, options of the picture and the player */
	void showEvent(QShowEvent *e) override
	{
		QDialog::showEvent(e);
		if (uiRestored_ || demo_)
			return;
		uiRestored_ = true;
		QSettings s;
		const QByteArray geo = s.value("titles/designer/geometry").toByteArray();
		if (!geo.isEmpty())
			restoreGeometry(geo);
		const QByteArray hs = s.value("titles/designer/hsplit").toByteArray(), vs = s.value("titles/designer/vsplit").toByteArray();
		if (!hs.isEmpty())
			hsplit_->restoreState(hs);
		if (!vs.isEmpty())
			vsplit_->restoreState(vs);
		safeBox_->setChecked(s.value("titles/designer/safe", true).toBool());
		bgBox_->setCurrentIndex(std::clamp(s.value("titles/designer/background", 0).toInt(), 0, bgBox_->count() - 1));
		holdSec_->setValue(s.value("titles/designer/hold", 2.0).toDouble());
		repeat_->setChecked(s.value("titles/designer/repeat", false).toBool());
		motionStagger_ = std::clamp(s.value("titles/designer/stagger", 0.08).toDouble(), 0.0, 0.5);
		motionLast_ = s.value("titles/designer/motion", "fade").toString();
		RebuildPropsLater(); /* the «Animation» tab shows the remembered motion */
	}

private:
	void SaveUi()
	{
		if (demo_ || !uiRestored_)
			return;
		QSettings s;
		s.setValue("titles/designer/geometry", saveGeometry());
		s.setValue("titles/designer/hsplit", hsplit_->saveState());
		s.setValue("titles/designer/vsplit", vsplit_->saveState());
		s.setValue("titles/designer/safe", safeBox_->isChecked());
		s.setValue("titles/designer/background", bgBox_->currentIndex());
		s.setValue("titles/designer/hold", holdSec_->value());
		s.setValue("titles/designer/repeat", repeat_->isChecked());
		s.setValue("titles/designer/stagger", motionStagger_);
		s.setValue("titles/designer/motion", motionLast_);
	}

public:
	void reject() override
	{
		/* changes not applied: asked first (Esc, «Cancel» and the window's × must not lose the work by chance) */
		if (unapplied_ && !demo_) {
			QMessageBox q(QMessageBox::Question, TT("Title Designer"), TT("The title has changes that are not applied."), QMessageBox::NoButton, this);
			QPushButton *apply = q.addButton(TT("Apply and close"), QMessageBox::AcceptRole);
			QPushButton *drop = q.addButton(TT("Close without them"), QMessageBox::DestructiveRole);
			QPushButton *stay = q.addButton(TT("Back to the designer"), QMessageBox::RejectRole);
			q.setDefaultButton(stay);
			q.setEscapeButton(stay);
			q.exec();
			if (q.clickedButton() == apply) {
				accept();
				return;
			}
			if (q.clickedButton() != drop)
				return;
		}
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
		vsplit_ = vsplit;
		hsplit_ = hsplit;
		hsplit->addWidget(LayersPanel());
		canvas_ = new DesignCanvas(&st_, nullptr);
		canvasScroll_ = new QScrollArea(hsplit);
		canvasScroll_->setObjectName("titleCanvasScroll");
		canvasScroll_->setWidget(canvas_);
		canvasScroll_->setWidgetResizable(true);
		canvasScroll_->setAlignment(Qt::AlignCenter);
		canvasScroll_->setMinimumWidth(340);
		canvas_->scroll = canvasScroll_;
		canvas_->onZoom = [this](double z, QPointF at) { SetZoom(z, true, at, true); };
		canvas_->onFit = [this]() { SetZoom(0.0); };
		canvas_->onMenu = [this](int layer, const QPoint &at) { LayerMenu(layer, at); };
		canvas_->onEditText = [this](int) { EditText(); };
		canvas_->setToolTip(TT("Click — select (Shift / Ctrl — add), drag — move (snaps to edges, centre, safe areas and other layers; Alt — no snapping; Shift — one axis). "
				       "Arrows — 1 px, Shift + arrows — 10 px. Double click on a text — type it. Ctrl + wheel — zoom at the mouse, middle button held — move the picture, "
				       "right click — the layer's menu (on an empty place of a zoomed picture: the whole picture again). Alt + click — a group."));
		hsplit->addWidget(canvasScroll_);
		tabs_ = new QTabWidget(hsplit);
		tabs_->setObjectName("titleTabs");
		tabs_->setMinimumWidth(520);
		propsScroll_ = Scroller();
		animScroll_ = Scroller();
		tabs_->addTab(propsScroll_, TT("Layer"));
		tabs_->addTab(animScroll_, TT("Animation"));
		tabs_->addTab(Scroll(DataTab()), TT("Data")); /* a short window: it scrolls, nothing squeezed */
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
		/* copy / cut / paste: key frames when the time line has the focus, else layers (also between titles) */
		key(QKeySequence::Copy, [this]() {
			if (timeline_->hasFocus())
				timeline_->CopyKeys();
			else
				CopyLayers();
		});
		key(QKeySequence::Cut, [this]() {
			if (timeline_->hasFocus())
				return;
			if (CopyLayers())
				DeleteLayers();
		});
		key(QKeySequence::Paste, [this]() {
			if (timeline_->hasFocus())
				timeline_->PasteKeys();
			else
				PasteLayers();
		});
		key(QKeySequence::SelectAll, [this]() { SelectAll(); });
		key(QKeySequence(Qt::CTRL | Qt::Key_G), [this]() { GroupLayers(); });
		key(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_G), [this]() { Ungroup(); });
		key(QKeySequence(Qt::CTRL | Qt::Key_BracketRight), [this]() { MoveLayers(+1); });
		key(QKeySequence(Qt::CTRL | Qt::Key_BracketLeft), [this]() { MoveLayers(-1); });
		key(QKeySequence(Qt::CTRL | Qt::Key_0), [this]() { SetZoom(0.0); });
		key(QKeySequence(Qt::CTRL | Qt::Key_1), [this]() { SetZoom(1.0); });
		key(QKeySequence(Qt::CTRL | Qt::Key_Equal), [this]() { SetZoom(std::min(8.0, canvas_->Scale() * 1.25)); });
		key(QKeySequence(Qt::CTRL | Qt::Key_Plus), [this]() { SetZoom(std::min(8.0, canvas_->Scale() * 1.25)); });
		key(QKeySequence(Qt::CTRL | Qt::Key_Minus), [this]() { SetZoom(std::max(0.05, canvas_->Scale() / 1.25)); });
		key(QKeySequence(Qt::Key_F2), [this]() {
			if (layers_->hasFocus() && layers_->currentItem())
				layers_->editItem(layers_->currentItem(), 0); /* the list: rename */
			else
				EditText();
		});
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
		/* two rows: what the title is (styles, templates, layers, animation, undo), then how it is placed and seen */
		auto *rows = new QVBoxLayout();
		rows->setSpacing(4);
		auto *top = new QHBoxLayout();
		top->setSpacing(4);
		rows->addLayout(top);
		auto *gallery = Button(TT("Style gallery…"), TT("Ready titles with pictures, by category: lower thirds, news, full screen, timers, social, 3D, classic and your own templates"));
		gallery->setObjectName("titleGalleryBtn");
		connect(gallery, &QPushButton::clicked, this, [this]() { OpenGallery(); });
		top->addWidget(gallery);
		auto *tpl = Button(TT("Templates ▾"), TT("Ready titles and your own saved ones; open / save a «.myobstitle» file"));
		connect(tpl, &QPushButton::clicked, this, [this, tpl]() { TemplatesMenu(tpl->mapToGlobal(QPoint(0, tpl->height()))); });
		top->addWidget(tpl);
		auto *add = Button(TT("+ Layer ▾"), TT("A new layer: text, rectangle, ellipse, line, picture, logo, timer / clock, group"));
		connect(add, &QPushButton::clicked, this, [this, add]() { AddMenu(add->mapToGlobal(QPoint(0, add->height()))); });
		top->addWidget(add);
		auto *motion = Button(TT("Animate the title ▾"), TT("A ready In / Out for all layers at once (or the selected ones), one after another; it plays at once"));
		motion->setObjectName("titleMotionBtn");
		connect(motion, &QPushButton::clicked, this, [this, motion]() { MotionMenu(motion->mapToGlobal(QPoint(0, motion->height()))); });
		top->addWidget(motion);
		top->addSpacing(10);
		undoBtn_ = Button(TT("Undo"), TT("Undo the last change (Ctrl+Z)"));
		redoBtn_ = Button(TT("Redo"), TT("Redo (Ctrl+Y, Ctrl+Shift+Z)"));
		connect(undoBtn_, &QPushButton::clicked, this, [this]() { Undo(); });
		connect(redoBtn_, &QPushButton::clicked, this, [this]() { Redo(); });
		top->addWidget(undoBtn_);
		top->addWidget(redoBtn_);
		top->addStretch(1);
		auto *bar = new QHBoxLayout();
		bar->setSpacing(4);
		rows->addLayout(bar);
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
		zoomBox_->setToolTip(TT("The picture's size. Ctrl + wheel on the picture — zoom at the mouse, middle button held — move it; Ctrl+0 — fit, Ctrl+1 — 100 %, right click on an empty place — fit"));
		connect(zoomBox_, &QComboBox::currentIndexChanged, this, [this]() {
			const double z = zoomBox_->currentData().toDouble();
			if (z >= 0.0)
				SetZoom(z, false);
		});
		bar->addWidget(zoomBox_);
		bar->addWidget(new QLabel(TT("Background"), this));
		bgBox_ = new QComboBox(this);
		connect(bgBox_, &QComboBox::currentIndexChanged, this, [this]() { dirty_ = true; });
		bgBox_->addItem(TT("Checkerboard"));
		bgBox_->addItem(TT("Program"));
		bgBox_->setToolTip(TT("What is under the title in the picture"));
		bar->addWidget(bgBox_);
		auto *safe = new QCheckBox(TT("Safe areas"), this);
		safeBox_ = safe;
		safe->setChecked(true);
		safe->setToolTip(TT("Dashed frames: 90 % (action safe) and 80 % (title safe) of the picture, the centre lines"));
		connect(safe, &QCheckBox::toggled, this, [this](bool on) {
			canvas_->safeAreas = on;
			canvas_->update();
		});
		bar->addWidget(safe);
		return rows;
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
		layers_->setContextMenuPolicy(Qt::CustomContextMenu);
		layers_->setToolTip(TT("Double click / F2 — rename; right click — the layer's menu; Ctrl / Shift + click — several"));
		connect(layers_, &QWidget::customContextMenuRequested, this, [this](const QPoint &p) {
			QTreeWidgetItem *it = layers_->itemAt(p);
			const int i = it ? st_.Index(S(it->data(0, Qt::UserRole).toString())) : -1;
			LayerMenu(i, layers_->viewport()->mapToGlobal(p));
		});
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
		auto *out = Button(TT("Play Out ▶"), TT("Plays the Out from the Hold, as when the title leaves the air (stopped: In first, then at once the Out)"));
		auto *cycle = Button(TT("▶ In → Hold → Out"), TT("The whole life of the title on air: In, the Hold for the seconds on the right, then Out (with «Repeat»: again and again)"));
		cycle->setObjectName("titlePlayCycle");
		auto *stop = Button(TT("■ Stop"), TT("Stops; the picture shows the play head's time again"));
		connect(playIn_, &QPushButton::clicked, this, [this]() { PlayFrom(0); });
		connect(out, &QPushButton::clicked, this, [this]() {
			if (!myobsPlaying_) {
				PlayFrom(1);
				return;
			}
			playMode_ = 1;
			outSent_ = true;
			myobs::TitleShow(preview_, false);
		});
		connect(cycle, &QPushButton::clicked, this, [this]() { PlayFrom(2); });
		connect(stop, &QPushButton::clicked, this, [this]() { Play(false); });
		h->addWidget(playIn_);
		h->addWidget(out);
		h->addWidget(cycle);
		holdSec_ = new QDoubleSpinBox(this);
		holdSec_->setRange(0.0, 60.0);
		holdSec_->setDecimals(1);
		holdSec_->setSingleStep(0.5);
		holdSec_->setValue(2.0);
		holdSec_->setSuffix(TT(" s"));
		holdSec_->setPrefix(TT("Hold "));
		holdSec_->setToolTip(TT("How long «In → Hold → Out» keeps the title standing before its Out (on air: until you take it off)"));
		h->addWidget(holdSec_);
		repeat_ = new QCheckBox(TT("Repeat"), this);
		repeat_->setToolTip(TT("«In → Hold → Out» and «Play Out» start again after the Out (to watch a motion many times while you change it)"));
		h->addWidget(repeat_);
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
		/* a bar of the input's timer (any layer) */
		auto *bar = new QComboBox(w);
		bar->setObjectName("titleTimerBar");
		bar->addItem(TT("off"), 0);
		bar->addItem(TT("time left (full → empty)"), 1);
		bar->addItem(TT("time passed (empty → full)"), 2);
		bar->setCurrentIndex(std::max(0, bar->findData(l->timerBar)));
		bar->setToolTip(TT("The layer becomes a progress bar of the input's timer: it is cut from the right as the countdown runs (settings of the timer: «Title and timer» tab). "
				   "A rectangle under the time, a line, a picture — any layer."));
		f->addRow(RowLabel(TT("Timer bar"), w), bar);
		connect(bar, &QComboBox::currentIndexChanged, this, [this, bar]() {
			const int b = bar->currentData().toInt();
			Style("timer bar", [&](td::Layer &x) { x.timerBar = b; });
		});

		/* text */
		if (td::IsTextLayer(type)) {
			auto *text = new QPlainTextEdit(Q(l->text), w);
			textEdit_ = text;
			text->setFixedHeight(text->fontMetrics().lineSpacing() * 3 + 14);
			text->setToolTip(TT("The text; a new line — Enter. {timer} — the input's timer, {clock} — the time of day. F2 or a double click on the text in the picture — here."));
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
		QFormLayout *zf = nullptr;
		Section(v, w, TT("3D (perspective)"), zf);
		auto *zhint = new QLabel(TT("Turns the layer in space around its anchor point and moves it in depth; ◆ — key frames, as every value. "
					    "How strong the perspective is: «Title and timer» tab → Perspective."), w);
		zhint->setWordWrap(true);
		zf->addRow(zhint);
		PropKnob(zf, w, td::Prop::RotX, TT("Tilt (X axis)"), -360, 360, 1, knobui::Look::Dial);
		PropKnob(zf, w, td::Prop::RotY, TT("Turn (Y axis)"), -360, 360, 1, knobui::Look::Dial);
		PropKnob(zf, w, td::Prop::Z, TT("Depth Z (− nearer, + farther)"), -1500, 10000, 0);
		auto *flat = Button(TT("Reset 3D"), TT("The layer flat again: tilt, turn and depth to 0 (their own key frames go; a 3D motion of the «Animation» tab stays)"), w);
		flat->setObjectName("titleReset3D");
		connect(flat, &QPushButton::clicked, this, [this]() { Reset3D(); });
		zf->addRow("", flat);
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
		WholeTitleMotion(v, w);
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
				for (int p = 0; p < td::kPresets; p++) {
					/* groups: the first ones, the 0.17 motions, the 3D ones */
					if (p == (int)td::Preset::Zoom || (p > 0 && td::PresetIs3D((td::Preset)p) && !td::PresetIs3D((td::Preset)(p - 1))))
						preset->insertSeparator(preset->count());
					preset->addItem(TT(td::PresetName((td::Preset)p, which == 1)), p);
				}
			else
				for (int p = 0; p < td::kLoopPresets; p++) {
					if (p == (int)td::LoopPreset::Crawl)
						preset->insertSeparator(preset->count());
					preset->addItem(TT(td::LoopPresetName((td::LoopPreset)p)), p);
				}
			preset->setMaxVisibleItems(32);
			preset->setCurrentIndex(std::max(0, preset->findData(a.preset)));
			f->addRow(RowLabel(TT("Motion"), w), preset);
			auto set = [this, which](const std::function<void(td::SimpleAnim &)> &fn) {
				Style(QString("anim %1").arg(which), [&](td::Layer &x) { fn(which == 0 ? x.in : which == 1 ? x.out : x.loop); });
			};
			connect(preset, &QComboBox::currentIndexChanged, this, [set, preset]() {
				const int p = preset->currentData().toInt();
				set([p](td::SimpleAnim &x) { x.preset = p; });
			});
			if (which < 2) { /* see it at once */
				auto *see = Button(which == 0 ? TT("▶ See the In") : TT("▶ See the Out"),
						   which == 0 ? TT("Plays the In of the title (and stays)") : TT("Plays the In, then at once the Out"), w);
				connect(see, &QPushButton::clicked, this, [this, which]() { PlayFrom(which == 0 ? 0 : 1); });
				f->addRow("", see);
			}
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
		/* never squeezed below its text (a short window: the table gives way) */
		hint->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
		v->addWidget(hint);
		rows_ = new QTableWidget(w);
		rows_->setMinimumHeight(140);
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
		{
			knobui::Spec ps;
			ps.lo = 200;
			ps.hi = 20000;
			ps.def = 1600;
			ps.dec = 0;
			ps.log = true;
			ps.unit = TT(" px");
			auto *persp = new knobui::Knob(QString(), ps, w, knobui::Look::Slider);
			persp->setObjectName("titlePerspective");
			persp->SetValue(st_.doc.persp);
			persp->SetToolTip(TT("3D: how far the viewer is from the picture. Smaller — a stronger perspective (near edges grow, far ones shrink), larger — flatter. 1600 px — as a usual lens on a 1080 picture."));
			f->addRow(RowLabel(TT("Perspective (viewer distance)"), w), persp);
			persp->onChanged = [this](double x) {
				Snapshot("perspective");
				st_.doc.persp = x;
				OnChanged(DesignState::Values);
			};
			phaseSync_.push_back([this, persp]() {
				if (!persp->NumberField()->hasFocus())
					persp->SetValue(st_.doc.persp);
			});
		}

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

	/* ---- whole title animation (motion presets) ---- */
	void WholeTitleMotion(QVBoxLayout *v, QWidget *w)
	{
		QFormLayout *f = nullptr;
		Section(v, w, TT("Animation of the whole title"), f);
		auto *hint = new QLabel(TT("A ready In and Out for all layers at once, one after another. It fills the «Appearing» and «Leaving» of each layer below — change them after if you like."), w);
		hint->setWordWrap(true);
		f->addRow(hint);
		auto *preset = new QComboBox(w);
		preset->setObjectName("titleMotionPreset");
		for (const td::MotionPreset &m : td::MotionPresets())
			preset->addItem(TT(m.name), QString::fromUtf8(m.id));
		preset->setMaxVisibleItems(24);
		preset->setCurrentIndex(std::max(0, preset->findData(motionLast_)));
		f->addRow(RowLabel(TT("Motion"), w), preset);
		knobui::Spec ss;
		ss.lo = 0.0;
		ss.hi = 0.5;
		ss.def = 0.08;
		ss.dec = 2;
		ss.unit = TT(" s");
		auto *stagger = new knobui::Knob(QString(), ss, w, knobui::Look::Slider);
		stagger->SetValue(motionStagger_);
		stagger->SetToolTip(TT("Each next layer starts this much later (0 — all together)"));
		f->addRow(RowLabel(TT("One after another"), w), stagger);
		stagger->onChanged = [this](double x) { motionStagger_ = x; };
		auto *scope = new QComboBox(w);
		scope->addItem(TT("all layers"), false);
		if (!st_.sel.empty())
			scope->addItem(TT("the selected layers"), true);
		scope->setCurrentIndex(st_.sel.size() > 1 ? 1 : 0);
		f->addRow(RowLabel(TT("To"), w), scope);
		auto *apply = Button(TT("Apply and play"), TT("The motion goes to the layers (Ctrl+Z — back) and the title plays In → Hold → Out once"), w);
		apply->setObjectName("titleMotionApply");
		connect(apply, &QPushButton::clicked, this, [this, preset, scope]() {
			ApplyMotion(S(preset->currentData().toString()), scope->currentData().toBool());
		});
		f->addRow("", apply);
	}
	void MotionMenu(const QPoint &at)
	{
		QMenu m(this);
		QMenu *all = m.addMenu(TT("All layers"));
		QMenu *sel = m.addMenu(TT("The selected layers"));
		sel->setEnabled(!st_.sel.empty());
		for (const td::MotionPreset &p : td::MotionPresets()) {
			const std::string id = p.id;
			all->addAction(TT(p.name), this, [this, id]() { ApplyMotion(id, false); });
			sel->addAction(TT(p.name), this, [this, id]() { ApplyMotion(id, true); });
		}
		m.addSeparator();
		m.addAction(TT("One after another: %1 s… (the «Animation» tab)").arg(motionStagger_, 0, 'f', 2), this, [this]() { tabs_->setCurrentIndex(1); });
		m.exec(at);
	}
	void ApplyMotion(const std::string &id, bool selectedOnly)
	{
		Snapshot("motion preset");
		std::vector<std::string> ids;
		if (selectedOnly)
			ids = st_.sel;
		td::ApplyMotionPreset(st_.doc, id, ids, motionStagger_);
		td::RegenerateAll(st_.doc);
		motionLast_ = Q(id);
		OnChanged(DesignState::Values);
		RebuildPropsLater();
		PlayFrom(2);
	}

	/* ---- the layer's menu (picture and list), copy / paste, order ---- */
	void LayerMenu(int layer, const QPoint &at)
	{
		QMenu m(this);
		td::Layer *cur = st_.Sel();
		if (layer >= 0 && cur) {
			if (td::IsTextLayer(cur->type))
				m.addAction(TT("Edit the text") + "\tF2", this, [this]() { EditText(); });
			m.addAction(TT("Duplicate") + "\tCtrl+D", this, [this]() { Duplicate(); });
			m.addAction(TT("Copy") + "\tCtrl+C", this, [this]() { CopyLayers(); });
			m.addAction(TT("Cut") + "\tCtrl+X", this, [this]() {
				if (CopyLayers())
					DeleteLayers();
			});
		}
		m.addAction(TT("Paste") + "\tCtrl+V", this, [this]() { PasteLayers(); })->setEnabled(ClipboardHasLayers());
		if (layer >= 0 && cur) {
			m.addAction(TT("Delete") + "\tDel", this, [this]() { DeleteLayers(); });
			m.addSeparator();
			m.addAction(TT("Bring forward") + "\tCtrl+]", this, [this]() { MoveLayers(+1); });
			m.addAction(TT("Send backward") + "\tCtrl+[", this, [this]() { MoveLayers(-1); });
			m.addAction(TT("Bring to the front"), this, [this]() { MoveLayersToEnd(+1); });
			m.addAction(TT("Send to the back"), this, [this]() { MoveLayersToEnd(-1); });
			m.addSeparator();
			m.addAction(TT("Put into a group") + "\tCtrl+G", this, [this]() { GroupLayers(); });
			m.addAction(TT("Ungroup") + "\tCtrl+Shift+G", this, [this]() { Ungroup(); })->setEnabled(cur->type == td::LayerType::Group);
			const bool locked = cur->locked, visible = cur->visible;
			m.addAction(locked ? TT("Unlock the layer") : TT("Lock the layer"), this, [this, locked]() {
				Style("lock", [&](td::Layer &x) { x.locked = !locked; }, DesignState::Values | DesignState::Structure);
			});
			m.addAction(visible ? TT("Hide the layer") : TT("Show the layer"), this, [this, visible]() {
				Style("visible", [&](td::Layer &x) { x.visible = !visible; }, DesignState::Values | DesignState::Structure);
			});
			m.addSeparator();
			m.addAction(TT("Centre on the canvas"), this, [this]() { CentreOnCanvas(); });
			if (st_.Is3D(st_.Index(cur->id)))
				m.addAction(TT("Reset 3D"), this, [this]() { Reset3D(); });
			QMenu *anim = m.addMenu(TT("Animate the selected"));
			for (const td::MotionPreset &p : td::MotionPresets()) {
				const std::string id = p.id;
				anim->addAction(TT(p.name), this, [this, id]() { ApplyMotion(id, true); });
			}
		} else {
			m.addAction(TT("Select all") + "\tCtrl+A", this, [this]() { SelectAll(); });
			QMenu *add = m.addMenu(TT("Add a layer"));
			for (int t = 0; t < td::kLayerTypes; t++)
				add->addAction(TT(td::LayerTypeName((td::LayerType)t)), this, [this, t]() { AddLayer((td::LayerType)t); });
			m.addAction(TT("Style gallery…"), this, [this]() { OpenGallery(); });
			m.addSeparator();
			m.addAction(TT("Fit the picture") + "\tCtrl+0", this, [this]() { SetZoom(0.0); });
			m.addAction(TT("100 %") + "\tCtrl+1", this, [this]() { SetZoom(1.0); });
		}
		m.exec(at);
	}
	static constexpr const char *kLayersMime = "application/x-myobstitle-layers";
	bool ClipboardHasLayers() const
	{
		const QMimeData *md = QApplication::clipboard()->mimeData();
		return md && md->hasFormat(kLayersMime);
	}
	/* the selected layers (with what is in their groups, their pictures) to the clipboard: also into another title */
	bool CopyLayers()
	{
		if (st_.sel.empty())
			return false;
		const std::vector<std::string> ids = WithChildren(st_.sel);
		td::Doc clip;
		clip.w = st_.doc.w;
		clip.h = st_.doc.h;
		clip.projectSize = st_.doc.projectSize;
		for (const td::Layer &l : st_.doc.layers)
			if (std::find(ids.begin(), ids.end(), l.id) != ids.end()) {
				clip.layers.push_back(l);
				if (!l.asset.empty() && !clip.FindAsset(l.asset))
					if (const td::Asset *a = st_.doc.FindAsset(l.asset))
						clip.assets.push_back(*a);
			}
		for (td::Layer &l : clip.layers) /* a layer whose group stays behind: on the canvas */
			if (!l.parent.empty() && clip.Find(l.parent) < 0) {
				const int i = st_.Index(l.id);
				const td::Affine pm = st_.ParentMatrix(i);
				double x, y;
				pm.Map(l.Get(td::Prop::X), l.Get(td::Prop::Y), x, y);
				l.Set(td::Prop::X, x);
				l.Set(td::Prop::Y, y);
				l.parent.clear();
			}
		auto *md = new QMimeData();
		const QByteArray json = QByteArray::fromStdString(td::ToJson(clip));
		md->setData(kLayersMime, json);
		md->setText(QString::fromUtf8(json));
		QApplication::clipboard()->setMimeData(md);
		return true;
	}
	void PasteLayers()
	{
		const QMimeData *md = QApplication::clipboard()->mimeData();
		if (!md || !md->hasFormat(kLayersMime))
			return;
		td::Doc clip;
		if (!td::FromJson(md->data(kLayersMime).toStdString(), clip) || clip.layers.empty())
			return;
		Snapshot("paste layers");
		/* the same layers already here (a copy in this title): a little aside so it is seen */
		bool here = false;
		for (const td::Layer &l : clip.layers)
			here = here || st_.Index(l.id) >= 0;
		/* other canvas size: the positions scale */
		const double kx = clip.w > 0 ? (double)st_.doc.w / clip.w : 1.0, ky = clip.h > 0 ? (double)st_.doc.h / clip.h : 1.0;
		std::map<std::string, std::string> newIds, newAssets;
		for (const td::Asset &a : clip.assets) {
			const auto same = std::find_if(st_.doc.assets.begin(), st_.doc.assets.end(), [&](const td::Asset &x) { return x.data == a.data; });
			if (same != st_.doc.assets.end()) {
				newAssets[a.id] = same->id;
				continue;
			}
			td::Asset c = a;
			while (st_.doc.FindAsset(c.id))
				c.id += "p";
			newAssets[a.id] = c.id;
			st_.doc.assets.push_back(c);
		}
		std::vector<td::Layer> add;
		for (const td::Layer &l : clip.layers) {
			std::string id = l.id;
			for (int n = 1; st_.Index(id) >= 0 || std::any_of(add.begin(), add.end(), [&](const td::Layer &x) { return x.id == id; }); n++)
				id = l.id + "_" + std::to_string(n);
			newIds[l.id] = id;
			td::Layer c = l;
			c.id = id;
			add.push_back(c);
		}
		std::vector<std::string> sel;
		for (td::Layer &c : add) {
			c.parent = newIds.count(c.parent) ? newIds[c.parent] : std::string();
			std::vector<std::string> fit;
			for (const std::string &f : c.fitIds)
				if (newIds.count(f))
					fit.push_back(newIds[f]);
			c.fitIds = fit;
			if (!c.asset.empty() && newAssets.count(c.asset))
				c.asset = newAssets[c.asset];
			if (c.parent.empty()) {
				const double dx = (c.Get(td::Prop::X) * kx - c.Get(td::Prop::X)) + (here ? 20.0 : 0.0);
				const double dy = (c.Get(td::Prop::Y) * ky - c.Get(td::Prop::Y)) + (here ? 20.0 : 0.0);
				c.Set(td::Prop::X, c.Get(td::Prop::X) + dx);
				c.Set(td::Prop::Y, c.Get(td::Prop::Y) + dy);
				for (td::Track &t : c.tracks)
					if (t.prop == td::Prop::X || t.prop == td::Prop::Y)
						for (td::Keyframe &k : t.keys)
							k.v += t.prop == td::Prop::X ? dx : dy;
				sel.push_back(c.id);
			}
		}
		for (td::Layer &c : add) {
			st_.doc.layers.push_back(c);
			td::Regenerate(st_.doc, st_.doc.layers.back());
		}
		st_.sel = sel;
		OnChanged(DesignState::Structure | DesignState::Selection | DesignState::Values);
	}
	void SelectAll()
	{
		st_.sel.clear();
		for (const td::Layer &l : st_.doc.layers)
			if (l.parent.empty())
				st_.sel.push_back(l.id);
		OnChanged(DesignState::Selection);
	}
	/* to the very front (+1) / back (-1) among the layers of its group */
	void MoveLayersToEnd(int dir)
	{
		td::Layer *s = st_.Sel();
		if (!s)
			return;
		const std::string id = s->id;
		for (size_t n = 0; n < st_.doc.layers.size(); n++) {
			const int before = st_.Index(id);
			MoveLayers(dir);
			if (st_.Index(id) == before)
				break;
		}
	}
	void CentreOnCanvas()
	{
		QRectF box;
		std::vector<int> idx;
		for (const std::string &id : st_.sel) {
			const int i = st_.Index(id);
			if (i < 0 || st_.Locked(i))
				continue;
			idx.push_back(i);
			box = box.isNull() ? st_.Bounds(i) : box.united(st_.Bounds(i));
		}
		if (idx.empty())
			return;
		Snapshot("centre");
		const double dx = st_.doc.w / 2.0 - box.center().x(), dy = st_.doc.h / 2.0 - box.center().y();
		for (int i : idx)
			st_.MoveBy(i, dx, dy);
		OnChanged(DesignState::Values);
	}
	/* flat again: RotX, RotY, Z to 0, their own key frames gone (the generated ones come back from the presets) */
	void Reset3D()
	{
		if (st_.sel.empty())
			return;
		Snapshot("reset 3d");
		for (const std::string &id : st_.sel) {
			const int i = st_.Index(id);
			if (i < 0)
				continue;
			td::Layer &l = st_.doc.layers[i];
			for (td::Prop p : {td::Prop::RotX, td::Prop::RotY, td::Prop::Z}) {
				l.tracks.erase(std::remove_if(l.tracks.begin(), l.tracks.end(), [p](const td::Track &t) { return t.prop == p; }), l.tracks.end());
				l.Set(p, 0.0);
			}
			td::Regenerate(st_.doc, l);
		}
		OnChanged(DesignState::Values);
	}
	/* the selected text: the «Layer» tab, its text field with the focus and all of it selected */
	void EditText()
	{
		td::Layer *l = st_.Sel();
		if (!l || !td::IsTextLayer(l->type))
			return;
		tabs_->setCurrentIndex(0);
		QTimer::singleShot(30, this, [this]() {
			if (!textEdit_)
				return;
			propsScroll_->ensureWidgetVisible(textEdit_);
			textEdit_->setFocus(Qt::OtherFocusReason);
			textEdit_->selectAll();
		});
	}
	void OpenGallery()
	{
		StyleGallery g(st_.cw, st_.ch, this);
		td::Doc d;
		if (g.exec() == QDialog::Accepted && g.Chosen(d)) {
			UseTemplate(d);
			PlayFrom(0);
		}
	}

	/* ---- templates ---- */
	void TemplatesMenu(const QPoint &at)
	{
		QMenu m(this);
		m.addAction(TT("Style gallery…"), this, [this]() { OpenGallery(); });
		m.addAction(TT("New empty title"), this, [this]() { UseTemplate(td::NewDoc(st_.cw, st_.ch)); });
		m.addSeparator();
		QMenu *ready = m.addMenu(TT("Classic templates"));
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
		unapplied_ = true;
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
		unapplied_ = true; /* the document or the timer changed (the window's first picture: cleared after it) */
	}
	void Play(bool on)
	{
		myobsPlaying_ = on;
		myobs::TitlePreviewPlay(preview_, on);
		if (on)
			myobs::TitleShow(preview_, true);
		else {
			myobs::TitleScrub(preview_, st_.time);
			playMode_ = 0;
		}
		outSent_ = false;
		holdClock_.invalidate();
		playIn_->setText(on ? TT("▶ Playing…") : TT("▶ Play In"));
	}
	/* 0: In (stays in the Hold), 1: In then at once Out, 2: In, Hold for «Hold» seconds, Out; from the start */
	void PlayFrom(int mode)
	{
		if (myobsPlaying_) { /* from the start again: Out at once, then In (the engine starts the In over) */
			myobs::TitleShow(preview_, false);
			myobs::TitleShow(preview_, true);
			outSent_ = false;
			holdClock_.invalidate();
		} else {
			Play(true);
		}
		playMode_ = mode;
	}
	void SetZoom(double z, bool fromWheel = true, QPointF at = QPointF(-1, -1), bool keepAt = false)
	{
		/* the canvas point under the mouse stays under it (Ctrl + wheel) */
		const QRectF before = canvas_->CanvasRect();
		const double fx = before.width() > 0 ? (at.x() - before.x()) / before.width() : 0.5;
		const double fy = before.height() > 0 ? (at.y() - before.y()) / before.height() : 0.5;
		const QPoint inView = keepAt ? canvas_->mapTo(canvasScroll_->viewport(), at.toPoint()) : QPoint();
		canvas_->zoom = z;
		canvasScroll_->setWidgetResizable(z <= 0.0);
		if (z > 0.0)
			canvas_->resize(canvas_->sizeHint());
		if (keepAt && z > 0.0) {
			const QRectF after = canvas_->CanvasRect();
			const QPointF p(after.x() + fx * after.width(), after.y() + fy * after.height());
			QTimer::singleShot(0, this, [this, p, inView]() {
				canvasScroll_->horizontalScrollBar()->setValue((int)std::lround(p.x()) - inView.x());
				canvasScroll_->verticalScrollBar()->setValue((int)std::lround(p.y()) - inView.y());
			});
		}
		if (fromWheel && z <= 0.0) { /* fit (Ctrl+0, right click) */
			QSignalBlocker b(zoomBox_);
			zoomBox_->setItemText(0, TT("Fit"));
			zoomBox_->setItemData(0, 0.0);
			zoomBox_->setCurrentIndex(0);
		} else if (fromWheel) {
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
				if (ps.phase == (int)td::Player::Phase::Hold && !outSent_) {
					/* «Play Out»: the Out at once; «In → Hold → Out»: after the Hold's seconds */
					if (playMode_ == 2 && !holdClock_.isValid())
						holdClock_.start();
					if (playMode_ == 1 || (playMode_ == 2 && holdClock_.elapsed() >= (qint64)(holdSec_->value() * 1000.0))) {
						outSent_ = true;
						myobs::TitleShow(preview_, false);
					}
				}
				if (ps.phase == (int)td::Player::Phase::Hidden && ps.frames > 2) {
					if (playMode_ != 0 && repeat_->isChecked()) { /* again */
						myobs::TitleShow(preview_, true);
						outSent_ = false;
						holdClock_.invalidate();
					} else {
						Play(false);
					}
				}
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
		unapplied_ = false;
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
	QSplitter *hsplit_ = nullptr, *vsplit_ = nullptr;
	QCheckBox *safeBox_ = nullptr, *repeat_ = nullptr;
	QDoubleSpinBox *holdSec_ = nullptr;
	QPointer<QPlainTextEdit> textEdit_;
	QElapsedTimer holdClock_;
	int playMode_ = 0;
	bool outSent_ = false, demo_ = false, uiRestored_ = false, unapplied_ = false;
	double motionStagger_ = 0.08;
	QString motionLast_ = "fade";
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
