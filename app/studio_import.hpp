// MyOBS «3D студия»: «Add a studio…» - a photo set made by the operator (or an AI picture tool) becomes a template.
//
// A set is a folder with two pictures: Background.* (the studio, any size; 16:9 best) and Desk.* (the desk alone,
// same size, transparent around it). Here: the screens painted in the background are found (black rectangles,
// each at least 2 % of the picture and nearly all black), the desk's place (its opaque pixels) and its top
// (where the presenter's waist goes); the pictures are copied to StudioUserSetsDir()/<folder> with a layout.json
// (core/studio.cpp reads it). A folder of such folders imports every one of them.
#pragma once

#include "studio.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRect>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <vector>

namespace studioui {

/* the picture of a set in a folder: Background.png / background.jpg / ... (any case) */
inline QString FindPicture(const QDir &d, const QString &stem)
{
	for (const QFileInfo &f : d.entryInfoList(QDir::Files))
		if (f.completeBaseName().compare(stem, Qt::CaseInsensitive) == 0 &&
		    QStringList{"png", "jpg", "jpeg", "webp", "bmp"}.contains(f.suffix().toLower()))
			return f.absoluteFilePath();
	return QString();
}

/* the black rectangles of a background (in its pixels), left to right */
inline std::vector<QRect> FindScreens(const QImage &full)
{
	std::vector<QRect> out;
	if (full.isNull())
		return out;
	const int W = 480, H = std::max(1, full.height() * W / std::max(1, full.width()));
	const QImage img = full.convertToFormat(QImage::Format_RGB32).scaled(W, H, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
	std::vector<uint8_t> black((size_t)W * H), seen((size_t)W * H, 0);
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			const QRgb c = img.pixel(x, y);
			black[(size_t)y * W + x] = std::max({qRed(c), qGreen(c), qBlue(c)}) < 16;
		}
	std::vector<int> stack;
	for (int i = 0; i < W * H; i++) {
		if (!black[(size_t)i] || seen[(size_t)i])
			continue;
		int x0 = W, y0 = H, x1 = -1, y1 = -1, area = 0;
		stack.assign(1, i);
		seen[(size_t)i] = 1;
		while (!stack.empty()) {
			const int k = stack.back();
			stack.pop_back();
			const int x = k % W, y = k / W;
			area++;
			x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
			const int nb[4] = {k - 1, k + 1, k - W, k + W};
			const bool ok[4] = {x > 0, x + 1 < W, y > 0, y + 1 < H};
			for (int n = 0; n < 4; n++)
				if (ok[n] && black[(size_t)nb[n]] && !seen[(size_t)nb[n]]) {
					seen[(size_t)nb[n]] = 1;
					stack.push_back(nb[n]);
				}
		}
		const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
		if (bw * bh < W * H / 50 || area < bw * bh * 9 / 10 || bw < 8 || bh < 8)
			continue;
		const double k = (double)full.width() / W, ky = (double)full.height() / H;
		/* a little over the edge: no black line left round the input */
		out.push_back(QRect((int)(x0 * k) - 3, (int)(y0 * ky) - 3, (int)(bw * k) + 6, (int)(bh * ky) + 6));
	}
	std::sort(out.begin(), out.end(), [](const QRect &a, const QRect &b) { return a.x() < b.x(); });
	if (out.size() > (size_t)myobs::kStudioMaxScreens)
		out.resize((size_t)myobs::kStudioMaxScreens);
	return out;
}

/* the opaque part of the desk picture */
inline QRect OpaqueRect(const QImage &desk)
{
	const QImage a = desk.convertToFormat(QImage::Format_ARGB32);
	int x0 = a.width(), y0 = a.height(), x1 = -1, y1 = -1;
	for (int y = 0; y < a.height(); y++) {
		const QRgb *row = reinterpret_cast<const QRgb *>(a.constScanLine(y));
		for (int x = 0; x < a.width(); x++)
			if (qAlpha(row[x]) > 8) {
				x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
			}
	}
	return x1 < 0 ? QRect() : QRect(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

/* one set folder: copied with its layout; its template id ("set-<folder>") in id; false and why */
inline bool ImportOneSet(const QDir &src, QString &id, QString &why)
{
	const QString bgPath = FindPicture(src, "Background");
	if (bgPath.isEmpty()) {
		why = QString("%1: no Background picture").arg(src.dirName());
		return false;
	}
	const QImage bg(bgPath);
	if (bg.isNull()) {
		why = QString("%1: the Background picture does not open").arg(src.dirName());
		return false;
	}
	const QString deskPath = FindPicture(src, "Desk");
	QImage desk;
	QRect deskRect;
	if (!deskPath.isEmpty()) {
		desk.load(deskPath);
		if (!desk.isNull() && desk.size() != bg.size())
			desk = desk.scaled(bg.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		deskRect = desk.isNull() ? QRect() : OpaqueRect(desk);
	}
	const std::string root = myobs::StudioUserSetsDir();
	if (root.empty()) {
		why = "no folder for the sets";
		return false;
	}
	QString folder = src.dirName();
	for (QChar &c : folder)
		if (c.unicode() > 127 || (!c.isLetterOrNumber() && c != '-' && c != '_'))
			c = '_';
	QDir dst(QString::fromStdString(root) + folder);
	if (!dst.exists() && !QDir().mkpath(dst.absolutePath())) {
		why = QString("cannot make %1").arg(dst.absolutePath());
		return false;
	}
	/* the background as it is; the desk cropped to itself (smaller, it is drawn at its place) */
	const QString bgName = "background." + QFileInfo(bgPath).suffix().toLower();
	QFile::remove(dst.filePath(bgName));
	if (!QFile::copy(bgPath, dst.filePath(bgName))) {
		why = QString("cannot copy %1").arg(bgPath);
		return false;
	}
	QJsonObject lay;
	lay["name"] = src.dirName();
	lay["width"] = bg.width();
	lay["height"] = bg.height();
	lay["background"] = bgName;
	if (deskRect.isValid()) {
		desk.copy(deskRect).save(dst.filePath("desk.png"), "PNG");
		lay["desk"] = "desk.png";
		lay["deskRect"] = QJsonObject{{"x", deskRect.x()}, {"y", deskRect.y()}, {"w", deskRect.width()}, {"h", deskRect.height()}};
		lay["deskTopY"] = deskRect.y();
	} else {
		lay["deskTopY"] = bg.height() * 0.62; /* no desk: the presenter as if behind one */
	}
	QJsonArray scr;
	for (const QRect &r : FindScreens(bg))
		scr.append(QJsonObject{{"x", r.x()}, {"y", r.y()}, {"w", r.width()}, {"h", r.height()}});
	lay["screens"] = scr;
	lay["presenter"] = QJsonObject{{"scale", 0.5}};
	QFile f(dst.filePath("layout.json"));
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		why = QString("cannot write %1").arg(f.fileName());
		return false;
	}
	f.write(QJsonDocument(lay).toJson());
	f.close();
	id = "set-" + folder;
	return true;
}

/* a set folder, or a folder of set folders: the ids imported; the problems in why */
inline QStringList ImportStudioSets(const QString &path, QStringList &why)
{
	QStringList ids;
	QDir d(path);
	QString id, err;
	if (!FindPicture(d, "Background").isEmpty()) {
		if (ImportOneSet(d, id, err))
			ids << id;
		else
			why << err;
	} else {
		for (const QFileInfo &sub : d.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
			QDir sd(sub.absoluteFilePath());
			if (FindPicture(sd, "Background").isEmpty())
				continue;
			if (ImportOneSet(sd, id, err))
				ids << id;
			else
				why << err;
		}
	}
	if (!ids.isEmpty())
		myobs::StudioReloadSets();
	return ids;
}

} // namespace studioui
