#include "textraster.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite_1.h>
#include <mutex>
#endif

namespace myobs {
namespace textraster {

#ifdef _WIN32
namespace {

template<class T> struct Com {
	T *p = nullptr;
	Com() = default;
	~Com() { Reset(); }
	Com(const Com &) = delete;
	Com &operator=(const Com &) = delete;
	void Reset()
	{
		if (p)
			p->Release();
		p = nullptr;
	}
	T **Out()
	{
		Reset();
		return &p;
	}
	T *operator->() const { return p; }
	explicit operator bool() const { return p != nullptr; }
};

std::mutex g_m;
IDWriteFactory *g_dw = nullptr;
ID2D1Factory *g_d2d = nullptr;

bool Factories()
{
	std::lock_guard<std::mutex> lock(g_m);
	if (!g_dw)
		DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&g_dw));
	if (!g_d2d) {
		D2D1_FACTORY_OPTIONS o = {};
		D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory), &o, reinterpret_cast<void **>(&g_d2d));
	}
	return g_dw && g_d2d;
}

std::wstring Wide(const std::string &s)
{
	if (s.empty())
		return std::wstring();
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w((size_t)std::max(0, n), L'\0');
	if (n > 0)
		MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
	return w;
}

std::wstring Upper(const std::wstring &w)
{
	if (w.empty())
		return w;
	const int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE | LCMAP_LINGUISTIC_CASING, w.c_str(), (int)w.size(), nullptr, 0,
				    nullptr, nullptr, 0);
	if (n <= 0)
		return w;
	std::wstring out((size_t)n, L'\0');
	LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE | LCMAP_LINGUISTIC_CASING, w.c_str(), (int)w.size(), out.data(), n, nullptr,
		      nullptr, 0);
	return out;
}

/* the font of the family (bold / italic), nullptr if not installed */
bool FindFont(const std::wstring &family, bool bold, bool italic, Com<IDWriteFont> &font)
{
	Com<IDWriteFontCollection> fonts;
	if (FAILED(g_dw->GetSystemFontCollection(fonts.Out(), FALSE)) || !fonts)
		return false;
	UINT32 index = 0;
	BOOL exists = FALSE;
	if (FAILED(fonts->FindFamilyName(family.c_str(), &index, &exists)) || !exists)
		return false;
	Com<IDWriteFontFamily> fam;
	if (FAILED(fonts->GetFontFamily(index, fam.Out())) || !fam)
		return false;
	return SUCCEEDED(fam->GetFirstMatchingFont(bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
						   italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, font.Out())) &&
	       font;
}

