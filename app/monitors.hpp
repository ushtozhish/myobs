/* The monitors as Windows has them (EnumDisplayMonitors + GetMonitorInfo, DisplayConfig friendly names,
 * EnumDisplayDevices for the graphics card, GetDpiForMonitor), matched to Qt's screens by
 * core/screenmap.hpp MatchScreens: by the HMONITOR Qt has for a screen (QNativeInterface::QWindowsScreen),
 * else by the device name, the desktop rectangle or the friendly name.
 *
 * Why: Qt 6 names a screen «DELL U2720Q» (the monitor's friendly name), not «\\.\DISPLAY2», whenever the
 * monitor has an EDID - so a monitor looked up by QScreen::name() among the MONITORINFOEX device names was
 * never found on a real computer (only on CI's virtual display, which has no friendly name), and every
 * output window stayed on the monitor where Qt had put it: the main one.
 *
 * A monitor's id everywhere in the screens code is its Windows device name «\\.\DISPLAY2» (number as in
 * Windows); other systems: QScreen::name(). Canon() turns an id saved from a Qt name (0.11) into it. */
#pragma once

#include "screenmap.hpp"

#include <obs.hpp>

#include <QGuiApplication>
#include <QRect>
#include <QScreen>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <QWindow>

#include <cmath>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace monitors {

using myobs::screenmap::MatchedBy;
using myobs::screenmap::NativeMonitor;
using myobs::screenmap::ScreenRef;

/* the monitors of Windows in EnumDisplayMonitors order (empty on other systems) */
inline std::vector<NativeMonitor> Native()
{
	std::vector<NativeMonitor> out;
#ifdef _WIN32
	/* friendly names (the ones Qt 6 uses as QScreen::name) by GDI device name */
	std::map<std::wstring, std::wstring> friendly;
	UINT32 np = 0, nm = 0;
	if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS && np) {
		std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
		std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
		if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) == ERROR_SUCCESS) {
			paths.resize(np);
			for (const DISPLAYCONFIG_PATH_INFO &p : paths) {
				DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {};
				src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
				src.header.size = sizeof(src);
				src.header.adapterId = p.sourceInfo.adapterId;
				src.header.id = p.sourceInfo.id;
				DISPLAYCONFIG_TARGET_DEVICE_NAME tgt = {};
				tgt.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
				tgt.header.size = sizeof(tgt);
				tgt.header.adapterId = p.targetInfo.adapterId;
				tgt.header.id = p.targetInfo.id;
				if (DisplayConfigGetDeviceInfo(&src.header) == ERROR_SUCCESS && DisplayConfigGetDeviceInfo(&tgt.header) == ERROR_SUCCESS) {
					std::wstring &f = friendly[src.viewGdiDeviceName];
					if (f.empty()) /* a clone group: the first (Qt names it «A|B», matched by «A») */
						f = tgt.monitorFriendlyDeviceName;
				}
			}
		}
	}
	using DpiFn = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
	static DpiFn dpiFor = []() -> DpiFn {
		HMODULE shcore = LoadLibraryW(L"shcore.dll");
		return shcore ? (DpiFn)(void *)GetProcAddress(shcore, "GetDpiForMonitor") : nullptr;
	}();
	std::vector<HMONITOR> handles;
	EnumDisplayMonitors(
		nullptr, nullptr,
		[](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
			reinterpret_cast<std::vector<HMONITOR> *>(p)->push_back(m);
			return TRUE;
		},
		(LPARAM)&handles);
	for (HMONITOR h : handles) {
		MONITORINFOEXW mi = {};
		mi.cbSize = sizeof(mi);
		if (!GetMonitorInfoW(h, &mi))
			continue;
		NativeMonitor m;
		m.device = QString::fromWCharArray(mi.szDevice).toStdString();
		m.handle = (unsigned long long)(uintptr_t)h;
		m.x = mi.rcMonitor.left;
		m.y = mi.rcMonitor.top;
		m.width = mi.rcMonitor.right - mi.rcMonitor.left;
		m.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
		m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
		UINT dx = 96, dy = 96;
		if (dpiFor && dpiFor(h, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy) == S_OK)
			m.dpi = (int)dx;
		auto f = friendly.find(mi.szDevice);
		if (f != friendly.end())
			m.friendly = QString::fromWCharArray(f->second.c_str()).toStdString();
		DISPLAY_DEVICEW dd = {};
		dd.cb = sizeof(dd);
		for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); i++) { /* the graphics card of the output */
			if (wcscmp(dd.DeviceName, mi.szDevice) == 0) {
				m.adapter = QString::fromWCharArray(dd.DeviceString).toStdString();
				break;
			}
			dd = {};
			dd.cb = sizeof(dd);
		}
		if (m.friendly.empty()) { /* no DisplayConfig name: the monitor's own one («Generic PnP Monitor») */
			DISPLAY_DEVICEW mon = {};
			mon.cb = sizeof(mon);
			if (EnumDisplayDevicesW(mi.szDevice, 0, &mon, 0))
				m.adapter += (m.adapter.empty() ? "" : ", ") + QString::fromWCharArray(mon.DeviceString).toStdString();
		}
		out.push_back(std::move(m));
	}
