/* The picture «MyOBS — камера остановлена» the camera shows while MyOBS sends nothing (the output stopped,
 * MyOBS closed or stalled): the program's dark background, its logo (app/icons/myobs.svg: Preview's orange
 * frame behind Program's red screen with the take-to-air mark, flat colours) and two lines of text. Drawn at
 * the size the application asked for, so it is sharp at every size. Windows: GDI+ (works in services too -
 * the Frame Server draws it for the Media Foundation camera). */
#include "vcam-frames.hpp"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#include <objidl.h>
namespace Gdiplus {
using std::max;
using std::min;
} // namespace Gdiplus
#include <gdiplus.h>
#endif

namespace myobs_vcam {

namespace {

void FillBgra(std::vector<uint8_t> &px, uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b)
{
	for (size_t i = 0; i < (size_t)w * h; i++) {
		px[i * 4 + 0] = b;
		px[i * 4 + 1] = g;
		px[i * 4 + 2] = r;
		px[i * 4 + 3] = 255;
	}
}

void RectBgra(std::vector<uint8_t> &px, uint32_t w, uint32_t h, int x0, int y0, int x1, int y1, uint8_t r, uint8_t g, uint8_t b)
{
	for (int y = std::max(0, y0); y < std::min((int)h, y1); y++)
		for (int x = std::max(0, x0); x < std::min((int)w, x1); x++) {
			uint8_t *p = &px[((size_t)y * w + x) * 4];
			p[0] = b;
			p[1] = g;
			p[2] = r;
		}
}

/* the logo without text (also the fallback when GDI+ cannot start) */
void PlainLogo(std::vector<uint8_t> &px, uint32_t w, uint32_t h)
{
	const double s = h * 0.30 / 152.0; /* logo units -> pixels */
	const double left = w / 2.0 - 132.0 * s, top = h * 0.40 - 152.0 * s / 2.0 - 52.0 * s;
	auto X = [&](double u) { return (int)(left + u * s); };
	auto Y = [&](double u) { return (int)(top + u * s); };
	RectBgra(px, w, h, X(32), Y(44), X(180), Y(156), 0xf2, 0x8c, 0x1e);
	RectBgra(px, w, h, X(48), Y(60), X(164), Y(140), 0x15, 0x17, 0x1a);
	RectBgra(px, w, h, X(80), Y(96), X(228), Y(208), 0x12, 0x14, 0x17);
	RectBgra(px, w, h, X(84), Y(100), X(224), Y(204), 0xdc, 0x35, 0x30);
	RectBgra(px, w, h, X(174), Y(124), X(188), Y(180), 0xff, 0xff, 0xff);
}

} // namespace

#ifdef _WIN32

namespace {

void RoundRect(Gdiplus::GraphicsPath &p, float x, float y, float w, float h, float r)
{
	const float d = 2 * r;
	p.AddArc(x, y, d, d, 180, 90);
	p.AddArc(x + w - d, y, d, d, 270, 90);
	p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
	p.AddArc(x, y + h - d, d, d, 90, 90);
	p.CloseFigure();
}

} // namespace

std::vector<uint8_t> PlaceholderBgra(uint32_t w, uint32_t h)
{
	std::vector<uint8_t> px((size_t)w * h * 4);
	FillBgra(px, w, h, 0x15, 0x17, 0x1a);
	ULONG_PTR token = 0;
	Gdiplus::GdiplusStartupInput in;
	if (Gdiplus::GdiplusStartup(&token, &in, nullptr) != Gdiplus::Ok) {
		PlainLogo(px, w, h);
		return px;
	}
	{
		using namespace Gdiplus;
		Bitmap bmp((INT)w, (INT)h, (INT)w * 4, PixelFormat32bppARGB, px.data());
		Graphics g(&bmp);
		g.SetSmoothingMode(SmoothingModeAntiAlias);
		g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
		g.SetPixelOffsetMode(PixelOffsetModeHalf);
		const float H = (float)h, W = (float)w;
		/* a thin frame like the program's panels */
		Pen frame(Color(255, 0x33, 0x37, 0x3e), std::max(1.0f, H / 360.0f));
		g.DrawRectangle(&frame, H * 0.03f, H * 0.03f, W - H * 0.06f, H - H * 0.06f);
		/* the logo: 184 × 152 units of myobs.svg (x 40..224, y 52..204) */
		const float s = H * 0.30f / 152.0f;
		const float ox = W / 2.0f - (40.0f + 92.0f) * s, oy = H * 0.36f - (52.0f + 76.0f) * s;
		auto X = [&](float u) { return ox + u * s; };
		auto Y = [&](float u) { return oy + u * s; };
		{
			GraphicsPath p;
			RoundRect(p, X(40), Y(52), 132 * s, 96 * s, 14 * s);
			Pen orange(Color(255, 0xf2, 0x8c, 0x1e), 16 * s);
			g.DrawPath(&orange, &p);
		}
		{
			GraphicsPath p;
			RoundRect(p, X(84), Y(100), 140 * s, 104 * s, 16 * s);
			SolidBrush red(Color(255, 0xdc, 0x35, 0x30));
			g.FillPath(&red, &p);
			Pen edge(Color(255, 0x12, 0x14, 0x17), 8 * s);
			g.DrawPath(&edge, &p);
		}
		{
			SolidBrush white(Color(255, 255, 255, 255));
			PointF tri[3] = {PointF(X(124), Y(128)), PointF(X(124), Y(176)), PointF(X(162), Y(152))};
			g.FillPolygon(&white, tri, 3);
			Pen round(Color(255, 255, 255, 255), 10 * s);
			round.SetLineJoin(LineJoinRound);
			g.DrawPolygon(&round, tri, 3);
			GraphicsPath bar;
			RoundRect(bar, X(174), Y(124), 14 * s, 56 * s, 5 * s);
			g.FillPath(&white, &bar);
		}
		/* the text */
		StringFormat center;
		center.SetAlignment(StringAlignmentCenter);
		center.SetLineAlignment(StringAlignmentNear);
		FontFamily family(L"Segoe UI");
		const bool hasSegoe = family.IsAvailable() != FALSE;
		FontFamily fallback(L"Arial");
		FontFamily &ff = hasSegoe ? family : fallback;
		Font title(&ff, H * 0.065f, FontStyleBold, UnitPixel);
		Font note(&ff, H * 0.034f, FontStyleRegular, UnitPixel);
		SolidBrush text(Color(255, 0xd8, 0xda, 0xde)), dim(Color(255, 0x8a, 0x8f, 0x97));
		const float ty = H * 0.62f;
		g.DrawString(L"MyOBS \x2014 \x043a\x0430\x043c\x0435\x0440\x0430 \x043e\x0441\x0442\x0430\x043d\x043e\x0432\x043b\x0435\x043d\x0430",
			     -1, &title, RectF(0, ty, W, H * 0.12f), &center, &text);
		/* «Включите выход «Виртуальная камера» в MyOBS» */
		g.DrawString(L"\x0412\x043a\x043b\x044e\x0447\x0438\x0442\x0435 \x0432\x044b\x0445\x043e\x0434 \x00ab\x0412\x0438\x0440\x0442\x0443\x0430\x043b\x044c\x043d\x0430\x044f "
			     L"\x043a\x0430\x043c\x0435\x0440\x0430\x00bb \x0432 MyOBS",
			     -1, &note, RectF(0, ty + H * 0.125f, W, H * 0.08f), &center, &dim);
		/* an orange line between the title and the line under it, like the program's accent */
		SolidBrush accent(Color(255, 0xa8, 0x56, 0x1a));
		g.FillRectangle(&accent, W / 2.0f - H * 0.06f, ty + H * 0.104f, H * 0.12f, std::max(2.0f, H * 0.005f));
		g.Flush(FlushIntentionSync);
	}
	Gdiplus::GdiplusShutdown(token);
	for (size_t i = 0; i < (size_t)w * h; i++)
		px[i * 4 + 3] = 255;
	return px;
}

#else

std::vector<uint8_t> PlaceholderBgra(uint32_t w, uint32_t h)
{
	std::vector<uint8_t> px((size_t)w * h * 4);
	FillBgra(px, w, h, 0x15, 0x17, 0x1a);
	PlainLogo(px, w, h);
	return px;
}

#endif

} // namespace myobs_vcam