bool MakeLayout(const std::wstring &text, const Style &st, const std::wstring &family, float size, float boxW, float boxH,
		Com<IDWriteTextLayout> &layout)
{
	Com<IDWriteTextFormat> fmt;
	if (FAILED(g_dw->CreateTextFormat(family.c_str(), nullptr, st.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
					  st.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
					  L"", fmt.Out())) ||
	    !fmt)
		return false;
	fmt->SetTextAlignment(st.align == 1 ? DWRITE_TEXT_ALIGNMENT_CENTER : st.align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
	fmt->SetParagraphAlignment(st.valign == 1 ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : st.valign == 2 ? DWRITE_PARAGRAPH_ALIGNMENT_FAR : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
	fmt->SetWordWrapping(st.wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
	if (std::fabs(st.line - 1.0) > 0.001) {
		/* the font's own line height times `line`; the extra space split above and below */
		Com<IDWriteFont> font;
		float lineH = size * 1.33f, base = size * 1.06f;
		if (FindFont(family, st.bold, st.italic, font)) {
			DWRITE_FONT_METRICS m = {};
			font->GetMetrics(&m);
			if (m.designUnitsPerEm) {
				lineH = (float)(m.ascent + m.descent + m.lineGap) * size / m.designUnitsPerEm;
				base = (float)(m.ascent + m.lineGap / 2.0f) * size / m.designUnitsPerEm;
			}
		}
		const float h = std::max(1.0f, lineH * (float)st.line);
		fmt->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, h, base + (h - lineH) / 2.0f);
	}
	if (FAILED(g_dw->CreateTextLayout(text.c_str(), (UINT32)text.size(), fmt.p, std::max(1.0f, boxW), std::max(1.0f, boxH), layout.Out())) ||
	    !layout)
		return false;
	if (std::fabs(st.letter) > 0.001) {
		Com<IDWriteTextLayout1> l1;
		if (SUCCEEDED(layout->QueryInterface(__uuidof(IDWriteTextLayout1), reinterpret_cast<void **>(l1.Out()))) && l1)
			l1->SetCharacterSpacing(0.0f, (FLOAT)st.letter, 0.0f, DWRITE_TEXT_RANGE{0, (UINT32)text.size()});
	}
	return true;
}

bool Fits(IDWriteTextLayout *layout, const Style &st, float boxW, float boxH)
{
	DWRITE_TEXT_METRICS m = {};
	if (FAILED(layout->GetMetrics(&m)))
		return true;
	return m.height <= boxH + 0.5f && (m.width <= boxW + 0.5f || (st.wrap && m.lineCount <= 1 && m.width <= boxW + 0.5f));
}

} // namespace

bool Available()
{
	return Factories();
}

double EmPerCell(const std::string &fontName, bool bold)
{
	if (!Factories())
		return 1.0;
	Com<IDWriteFont> font;
	if (!FindFont(Wide(fontName.empty() ? std::string("Segoe UI") : fontName), bold, false, font))
		return 1.0;
	DWRITE_FONT_METRICS m = {};
	font->GetMetrics(&m);
	const double cell = (double)m.ascent + m.descent;
	return cell > 0 && m.designUnitsPerEm ? std::clamp((double)m.designUnitsPerEm / cell, 0.4, 1.0) : 1.0;
}

int MissingGlyphs(const std::string &fontName, const std::string &utf8, bool bold)
{
	if (!Factories())
		return -1;
	Com<IDWriteFont> font;
	if (!FindFont(Wide(fontName), bold, false, font))
		return -1;
	const std::wstring w = Wide(utf8);
	int missing = 0;
	for (size_t i = 0; i < w.size(); i++) {
		uint32_t cp = w[i];
		if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < w.size()) {
			cp = 0x10000 + ((cp - 0xD800) << 10) + (w[i + 1] - 0xDC00);
			i++;
		}
		if (cp <= 0x20)
			continue;
		BOOL has = FALSE;
		if (FAILED(font->HasCharacter(cp, &has)) || !has)
			missing++;
	}
	return missing;
}