#endif
	return out;
}

/* what Qt says of a screen: name, HMONITOR (Qt ≥ 6.7), rectangle in physical pixels (Qt keeps a screen's
 * origin in physical pixels and scales only its size) */
inline ScreenRef RefOf(QScreen *sc)
{
	ScreenRef r;
	r.name = sc->name().toStdString();
#if defined(_WIN32) && QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
	if (auto *ni = sc->nativeInterface<QNativeInterface::QWindowsScreen>())
		r.handle = (unsigned long long)(uintptr_t)ni->handle();
#endif
	const QRect g = sc->geometry();
	r.x = g.x();
	r.y = g.y();
	r.width = (int)std::lround(g.width() * sc->devicePixelRatio());
	r.height = (int)std::lround(g.height() * sc->devicePixelRatio());
	return r;
}

struct Screen {
	QScreen *qt = nullptr;
	QString id;            // \\.\DISPLAY2 (other systems, or not matched: Qt's name)
	QString model;         // shown to the operator
	NativeMonitor native;  // valid when by != None
	MatchedBy by = MatchedBy::None;
	int widthPx = 0, heightPx = 0;
};

/* Qt's screens with their Windows monitors, in Qt's order */
inline std::vector<Screen> List()
{
	const QList<QScreen *> screens = QGuiApplication::screens();
	std::vector<ScreenRef> refs;
	for (QScreen *sc : screens)
		refs.push_back(RefOf(sc));
	/* Windows asked again only when Qt's screens changed (names, places, sizes): List() runs often */
	static std::string lastSig;
	static std::vector<NativeMonitor> native;
	static std::vector<myobs::screenmap::ScreenMatch> match;
	std::string sig;
	for (int i = 0; i < (int)refs.size(); i++) {
		const ScreenRef &r = refs[i];
		sig += std::to_string(screens[i]->devicePixelRatio()) + "/" + r.name + "@" + std::to_string(r.x) + "," + std::to_string(r.y) + "," + std::to_string(r.width) + "x" +
		       std::to_string(r.height) + "#" + std::to_string(r.handle) + ";";
	}
	if (sig != lastSig || match.size() != refs.size()) {
		native = Native();
		match = myobs::screenmap::MatchScreens(refs, native);
		lastSig = sig;
	}
	std::vector<Screen> out;
	for (int i = 0; i < (int)screens.size(); i++) {
		Screen s;
		s.qt = screens[i];
		s.widthPx = refs[i].width;
		s.heightPx = refs[i].height;
		if (match[i].native >= 0) {
			s.native = native[match[i].native];
			s.by = match[i].by;
			s.id = QString::fromStdString(s.native.device);
			s.widthPx = s.native.width;
			s.heightPx = s.native.height;
		} else
			s.id = screens[i]->name();
		const QString friendlyName = QString::fromStdString(s.native.friendly);
		s.model = !friendlyName.isEmpty()			     ? friendlyName
			  : !screens[i]->model().isEmpty()		     ? screens[i]->model()
			  : !screens[i]->manufacturer().isEmpty()	     ? screens[i]->manufacturer()
			  : screens[i]->name().startsWith("\\\\.\\")   ? QString()
								     : screens[i]->name();
		out.push_back(std::move(s));
	}
	return out;
}