bool Rasterize(const std::string &utf8, const Style &st, double boxWIn, double boxHIn, Result &out)
{
	out = Result();
	if (!Factories())
		return false;
	const float boxW = (float)std::clamp(boxWIn, 1.0, 8000.0), boxH = (float)std::clamp(boxHIn, 1.0, 8000.0);
	std::wstring text = Wide(utf8);
	if (st.caps)
		text = Upper(text);
	const std::wstring family = Wide(st.font.empty() ? std::string("Segoe UI") : st.font);
	float size = (float)std::clamp(st.size, 1.0, 2000.0);
	Com<IDWriteTextLayout> layout;
	if (!MakeLayout(text, st, family, size, boxW, boxH, layout))
		return false;
	if (st.shrink && !text.empty() && !Fits(layout.p, st, boxW, boxH)) {
		/* the biggest size that fits (down to 20 %) */
		float lo = size * 0.2f, hi = size;
		Com<IDWriteTextLayout> best;
		for (int i = 0; i < 9; i++) {
			const float mid = (lo + hi) / 2.0f;
			Com<IDWriteTextLayout> l;
			if (!MakeLayout(text, st, family, mid, boxW, boxH, l))
				break;
			if (Fits(l.p, st, boxW, boxH)) {
				lo = mid;
				best.Reset();
				best.p = l.p;
				l.p = nullptr;
			} else {
				hi = mid;
			}
		}
		if (!best)
			MakeLayout(text, st, family, lo, boxW, boxH, best);
		if (best) {
			layout.Reset();
			layout.p = best.p;
			best.p = nullptr;
			size = lo;
		}
	}
	out.usedSize = size;
	DWRITE_TEXT_METRICS m = {};
	layout->GetMetrics(&m);
	out.textLeft = m.left;
	out.textTop = m.top;
	out.textW = m.width;
	out.textH = m.height;
	out.margin = (int)std::ceil(size * 0.35f) + 2;
	out.w = (int)std::ceil(boxW) + 2 * out.margin;
	out.h = (int)std::ceil(boxH) + 2 * out.margin;
	if (out.w <= 0 || out.h <= 0 || out.w > 8192 || out.h > 8192)
		return false;

	/* draw: Direct2D on a DIB section (software), premultiplied alpha, grayscale anti-aliasing */
	BITMAPINFO bi = {};
	bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bi.bmiHeader.biWidth = out.w;
	bi.bmiHeader.biHeight = -out.h; /* top-down */
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void *bits = nullptr;
	HDC dc = CreateCompatibleDC(nullptr);
	if (!dc)
		return false;
	HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!bmp || !bits) {
		if (bmp)
			DeleteObject(bmp);
		DeleteDC(dc);
		return false;
	}
	HGDIOBJ old = SelectObject(dc, bmp);
	std::memset(bits, 0, (size_t)out.w * out.h * 4);
	bool ok = false;
	{
		const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
			D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
		Com<ID2D1DCRenderTarget> rt;
		if (SUCCEEDED(g_d2d->CreateDCRenderTarget(&props, rt.Out())) && rt) {
			RECT rc = {0, 0, out.w, out.h};
			if (SUCCEEDED(rt->BindDC(dc, &rc))) {
				const uint32_t c = st.color;
				const D2D1_COLOR_F col = D2D1::ColorF((float)(c & 0xFF) / 255.0f, (float)((c >> 8) & 0xFF) / 255.0f,
								      (float)((c >> 16) & 0xFF) / 255.0f, (float)((c >> 24) & 0xFF) / 255.0f);
				Com<ID2D1SolidColorBrush> brush;
				if (SUCCEEDED(rt->CreateSolidColorBrush(col, brush.Out())) && brush) {
					rt->BeginDraw();
					rt->Clear(D2D1::ColorF(0, 0, 0, 0));
					rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
					rt->DrawTextLayout(D2D1::Point2F((float)out.margin, (float)out.margin), layout.p, brush.p,
							   D2D1_DRAW_TEXT_OPTIONS_NONE);
					ok = SUCCEEDED(rt->EndDraw());
				}
			}
		}
	}
	GdiFlush();
	if (ok) {
		out.bgra.resize((size_t)out.w * out.h * 4);
		std::memcpy(out.bgra.data(), bits, out.bgra.size());
	}
	SelectObject(dc, old);
	DeleteObject(bmp);
	DeleteDC(dc);
	if (!ok)
		return false;

	/* where every character is (typewriter) */
	for (size_t i = 0; i < text.size(); i++) {
		const wchar_t ch = text[i];
		if (ch >= 0xDC00 && ch <= 0xDFFF)
			continue; /* the second half of a pair: its character is the first half's */
		FLOAT x = 0, y = 0;
		DWRITE_HIT_TEST_METRICS hm = {};
		CharBox b;
		if (SUCCEEDED(layout->HitTestTextPosition((UINT32)i, FALSE, &x, &y, &hm))) {
			b.l = out.margin + hm.left;
			b.t = out.margin + hm.top;
			b.r = b.l + hm.width;
			b.b = b.t + hm.height;
		}
		b.space = ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\r' || ch == 0x00A0;
		out.chars.push_back(b);
	}
	/* glyphs the font lacks */
	{
		Com<IDWriteFont> font;
		if (FindFont(family, st.bold, st.italic, font))
			for (size_t i = 0; i < text.size(); i++) {
				uint32_t cp = text[i];
				if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size()) {
					cp = 0x10000 + ((cp - 0xD800) << 10) + (text[i + 1] - 0xDC00);
					i++;
				}
				BOOL has = FALSE;
				if (cp > 0x20 && (FAILED(font->HasCharacter(cp, &has)) || !has))
					out.missing++;
			}
	}
	return true;
}

#else

bool Available()
{
	return false;
}
double EmPerCell(const std::string &, bool)
{
	return 1.0;
}
int MissingGlyphs(const std::string &, const std::string &, bool)
{
	return -1;
}
bool Rasterize(const std::string &, const Style &, double, double, Result &out)
{
	out = Result();
	return false;
}

#endif

} // namespace textraster
} // namespace myobs