inline QString IdOf(QScreen *sc)
{
	if (!sc)
		return {};
	for (const Screen &s : List())
		if (s.qt == sc)
			return s.id;
	return sc->name();
}
/* a monitor by its id, or by Qt's name of it (ids saved by 0.11) */
inline QScreen *ScreenOf(const QString &id)
{
	for (const Screen &s : List())
		if (s.id.compare(id, Qt::CaseInsensitive) == 0 || s.qt->name() == id)
			return s.qt;
	return nullptr;
}
/* the id of a monitor saved under Qt's name -> its device name (unknown ids stay as they are) */
inline QString Canon(const QString &id)
{
	for (const Screen &s : List())
		if (s.qt->name() == id || s.id.compare(id, Qt::CaseInsensitive) == 0)
			return s.id;
	return id;
}

/* the monitors into the log: Qt name, Windows device, number, rectangle, DPI, how they were matched */
inline void Log(const char *why)
{
	const std::vector<Screen> list = List();
	blog(LOG_INFO, "[MyOBS Screens] monitors (%s): %d", why, (int)list.size());
	for (const Screen &s : list)
		blog(LOG_INFO,
		     "[MyOBS Screens]   Qt «%s» -> %s (number %d, %s), %d,%d %dx%d px, DPI %d (%d %%)%s, model «%s», card «%s»; Qt: %d,%d %dx%d logical, scale %.2f",
		     s.qt->name().toUtf8().constData(), s.by == MatchedBy::None ? "no Windows monitor" : s.native.device.c_str(),
		     myobs::screenmap::WindowsNumber(s.id.toStdString()), myobs::screenmap::MatchedByName(s.by), s.native.x, s.native.y,
		     s.native.width, s.native.height, s.native.dpi, s.native.dpi * 100 / 96, s.native.primary ? ", primary" : "",
		     s.model.toUtf8().constData(), s.native.adapter.c_str(), s.qt->geometry().x(), s.qt->geometry().y(),
		     s.qt->geometry().width(), s.qt->geometry().height(), s.qt->devicePixelRatio());
}

/* where a window really is: its rectangle (GetWindowRect) and the monitor Windows puts it on (MonitorFromWindow) */
struct Where {
	QRect rect;      // physical pixels
	QString monitor; // device name, "" = none
	bool ok = false; // on the monitor expected
};
inline Where WhereIs(QWidget *w, const QString &expected)
{
	Where r;
#ifdef _WIN32
	if (!w || !w->testAttribute(Qt::WA_WState_Created))
		return r;
	HWND h = (HWND)w->winId();
	RECT rc = {};
	GetWindowRect(h, &rc);
	r.rect = QRect(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top);
	if (HMONITOR m = MonitorFromWindow(h, MONITOR_DEFAULTTONULL)) {
		MONITORINFOEXW mi = {};
		mi.cbSize = sizeof(mi);
		if (GetMonitorInfoW(m, &mi))
			r.monitor = QString::fromWCharArray(mi.szDevice);
	}
	r.ok = !expected.isEmpty() && r.monitor.compare(expected, Qt::CaseInsensitive) == 0;
#else
	if (w && w->screen()) {
		r.rect = w->frameGeometry();
		r.monitor = IdOf(w->screen());
		r.ok = r.monitor == expected;
	}
#endif
	return r;
}

#ifdef _WIN32
/* the HMONITOR of a device name (nullptr: not connected) and its rectangle */
inline HMONITOR FindMonitor(const QString &device, RECT *rect = nullptr)
{
	struct Find {
		std::wstring name;
		HMONITOR found;
		RECT rect;
	} f = {device.toStdWString(), nullptr, {}};
	EnumDisplayMonitors(
		nullptr, nullptr,
		[](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
			auto *f = reinterpret_cast<Find *>(p);
			MONITORINFOEXW mi = {};
			mi.cbSize = sizeof(mi);
			if (GetMonitorInfoW(m, &mi) && _wcsicmp(f->name.c_str(), mi.szDevice) == 0) {
				f->found = m;
				f->rect = mi.rcMonitor;
				return FALSE;
			}
			return TRUE;
		},
		(LPARAM)&f);
	if (rect)
		*rect = f.rect;
	return f.found;
}
#endif

} // namespace monitors
