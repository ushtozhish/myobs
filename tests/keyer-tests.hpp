/* Tests of the keyer (core/keyer.hpp): Chroma / Luma key, despill, masks, choke / blur, save / load,
 * order with the colour correction, transparency into a layer, the cost of a 1080p key.
 * Included by myobs-tests.cpp inside its anonymous namespace (uses Check, ReadSource, kW, kH, MakeRect).
 *
 *   keytest::Math - CPU maths, no engine: synthetic green-screen colours, edge mixes, despill, luma,
 *                   Bezier outline against an analytic circle, raster coverage, feather, mask modes, JSON.
 *   keytest::Run  - the GPU filter: a synthetic green-screen frame keyed and read back (alpha of the
 *                   background / the object / the soft edge), despill, luma ramp, garbage / holdout masks,
 *                   shrink / grow, first the key then the colour, a keyed layer, the cost at 1080p. */

namespace keytest {

/* ---- a test picture: green screen with objects, or a grey ramp ---- */

constexpr uint8_t kBg[3] = {64, 166, 77};    /* the screen, sRGB code values */
constexpr uint8_t kSkin[3] = {214, 160, 128}; /* the round object */
constexpr uint8_t kGrey[3] = {128, 128, 128}; /* the square object */

struct Pic {
	gs_texture_t *tex = nullptr;
	uint32_t w = 0, h = 0;
};

/* the green-screen frame: a soft round object (a 12 px edge where it mixes with the screen, like hair /
 * motion blur) at the centre, a grey square on the left; picture 1 = a grey ramp left to right */
std::vector<uint8_t> MakePixels(int kind, uint32_t w, uint32_t h)
{
	std::vector<uint8_t> px((size_t)w * h * 4, 255);
	const float cx = w * 0.5f, cy = h * 0.5f, r = h * 0.25f, edge = 12.0f * h / 360.0f;
	for (uint32_t y = 0; y < h; y++)
		for (uint32_t x = 0; x < w; x++) {
			uint8_t *p = &px[((size_t)y * w + x) * 4];
			if (kind == 1) {
				p[0] = p[1] = p[2] = (uint8_t)std::lround(255.0 * x / (w - 1));
				continue;
			}
			float c[3] = {(float)kBg[0], (float)kBg[1], (float)kBg[2]};
			if (x >= w * 0.06f && x < w * 0.19f && y >= h * 0.35f && y < h * 0.65f)
				for (int k = 0; k < 3; k++)
					c[k] = kGrey[k];
			const float d = std::hypot(x + 0.5f - cx, y + 0.5f - cy);
			const float t = std::clamp((r - d) / edge + 0.5f, 0.0f, 1.0f); /* 1 inside, 0 outside */
			for (int k = 0; k < 3; k++)
				c[k] = c[k] * (1.0f - t) + kSkin[k] * t; /* the camera mixes the object with the screen */
			for (int k = 0; k < 3; k++)
				p[k] = (uint8_t)std::lround(c[k]);
		}
	return px;
}

void RegisterPic()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_test_keypic";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB;
	info.get_name = [](void *) { return "Test key picture"; };
	info.create = [](obs_data_t *s, obs_source_t *) -> void * {
		auto *p = new Pic();
		p->w = (uint32_t)obs_data_get_int(s, "w");
		p->h = (uint32_t)obs_data_get_int(s, "h");
		const std::vector<uint8_t> px = MakePixels((int)obs_data_get_int(s, "kind"), p->w, p->h);
		obs_enter_graphics();
		const uint8_t *data = px.data();
		p->tex = gs_texture_create(p->w, p->h, GS_RGBA, 1, &data, 0);
		obs_leave_graphics();
		return p;
	};
	info.destroy = [](void *d) {
		auto *p = static_cast<Pic *>(d);
		obs_enter_graphics();
		if (p->tex)
			gs_texture_destroy(p->tex);
		obs_leave_graphics();
		delete p;
	};
	info.get_width = [](void *d) { return static_cast<Pic *>(d)->w; };
	info.get_height = [](void *d) { return static_cast<Pic *>(d)->h; };
	info.video_render = [](void *d, gs_effect_t *effect) {
		auto *p = static_cast<Pic *>(d);
		if (!p->tex)
			return;
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), p->tex);
		gs_draw_sprite(p->tex, 0, p->w, p->h);
		gs_blend_state_pop();
		gs_enable_framebuffer_srgb(previous);
	};
	obs_register_source(&info);
}

obs_source_t *MakePic(int kind, uint32_t w = kW, uint32_t h = kH)
{
	RegisterPic();
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "kind", kind);
	obs_data_set_int(s, "w", w);
	obs_data_set_int(s, "h", h);
	obs_source_t *src = obs_source_create_private("myobs_test_keypic", kind == 1 ? "ramp" : "green screen", s);
	obs_data_release(s);
	return src;
}

myobs::Key GreenKey()
{
	myobs::Key k = myobs::KeyPreset(0);
	for (int c = 0; c < 3; c++)
		k.screen[c] = kBg[c] / 255.0f; /* what the eyedropper takes from the screen */
	k.noise = 0.0f; /* the pixel alone: the matte is compared with the CPU reference pixel by pixel */
	return k;
}

float V(uint8_t c)
{
	return c / 255.0f;
}

/* green excess of a colour: how much G stands above the other two */
float GreenExcess(const float c[3])
{
	return c[1] - std::max(c[0], c[2]);
}

/* ---- CPU maths ---- */

void Math()
{
	const myobs::Key key = GreenKey();
	const myobs::KeyParams p = myobs::MakeKeyParams(key);
	const float bg[3] = {V(kBg[0]), V(kBg[1]), V(kBg[2])};
	Check(myobs::KeyMatte(p, bg) < 0.02f, "key maths: the screen colour is removed (alpha < 2 %)");
	/* noise on the screen: ±4 code values */
	bool noise = true;
	for (int i = 0; i < 27; i++) {
		const float n[3] = {bg[0] + ((i % 3) - 1) * 4 / 255.0f, bg[1] + (((i / 3) % 3) - 1) * 4 / 255.0f, bg[2] + ((i / 9) - 1) * 4 / 255.0f};
		noise = noise && myobs::KeyMatte(p, n) < 0.02f;
	}
	Check(noise, "key maths: the screen with ±4 code values of noise is removed");
	struct Obj {
		const char *name;
		float c[3];
	};
	const Obj objs[] = {{"skin", {V(kSkin[0]), V(kSkin[1]), V(kSkin[2])}}, {"grey", {0.5f, 0.5f, 0.5f}}, {"black", {0.03f, 0.03f, 0.03f}},
			    {"white", {1, 1, 1}}, {"yellow", {0.95f, 0.85f, 0.10f}}, {"cyan", {0.10f, 0.80f, 0.85f}},
			    {"blue", {0.10f, 0.20f, 0.60f}}, {"red", {0.80f, 0.10f, 0.10f}}};
	for (const Obj &o : objs)
		Check(myobs::KeyMatte(p, o.c) > 0.98f, std::string("key maths: ") + o.name + " stays (alpha > 98 %)");
	/* the edge: object mixed with the screen -> partial, in order */
	float prev = 1.0f;
	bool ordered = true, partial = false;
	for (int i = 1; i < 10; i++) {
		const float t = i / 10.0f; /* amount of screen */
		float m[3];
		for (int c = 0; c < 3; c++)
			m[c] = objs[0].c[c] * (1 - t) + bg[c] * t;
		const float a = myobs::KeyMatte(p, m);
		ordered = ordered && a <= prev + 1e-5f;
		partial = partial || (a > 0.1f && a < 0.9f);
		prev = a;
	}
	Check(ordered && partial, "key maths: a pixel mixed with the screen is partly transparent, less the more screen");
	{ /* mostly screen (70 %): partly transparent (screen subtraction then gives the object's own colour) */
		float m[3];
		for (int c = 0; c < 3; c++)
			m[c] = objs[0].c[c] * 0.3f + bg[c] * 0.7f;
		const float a = myobs::KeyMatte(p, m);
		float out[3];
		myobs::KeyPixel(p, a, m, out);
		Check(a > 0.2f && a < 0.8f, "key maths: 70 % screen -> alpha " + std::to_string(a));
		Check(GreenExcess(out) < GreenExcess(m) - 0.05f, "key maths: despill - less green in the semi-transparent zone");
		myobs::Key noSpill = key;
		noSpill.spill = 0.0f;
		float out0[3];
		myobs::KeyPixel(myobs::MakeKeyParams(noSpill), a, m, out0);
		Check(GreenExcess(out) <= GreenExcess(out0) + 1e-5f, "key maths: spill suppression removes green on top of screen subtraction");
		myobs::Key half = key;
		half.spill = 0.5f;
		float outH[3];
		myobs::KeyPixel(myobs::MakeKeyParams(half), a, m, outH);
		Check(GreenExcess(outH) < GreenExcess(out0) - 0.02f && GreenExcess(outH) > GreenExcess(out) + 0.02f,
		      "key maths: «spill suppression» 50 % lies between 0 % and 100 % on a semi-transparent edge (" + std::to_string(GreenExcess(out0)) +
			      " / " + std::to_string(GreenExcess(outH)) + " / " + std::to_string(GreenExcess(out)) + ")");
	}
	{ /* an opaque pixel whose alpha the shrink made small keeps its colour: no purple rim (green taken below zero) */
		float out[3];
		myobs::KeyPixel(p, 0.2f, objs[0].c, out);
		float worst = 0.0f;
		for (int c = 0; c < 3; c++)
			worst = std::max(worst, std::fabs(out[c] - objs[0].c[c]));
		Check(worst < 0.03f, "key maths: a shrunk edge of an opaque object keeps its colour, no purple rim (worst " + std::to_string(worst) + ")");
	}
	{ /* opaque skin with green spill: suppressed, luma kept; a neutral tone keeps the hue */
		const float spilled[3] = {0.70f, 0.72f, 0.45f};
		float out[3];
		myobs::KeyPixel(p, 1.0f, spilled, out);
		float y0, cb0, cr0, y1, cb1, cr1;
		myobs::KeyYCbCr(spilled, y0, cb0, cr0);
		myobs::KeyYCbCr(out, y1, cb1, cr1);
		Check(GreenExcess(out) < GreenExcess(spilled) - 0.02f && std::fabs(y1 - y0) < 1e-3f,
		      "key maths: spill on an opaque object removed, brightness (Y') kept");
		myobs::Key toned = key;
		toned.spillTone[0] = 0.9f; /* a warm replacement */
		toned.spillTone[1] = 0.6f;
		toned.spillTone[2] = 0.4f;
		float warm[3];
		myobs::KeyPixel(myobs::MakeKeyParams(toned), 1.0f, spilled, warm);
		Check(warm[0] - warm[2] > out[0] - out[2] + 0.01f, "key maths: the spill replaced by the chosen tone (warmer)");
		{ /* brightness where the spill was removed: 1 keeps Y', 0 = the plain channel subtraction (darker) */
			myobs::Key dark = key;
			dark.spillLuma = 0.0f;
			float plain[3];
			myobs::KeyPixel(myobs::MakeKeyParams(dark), 1.0f, spilled, plain);
			float y2, cb2, cr2;
			myobs::KeyYCbCr(plain, y2, cb2, cr2);
			Check(y2 < y0 - 0.01f && std::fabs(y1 - y0) < 1e-3f && GreenExcess(plain) < GreenExcess(spilled) - 0.02f,
			      "key maths: luma compensation - 0 % darkens the despilled pixel (" + std::to_string(y2) + " of " + std::to_string(y0) +
				      "), 100 % keeps its brightness");
		}
		const float yellow[3] = {0.95f, 0.85f, 0.10f};
		myobs::KeyPixel(p, 1.0f, yellow, out);
		Check(std::fabs(out[1] - yellow[1]) < 0.02f, "key maths: despill leaves yellow alone");
	}
	{ /* luma key */
		myobs::Key l = myobs::KeyPreset(3);
		l.lumaThreshold = 0.5f;
		l.lumaSoftness = 0.1f;
		const myobs::KeyParams lp = myobs::MakeKeyParams(l);
		const float dark[3] = {0.3f, 0.3f, 0.3f}, mid[3] = {0.5f, 0.5f, 0.5f}, bright[3] = {0.7f, 0.7f, 0.7f};
		const bool plain = myobs::KeyMatte(lp, dark) < 0.001f && std::fabs(myobs::KeyMatte(lp, mid) - 0.5f) < 0.01f && myobs::KeyMatte(lp, bright) > 0.999f;
		l.lumaInvert = true;
		const myobs::KeyParams li = myobs::MakeKeyParams(l);
		const bool inv = myobs::KeyMatte(li, dark) > 0.999f && myobs::KeyMatte(li, bright) < 0.001f;
		Check(plain && inv, "key maths: luma key by threshold (dark out, bright in; inverted the other way)");
	}
	{ /* clip black / white */
		myobs::Key c = key;
		c.clipBlack = 0.3f;
		c.clipWhite = 0.7f;
		const myobs::KeyParams cp = myobs::MakeKeyParams(c);
		float m[3];
		for (int k = 0; k < 3; k++)
			m[k] = objs[0].c[k] * 0.75f + bg[k] * 0.25f;
		const float a0 = myobs::KeyMatte(p, m), a1 = myobs::KeyMatte(cp, m);
		Check(std::fabs(a1 - std::clamp((a0 - 0.3f) / 0.4f, 0.0f, 1.0f)) < 1e-4f, "key maths: clip black / white are levels on the matte");
	}
	/* Bezier: a circle of four cubic segments (handle 0.5523 r) against the analytic circle */
	auto circle = [](float cx, float cy, float rx, float ry) {
		const float k = 0.5522847f;
		myobs::KeyMask m;
		const float px[4] = {cx + rx, cx, cx - rx, cx}, py[4] = {cy, cy + ry, cy, cy - ry};
		const float tx[4] = {0, -rx, 0, rx}, ty[4] = {ry, 0, -ry, 0}; /* tangent toward the next point */
		for (int i = 0; i < 4; i++) {
			myobs::KeyPoint q;
			q.x = px[i];
			q.y = py[i];
			q.curve = true;
			q.outX = tx[i] * k;
			q.outY = ty[i] * k;
			q.inX = -tx[i] * k;
			q.inY = -ty[i] * k;
			m.points.push_back(q);
		}
		return m;
	};
	{
		const myobs::KeyMask c = circle(0.5f, 0.5f, 0.25f, 0.25f);
		float worst = 0.0f;
		for (int seg = 0; seg < 4; seg++)
			for (int i = 0; i <= 8; i++) {
				float x, y;
				myobs::KeySegmentPoint(c.points[(size_t)seg], c.points[(size_t)(seg + 1) % 4], i / 8.0f, x, y);
				worst = std::max(worst, std::fabs(std::hypot(x - 0.5f, y - 0.5f) - 0.25f) / 0.25f);
			}
		Check(worst < 0.0003f, "key maths: Bezier mask on an analytic circle (worst radius error " + std::to_string(worst * 100) + " %)");
		std::vector<float> cov;
		myobs::RasterKeyMask(c, 400, 400, cov); /* r = 100 px around (200, 200) */
		bool inside = true, outside = true;
		for (int a = 0; a < 16; a++) {
			const float ang = a * 0.3927f;
			const int ix = (int)(200 + 96 * std::cos(ang)), iy = (int)(200 + 96 * std::sin(ang));
			const int ox = (int)(200 + 104 * std::cos(ang)), oy = (int)(200 + 104 * std::sin(ang));
			inside = inside && cov[(size_t)iy * 400 + ix] > 0.99f;
			outside = outside && cov[(size_t)oy * 400 + ox] < 0.01f;
		}
		double area = 0.0;
		for (float v : cov)
			area += v;
		const double exact = 3.14159265 * 100.0 * 100.0;
		Check(inside && outside && std::fabs(area - exact) / exact < 0.003,
		      "key maths: rasterised Bezier circle - inside 4 px from the edge 1, outside 0, area " + std::to_string(area / exact));
		/* an edge pixel's coverage = the analytic area of the circle in it (sampled finely) */
		double worstEdge = 0.0;
		for (int a = 0; a < 12; a++) {
			const float ang = 0.2f + a * 0.5f;
			const int ex = (int)(200 + 100 * std::cos(ang)), ey = (int)(200 + 100 * std::sin(ang));
			int in = 0;
			for (int sy = 0; sy < 32; sy++)
				for (int sx = 0; sx < 32; sx++)
					in += std::hypot(ex + (sx + 0.5) / 32.0 - 200.0, ey + (sy + 0.5) / 32.0 - 200.0) <= 100.0;
			worstEdge = std::max(worstEdge, std::fabs(cov[(size_t)ey * 400 + ex] - in / 1024.0));
		}
		Check(worstEdge < 0.08, "key maths: anti-aliased edge = analytic coverage of the pixel (worst " + std::to_string(worstEdge) + ")");
	}
	{ /* straight edges, feather, invert, add / subtract */
		myobs::KeyMask r;
		for (auto [x, y] : {std::pair{10.5f, 20.0f}, {60.0f, 20.0f}, {60.0f, 80.0f}, {10.5f, 80.0f}}) {
			myobs::KeyPoint q;
			q.x = x / 100.0f;
			q.y = y / 100.0f;
			r.points.push_back(q);
		}
		std::vector<float> cov;
		myobs::RasterKeyMask(r, 100, 100, cov);
		Check(std::fabs(cov[50 * 100 + 10] - 0.5f) < 0.01f && cov[50 * 100 + 30] > 0.999f && cov[50 * 100 + 70] < 0.001f,
		      "key maths: straight segments - an edge through the middle of a pixel covers it half");
		r.invert = true;
		myobs::RasterKeyMask(r, 100, 100, cov);
		Check(cov[50 * 100 + 30] < 0.001f && cov[50 * 100 + 70] > 0.999f, "key maths: an inverted mask is the outside");
		r.invert = false;
		/* feather 40 px at 1080 lines on a 1080-line grid: half at the edge, a gradual edge */
		myobs::KeyMask f = r;
		f.feather = 40.0f;
		std::vector<float> fc;
		myobs::RasterKeyMask(f, 1920, 1080, fc);
		const int edgeX = (int)(0.105f * 1920), row = 540 * 1920;
		const float atEdge = fc[(size_t)row + edgeX], in20 = fc[(size_t)row + edgeX + 20], out20 = fc[(size_t)row + edgeX - 20];
		Check(std::fabs(atEdge - 0.5f) < 0.06f && in20 > 0.85f && in20 < 0.999f && out20 < 0.15f && out20 > 0.001f,
		      "key maths: feather 40 px - half at the drawn line, soft on both sides (" + std::to_string(out20) + " / " + std::to_string(atEdge) +
			      " / " + std::to_string(in20) + ")");
		/* garbage A minus B; a holdout of its own */
		myobs::KeyMask b = circle(0.35f, 0.5f, 0.1f, 0.1f);
		b.subtract = true;
		myobs::KeyMask h = circle(0.8f, 0.5f, 0.1f, 0.1f);
		h.kind = myobs::MaskKind::Holdout;
		std::vector<float> g, hold;
		myobs::RasterKeyMasks({r, b, h}, 100, 100, g, hold);
		Check(g.size() == 10000 && hold.size() == 10000 && g[50 * 100 + 35] < 0.01f && g[50 * 100 + 55] > 0.99f && g[50 * 100 + 80] < 0.01f &&
			      hold[50 * 100 + 80] > 0.99f && hold[50 * 100 + 35] < 0.01f,
		      "key maths: masks add / subtract within their kind, garbage and holdout apart");
		Check(myobs::KeyHasMasks({r}, myobs::MaskKind::Garbage) && !myobs::KeyHasMasks({r}, myobs::MaskKind::Holdout),
		      "key maths: which kinds of masks a key has");
	}
	{ /* save / load */
		myobs::Key k = GreenKey();
		k.mode = myobs::KeyMode::Chroma;
		k.range = 0.2f;
		k.softness = 0.5f;
		k.gain = 1.3f;
		k.balance = 0.8f;
		k.spill = 0.6f;
		k.spillTone[0] = 0.8f;
		k.clipBlack = 0.1f;
		k.clipWhite = 0.9f;
		k.choke = -3.0f;
		k.blur = 2.5f;
		k.lumaThreshold = 0.3f;
		k.lumaInvert = true;
		k.bypass = true;
		myobs::KeyMask m = circle(0.3f, 0.4f, 0.1f, 0.2f);
		m.name = "Стойка";
		m.kind = myobs::MaskKind::Holdout;
		m.invert = true;
		m.subtract = true;
		m.feather = 12.0f;
		m.points[1].curve = false;
		k.masks.push_back(m);
		k.masks.push_back(myobs::KeyMask());
		const myobs::Key b = myobs::KeyFromJson(myobs::KeyToJson(k));
		const bool same = myobs::KeyToJson(b) == myobs::KeyToJson(k) && b.masks.size() == 2 && b.masks[0].name == "Стойка" &&
				  b.masks[0].kind == myobs::MaskKind::Holdout && b.masks[0].invert && b.masks[0].subtract && !b.masks[0].points[1].curve &&
				  b.masks[0].points[2].curve && std::fabs(b.masks[0].points[0].outY - m.points[0].outY) < 1e-6f && b.bypass && b.lumaInvert &&
				  std::fabs(b.choke + 3.0f) < 1e-6f && std::fabs(b.gain - 1.3f) < 1e-6f;
		Check(same, "key maths: save and load keep every setting, masks, points and handles");
		const myobs::Key bad = myobs::KeyFromJson("{\"gain\": 1e40, \"range\": -5, \"masks\": [{\"points\": [{\"x\": 1e30}]}]}");
		Check(bad.gain <= 4.0f && bad.range >= 0.0f && bad.masks.size() == 1 && std::isfinite(bad.masks[0].points[0].x),
		      "key maths: a damaged key is clamped, not taken as is");
	}
	Check(std::string(myobs::KeyPresetName(0)) == "Green screen" && myobs::KeyPreset(2).mode == myobs::KeyMode::Luma && myobs::KeyPreset(2).lumaInvert &&
		      !myobs::KeyPreset(3).lumaInvert && myobs::KeyPreset(1).screen[2] > myobs::KeyPreset(1).screen[1],
	      "key maths: presets green / blue / luma white / luma black");
}

/* ---- the filter on the GPU ---- */

struct Px {
	int r, g, b, a;
};

Px At(const std::vector<uint8_t> &px, uint32_t stride, int x, int y)
{
	const uint8_t *p = &px[(size_t)y * stride + (size_t)x * 4];
	return {p[0], p[1], p[2], p[3]};
}

/* the video colour of a read-back pixel (premultiplied linear written through sRGB) */
void Unpremul(const Px &p, float out[3])
{
	const float a = std::max(p.a / 255.0f, 1e-3f);
	const int c[3] = {p.r, p.g, p.b};
	for (int k = 0; k < 3; k++)
		out[k] = myobs::SrgbEncode(myobs::SrgbDecode(c[k] / 255.0f) / a);
}

std::vector<uint8_t> Read(obs_source_t *src, uint32_t &stride)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	return ReadSource(src, kW, kH, stride);
}

/* green excess in the semi-transparent zone: of the keyed picture and of the camera at the same pixels */
double EdgeGreen(const std::vector<uint8_t> &px, uint32_t stride, int *count, double *camera)
{
	const std::vector<uint8_t> in = MakePixels(0, kW, kH);
	double sum = 0.0, cam = 0.0;
	int n = 0;
	for (int y = 0; y < (int)kH; y++)
		for (int x = 0; x < (int)kW; x++) {
			const Px p = At(px, stride, x, y);
			if (p.a < 40 || p.a > 215)
				continue;
			float c[3];
			Unpremul(p, c);
			sum += GreenExcess(c);
			const uint8_t *q = &in[((size_t)y * kW + x) * 4];
			const float v[3] = {V(q[0]), V(q[1]), V(q[2])};
			cam += GreenExcess(v);
			n++;
		}
	if (count)
		*count = n;
	if (camera)
		*camera = n ? cam / n : 0.0;
	return n ? sum / n : 0.0;
}

void Run()
{
	const int cx = kW / 2, cy = kH / 2, r = kH / 4;
	obs_source_t *src = MakePic(0);
	uint32_t stride = 0;
	std::vector<uint8_t> px = Read(src, stride);
	Check(!px.empty() && At(px, stride, 5, 5).a == 255, "key GPU: the test frame without a key is opaque");

	myobs::SetInputKey(src, GreenKey());
	Check(myobs::HasInputKey(src), "key GPU: the key filter is on the input");
	px = Read(src, stride);
	int bgWorst = 0, objWorst = 255, soft = 0;
	for (auto [x, y] : {std::pair{5, 5}, {kW - 5, 5}, {5, kH - 5}, {kW - 5, kH - 5}, {kW / 2, 10}, {kW - 60, kH / 2}})
		bgWorst = std::max(bgWorst, At(px, stride, x, y).a);
	for (auto [x, y] : {std::pair{cx, cy}, {cx - r + 12, cy}, {cx + r - 12, cy}, {cx, cy - r + 12}, {(int)(kW * 0.12f), cy}})
		objWorst = std::min(objWorst, At(px, stride, x, y).a);
	for (int x = cx + r - 12; x <= cx + r + 12; x++) {
		const int a = At(px, stride, x, cy).a;
		soft += a > 12 && a < 243;
	}
	Check(bgWorst <= 5, "key GPU: the green background is removed (alpha " + std::to_string(bgWorst) + "/255 < 2 %)");
	Check(objWorst >= 250, "key GPU: the objects stay (alpha " + std::to_string(objWorst) + "/255 > 98 %)");
	Check(soft >= 3, "key GPU: a soft edge (" + std::to_string(soft) + " partly transparent pixels across the 12 px mixed edge)");
	{ /* the matte pass itself, and the window's views (Source / Matte) */
		std::vector<float> m;
		uint32_t mw = 0, mh = 0;
		const bool read = myobs::ReadKeyMatte(src, m, mw, mh);
		std::printf("  key matte texture: %s %ux%u, centre %.3f, corner %.3f\n", read ? "read" : "not read", mw, mh,
			    read ? m[(size_t)(mh / 2) * mw + mw / 2] : -1.0f, read ? m[5 * (size_t)mw + 5] : -1.0f);
		auto view = [&](myobs::KeyView v) {
			obs_enter_graphics();
			gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
			gs_stagesurf_t *stage = gs_stagesurface_create(kW, kH, GS_RGBA);
			std::vector<uint8_t> out;
			uint32_t ls = 0;
			if (tr && stage && gs_texrender_begin(tr, kW, kH)) {
				vec4 clear;
				vec4_zero(&clear);
				gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
				myobs::DrawKeyView(src, v, kW, kH);
				gs_texrender_end(tr);
				gs_stage_texture(stage, gs_texrender_get_texture(tr));
				uint8_t *d = nullptr;
				if (gs_stagesurface_map(stage, &d, &ls)) {
					out.assign(d, d + (size_t)ls * kH);
					gs_stagesurface_unmap(stage);
				}
			}
			if (stage)
				gs_stagesurface_destroy(stage);
			if (tr)
				gs_texrender_destroy(tr);
			obs_leave_graphics();
			return std::pair{out, ls};
		};
		const auto [sv, sls] = view(myobs::KeyView::Source);
		const auto [mv, mls] = view(myobs::KeyView::Matte);
		const bool views = !sv.empty() && !mv.empty();
		const Px s0 = views ? At(sv, sls, 5, 5) : Px{}, s1 = views ? At(sv, sls, cx, cy) : Px{};
		const Px m0 = views ? At(mv, mls, 5, 5) : Px{}, m1 = views ? At(mv, mls, cx, cy) : Px{};
		std::printf("  key views: source corner %d,%d,%d,%d centre %d,%d,%d,%d; matte corner %d centre %d\n", s0.r, s0.g, s0.b, s0.a, s1.r, s1.g,
			    s1.b, s1.a, m0.r, m1.r);
		Check(read && m[5 * (size_t)mw + 5] < 0.02f && m[(size_t)(mh / 2) * mw + mw / 2] > 0.98f, "key GPU: the matte pass (16-bit float texture)");
		Check(views && std::abs(s0.g - kBg[1]) <= 3 && s0.a == 255 && std::abs(s1.r - kSkin[0]) <= 3 && m0.r <= 5 && m1.r >= 250,
		      "key GPU: the window's views - the input as it comes in, the matte (white stays)");
	}
	{ /* the shader against the CPU reference along the edge */
		const myobs::KeyParams p = myobs::MakeKeyParams(GreenKey());
		const std::vector<uint8_t> in = MakePixels(0, kW, kH);
		int worst = 0;
		for (int x = cx + r - 12; x <= cx + r + 12; x++) {
			const uint8_t *q = &in[((size_t)cy * kW + x) * 4];
			const float v[3] = {V(q[0]), V(q[1]), V(q[2])};
			worst = std::max(worst, std::abs((int)std::lround(myobs::KeyMatte(p, v) * 255.0f) - At(px, stride, x, cy).a));
		}
		Check(worst <= 3, "key GPU: the matte equals the CPU reference across the edge (worst " + std::to_string(worst) + "/255)");
	}
	int edgeN = 0;
	double greenIn = 0.0;
	const double green1 = EdgeGreen(px, stride, &edgeN, &greenIn);
	myobs::Key noSpill = GreenKey();
	noSpill.spill = 0.0f;
	myobs::SetInputKey(src, noSpill);
	const double green0 = EdgeGreen(Read(src, stride), stride, nullptr, nullptr);
	Check(edgeN > 20 && green1 < greenIn - 0.05 && green1 < green0,
	      "key GPU: despill - less green in the semi-transparent zone (camera " + std::to_string(greenIn) + ", spill 0: " + std::to_string(green0) +
		      ", spill 1: " + std::to_string(green1) + ", " + std::to_string(edgeN) + " px)");

	/* garbage and holdout masks */
	auto rect = [](float x0, float y0, float x1, float y1, myobs::MaskKind kind, float feather = 0.0f) {
		myobs::KeyMask m;
		m.kind = kind;
		m.feather = feather;
		for (auto [x, y] : {std::pair{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}) {
			myobs::KeyPoint q;
			q.x = x;
			q.y = y;
			m.points.push_back(q);
		}
		return m;
	};
	myobs::Key masked = GreenKey();
	masked.masks.push_back(rect(0.0f, 0.2f, 0.25f, 0.8f, myobs::MaskKind::Garbage)); /* over the grey square */
	masked.masks.push_back(rect(0.80f, 0.05f, 0.95f, 0.25f, myobs::MaskKind::Holdout)); /* a piece of the screen kept */
	myobs::SetInputKey(src, masked);
	px = Read(src, stride);
	const int sq = At(px, stride, (int)(kW * 0.12f), cy).a, ball = At(px, stride, cx, cy).a;
	const int held = At(px, stride, (int)(kW * 0.87f), (int)(kH * 0.15f)).a, free = At(px, stride, (int)(kW * 0.87f), (int)(kH * 0.35f)).a;
	Check(sq <= 2 && ball >= 250, "key GPU: a garbage mask removes the object in its area (" + std::to_string(sq) + "), the rest stays (" + std::to_string(ball) + ")");
	Check(held >= 250 && free <= 5, "key GPU: a holdout mask protects its area from the key (" + std::to_string(held) + " / outside " + std::to_string(free) + ")");
	myobs::Key bez = GreenKey(); /* an inverted Bezier ellipse around the ball: only the ball survives */
	{
		myobs::KeyMask m;
		const float k = 0.5522847f, mx = 0.5f, my = 0.5f, rx = 0.25f, ry = 0.40f;
		const float px4[4] = {mx + rx, mx, mx - rx, mx}, py4[4] = {my, my + ry, my, my - ry};
		const float tx[4] = {0, -rx, 0, rx}, ty[4] = {ry, 0, -ry, 0};
		for (int i = 0; i < 4; i++) {
			myobs::KeyPoint q;
			q.x = px4[i];
			q.y = py4[i];
			q.curve = true;
			q.outX = tx[i] * k;
			q.outY = ty[i] * k;
			q.inX = -tx[i] * k;
			q.inY = -ty[i] * k;
			m.points.push_back(q);
		}
		m.invert = true;
		bez.masks.push_back(m);
		bez.masks.push_back(rect(0.0f, 0.0f, 1.0f, 1.0f, myobs::MaskKind::Holdout)); /* holdout everywhere ... */
		bez.masks.back().subtract = false;
		bez.masks.back().enabled = false; /* ... switched off */
	}
	myobs::SetInputKey(src, bez);
	px = Read(src, stride);
	Check(At(px, stride, (int)(kW * 0.12f), cy).a <= 2 && At(px, stride, cx, cy).a >= 250 && At(px, stride, 5, 5).a <= 5,
	      "key GPU: an inverted Bezier garbage mask - outside cut, the ball inside stays; a mask switched off does nothing");

	/* shrink / grow and edge blur */
	auto edgeAlpha = [&](const myobs::Key &k, int dx) {
		myobs::SetInputKey(src, k);
		const auto p2 = Read(src, stride);
		return At(p2, stride, cx + r + dx, cy).a;
	};
	myobs::Key grow = GreenKey();
	const int base5 = edgeAlpha(grow, 6), baseIn = edgeAlpha(grow, -4);
	grow.choke = 10.0f * 1080.0f / kH; /* 10 px of this frame */
	const int grown = edgeAlpha(grow, 6);
	grow.choke = -10.0f * 1080.0f / kH;
	const int shrunk = edgeAlpha(grow, -4);
	Check(base5 <= 20 && grown >= 240 && baseIn >= 240 && shrunk <= 20,
	      "key GPU: grow / shrink of the matte by 10 px (outside " + std::to_string(base5) + " -> " + std::to_string(grown) + ", inside " +
		      std::to_string(baseIn) + " -> " + std::to_string(shrunk) + ")");
	myobs::Key blurred = GreenKey();
	blurred.blur = 30.0f * 1080.0f / kH;
	myobs::SetInputKey(src, blurred);
	px = Read(src, stride);
	int softB = 0;
	for (int x = cx + r - 30; x <= cx + r + 30; x++) {
		const int a = At(px, stride, x, cy).a;
		softB += a > 12 && a < 243;
	}
	Check(softB > soft + 10, "key GPU: edge blur widens the soft edge (" + std::to_string(soft) + " -> " + std::to_string(softB) + " px)");

	{ /* the matte from the pixel and its neighbours: the key still works, the edge a little softer */
		myobs::Key n = GreenKey();
		n.noise = 1.0f;
		myobs::SetInputKey(src, n);
		px = Read(src, stride);
		int bg = 0, obj = 255, soft2 = 0;
		for (auto [x, y] : {std::pair{5, 5}, {kW - 5, kH - 5}, {kW / 2, 10}})
			bg = std::max(bg, At(px, stride, x, y).a);
		for (auto [x, y] : {std::pair{cx, cy}, {(int)(kW * 0.12f), cy}})
			obj = std::min(obj, At(px, stride, x, y).a);
		for (int x = cx + r - 14; x <= cx + r + 14; x++) {
			const int a = At(px, stride, x, cy).a;
			soft2 += a > 12 && a < 243;
		}
		Check(bg <= 5 && obj >= 250 && soft2 >= 3, "key GPU: noise averaging (background " + std::to_string(bg) + ", object " + std::to_string(obj) +
								   ", soft edge " + std::to_string(soft2) + " px)");
	}

	/* bypass: the input as it is */
	myobs::SetInputKeyBypass(src, true);
	px = Read(src, stride);
	Check(At(px, stride, 5, 5).a == 255 && myobs::InputKey(src).bypass, "key GPU: off (bypass) - the input as it is, the settings kept");
	myobs::SetInputKeyBypass(src, false);

	/* first the key, then the colour: a grey grade (saturation 0) does not stop the green from being keyed */
	myobs::SetInputKey(src, GreenKey());
	myobs::Grade grey;
	grey.saturation = 0.0f;
	myobs::SetInputGrade(src, grey);
	/* index 0 of the filter list is drawn last: the key must have a higher index than the colour */
	auto order = [](obs_source_t *s) {
		obs_source_t *k = obs_source_get_filter_by_name(s, "MyOBS Key"), *g = obs_source_get_filter_by_name(s, "MyOBS Color");
		const std::pair<int, int> o{k ? obs_source_filter_get_index(s, k) : -1, g ? obs_source_filter_get_index(s, g) : -1};
		obs_source_release(k);
		obs_source_release(g);
		return o;
	};
	px = Read(src, stride);
	const auto o1 = order(src);
	Check(o1.first > o1.second && o1.second >= 0 && At(px, stride, 5, 5).a <= 5 && At(px, stride, cx, cy).a >= 250 &&
		      std::abs(At(px, stride, cx, cy).r - At(px, stride, cx, cy).g) <= 3,
	      "key GPU: first the key, then the colour (grey grade on a keyed input: background still out, object grey)");
	obs_source_t *src2 = MakePic(0);
	myobs::SetInputGrade(src2, grey);
	myobs::SetInputKey(src2, GreenKey()); /* key added after the grade */
	const auto o2 = order(src2);
	px = Read(src2, stride);
	Check(o2.first > o2.second && At(px, stride, 5, 5).a <= 5, "key GPU: a key added after the colour still goes before it");
	myobs::SetInputGrade(src, myobs::Grade());

	/* save / load through the filter settings (the project) */
	myobs::Key saved = masked;
	saved.gain = 1.25f;
	myobs::SetInputKey(src, saved);
	Check(myobs::KeyToJson(myobs::InputKey(src)) == myobs::KeyToJson(saved), "key GPU: the input's key reads back as set (project)");
	obs_source_t *src3 = MakePic(0);
	myobs::SetInputKey(src3, myobs::KeyFromJson(myobs::KeyToJson(myobs::InputKey(src))));
	px = Read(src3, stride);
	Check(At(px, stride, (int)(kW * 0.12f), cy).a <= 2 && At(px, stride, (int)(kW * 0.87f), (int)(kH * 0.15f)).a >= 250,
	      "key GPU: a key loaded from the project keys the same way (masks included)");
	myobs::RemoveInputKey(src3);
	px = Read(src3, stride);
	Check(!myobs::HasInputKey(src3) && At(px, stride, 5, 5).a == 255, "key GPU: key removed - the input opaque again");

	/* luma key on a grey ramp */
	obs_source_t *ramp = MakePic(1);
	myobs::Key lk = myobs::KeyPreset(3);
	lk.lumaThreshold = 0.5f;
	lk.lumaSoftness = 0.1f;
	myobs::SetInputKey(ramp, lk);
	px = Read(ramp, stride);
	auto xOf = [](float v) { return (int)std::lround(v * (kW - 1)); };
	const bool lumaOk = At(px, stride, xOf(0.40f), cy).a <= 3 && At(px, stride, xOf(0.60f), cy).a >= 252 &&
			    std::abs(At(px, stride, xOf(0.5f), cy).a - 128) <= 12;
	lk.lumaInvert = true;
	myobs::SetInputKey(ramp, lk);
	px = Read(ramp, stride);
	const bool invOk = At(px, stride, xOf(0.40f), cy).a >= 252 && At(px, stride, xOf(0.60f), cy).a <= 3;
	Check(lumaOk && invOk, "key GPU: luma key by threshold on a grey ramp (and inverted)");

	/* transparency into a layer: a keyed input as a layer of a blue input - blue shows around the ball */
	{
		obs_source_t *blue = MakeRect(0, 0, kW, kH, 0x0000FF);
		obs_source_t *fg = MakePic(0);
		myobs::SetInputKey(fg, GreenKey());
		{
			myobs::Switcher sw;
			sw.AddInput(blue, "Blue");
			sw.AddInput(fg, "Keyed");
			myobs::LayerSpec l;
			l.input = fg;
			l.transition = myobs::LayerSpec::Transition::Cut;
			sw.SetLayer(0, 0, l);
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			px = ReadSource(sw.InputScene(0), kW, kH, stride);
			const Px corner = At(px, stride, 5, 5), ball = At(px, stride, cx, cy);
			Check(!px.empty() && corner.b >= 245 && corner.g <= 10 && ball.r >= 200 && ball.b <= 150,
			      "key GPU: a keyed input as a layer - the input under it shows through the removed background");
			Check(At(ReadSource(sw.InputScene(1), kW, kH, stride), stride, 5, 5).a <= 5, "key GPU: the keyed input's own picture has alpha (overlays, MERGE, NDI)");
		}
		obs_source_release(blue);
		obs_source_release(fg);
	}

	/* the cost: a 1080p key with two masks, shrink and blur, rendered and waited for */
	{
		obs_source_t *hd = MakePic(0, 1920, 1080);
		myobs::Key k = masked;
		k.choke = -2.0f;
		k.blur = 3.0f;
		auto timeRenders = [&](int n) {
			obs_enter_graphics();
			gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
			gs_stagesurf_t *stage = gs_stagesurface_create(1920, 1080, GS_RGBA);
			double ms = -1.0;
			auto once = [&]() {
				gs_texrender_reset(tr);
				if (!gs_texrender_begin(tr, 1920, 1080))
					return;
				vec4 clear;
				vec4_zero(&clear);
				gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
				gs_ortho(0.0f, 1920.0f, 0.0f, 1080.0f, -100.0f, 100.0f);
				obs_source_video_render(hd);
				gs_texrender_end(tr);
			};
			auto wait = [&]() { /* the GPU has finished when the copy maps */
				gs_stage_texture(stage, gs_texrender_get_texture(tr));
				uint8_t *d = nullptr;
				uint32_t ls = 0;
				if (gs_stagesurface_map(stage, &d, &ls))
					gs_stagesurface_unmap(stage);
			};
			if (tr && stage) {
				once();
				wait(); /* shaders and textures made */
				const uint64_t t0 = os_gettime_ns();
				for (int i = 0; i < n; i++)
					once();
				wait();
				ms = (os_gettime_ns() - t0) / 1e6 / n;
			}
			if (stage)
				gs_stagesurface_destroy(stage);
			if (tr)
				gs_texrender_destroy(tr);
			obs_leave_graphics();
			return ms;
		};
		const double plain = timeRenders(8);
		myobs::SetInputKey(hd, k);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		myobs::SetKeyTiming(true);
		const double keyed = timeRenders(8);
		std::this_thread::sleep_for(std::chrono::milliseconds(300)); /* GPU timers are read three engine frames later */
		timeRenders(1);
		const double extra = keyed - plain;
		std::printf("  key 1080p: %.2f ms per render with the key, %.2f ms without (key %.2f ms; software renderer on CI)\n", keyed, plain, extra);
		bool listed = false;
		for (const myobs::KeyCost &c : myobs::KeyCosts())
			if (c.width == 1920 && c.height == 1080) {
				listed = true;
				std::printf("  key cost listed: %s, %ux%u, CPU %.3f ms/frame, %.1f renders/frame, GPU %.3f ms\n", c.input.c_str(), c.width, c.height, c.cpuMs,
					    c.renders, c.gpuMs);
			}
		myobs::SetKeyTiming(false);
		Check(keyed > 0.0 && extra < 400.0, "key GPU: a 1080p key (masks, shrink, blur) costs " + std::to_string(extra) + " ms per render (software renderer)");
		Check(listed, "key GPU: the key's cost is listed for «Аналитика»");
		obs_source_release(hd);
	}
	obs_source_release(ramp);
	obs_source_release(src3);
	obs_source_release(src2);
	obs_source_release(src);
}

/* ---- «AI: человек»: the network (ONNX Runtime + RVM, bin/64bit/ai) on the processor ----
 * The CI machine has no DirectX 12 video card worth the name, so MYOBS_AI_CPU forces the processor; the
 * plumbing is the same: frames go to the worker, a matte comes back and is drawn on its own frame. */
void Ai()
{
	{ /* sizes fed to the network: the long side, the aspect kept, even sizes */
		for (int q = 0; q < 3; q++) {
			const myobs::AiSize z = myobs::AiSizeFor((myobs::AiQuality)q, 1920, 1080);
			const myobs::AiSize v = myobs::AiSizeFor((myobs::AiQuality)q, 1080, 1920);
			std::printf("  ai size %s: 1920x1080 -> %ux%u ratio %.2f; 1080x1920 -> %ux%u\n", myobs::AiQualityName((myobs::AiQuality)q), z.w, z.h,
				    z.ratio, v.w, v.h);
			Check(z.w == v.h && z.h == v.w && z.w <= 1920 && z.w >= 960 && z.w % 2 == 0 && z.h % 2 == 0 && std::abs((float)z.w / z.h - 16.0f / 9.0f) < 0.02f &&
				      z.ratio > 0.2f && z.ratio <= 1.0f,
			      std::string("ai: the network's picture for «") + myobs::AiQualityName((myobs::AiQuality)q) + "» keeps the aspect");
		}
		const myobs::AiSize little = myobs::AiSizeFor(myobs::AiQuality::Max, 640, 360);
		Check(little.w <= 640 + 16 && little.h <= 360 + 16, "ai: a small input is not blown up for the network (" + std::to_string(little.w) + "x" + std::to_string(little.h) + ")");
	}
	std::string why;
	const bool have = myobs::AiAvailable(&why);
	std::printf("  ai runtime: %s %s (dir %s)\n", have ? "found" : "NOT found", why.c_str(), myobs::AiDir().c_str());
#ifdef _WIN32
	Check(have, "ai: ONNX Runtime and the RVM network are installed next to the program (bin/64bit/ai)");
	_putenv_s("MYOBS_AI_CPU", "1");
#endif
	if (!have)
		return;
	obs_source_t *src = MakePic(0);
	myobs::Key k = GreenKey();
	k.mode = myobs::KeyMode::Ai;
	k.aiQuality = 0;
	myobs::SetInputKey(src, k);
	uint32_t stride = 0;
	std::vector<uint8_t> px = Read(src, stride);
	Check(!px.empty() && At(px, stride, 5, 5).a == 255, "ai: before the network answers the picture stays whole (opaque), never a hole");
	/* frames keep coming (each Read on a new engine frame) until the worker has answered */
	const uint64_t t0 = os_gettime_ns();
	bool done = false;
	while (!done && os_gettime_ns() - t0 < 60000000000ULL) {
		Read(src, stride);
		os_sleep_ms(40);
		done = myobs::WaitInputAi(src, 1);
	}
	myobs::AiStatus s;
	const bool st = myobs::InputAiStatus(src, s);
	std::printf("  ai status: %s ready %d gpu %d device «%s» %.1f ms %.1f fps dropped %llu error «%s» (%.1f s)\n", st ? "read" : "none", s.ready, s.gpu,
		    s.device.c_str(), s.ms, s.fps, (unsigned long long)s.dropped, s.error.c_str(), (os_gettime_ns() - t0) / 1e9);
	Check(st && s.ready && s.error.empty(), "ai: the network started (" + (s.error.empty() ? std::string("no error") : s.error) + ")");
	Check(done && s.ms > 0.0, "ai: the network answers frames (" + std::to_string(s.ms) + " ms a frame on the processor)");
	/* a few more frames: the matte drawn now comes from the network */
	for (int i = 0; i < 10; i++) {
		px = Read(src, stride);
		os_sleep_ms(40);
	}
	px = Read(src, stride);
	if (!px.empty()) {
		int lo = 255, hi = 0;
		for (auto [x, y] : {std::pair{5, 5}, {kW - 5, 5}, {5, kH - 5}, {kW - 5, kH - 5}, {kW / 2, kH / 2}}) {
			lo = std::min(lo, (int)At(px, stride, x, y).a);
			hi = std::max(hi, (int)At(px, stride, x, y).a);
		}
		/* a synthetic picture has no person: what the network makes of it is only shown, not judged */
		std::printf("  ai matte on the synthetic picture: alpha %d..%d (corners, centre)\n", lo, hi);
	}
	Check(!px.empty(), "ai: the keyed picture is read back with the network on");
	{ /* the sound waits as long as the picture: the AI share on top of the operator's own delay */
		const int64_t ai = myobs::InputAiAudioDelayNs(src);
		myobs::SetInputSoundDelayNs(src, 100000000LL);
		std::printf("  ai sound delay: %.1f ms, operator 100 ms, sync offset %.1f ms\n", ai / 1e6, obs_source_get_sync_offset(src) / 1e6);
		Check(ai > 0 && ai < 1000000000LL, "ai: the sound of the input waits as long as its picture (" + std::to_string(ai / 1000000) + " ms)");
		Check(myobs::InputSoundDelayNs(src) == 100000000LL && obs_source_get_sync_offset(src) == 100000000LL + myobs::InputAiAudioDelayNs(src),
		      "ai: the operator's delay stays his own, the AI share comes on top");
	}
	{ /* quality changes restart nothing visible: the key keeps drawing */
		k.aiQuality = 2;
		myobs::SetInputKey(src, k);
		for (int i = 0; i < 5; i++) {
			px = Read(src, stride);
			os_sleep_ms(40);
		}
		Check(!px.empty(), "ai: «Maximum» accuracy keeps drawing");
	}
	k.mode = myobs::KeyMode::Chroma;
	myobs::SetInputKey(src, k);
	px = Read(src, stride);
	Check(!px.empty() && At(px, stride, 5, 5).a <= 5, "ai: back to the chroma key - the network is left, the green is removed again");
	Check(obs_source_get_sync_offset(src) == 100000000LL && myobs::InputAiAudioDelayNs(src) == 0,
	      "ai: back to the chroma key - the sound has only the operator's delay again (" + std::to_string(obs_source_get_sync_offset(src) / 1000000) + " ms)");
	obs_source_release(src);
}

/* ---- «Метки ИИ»: objects picked by a click (Segment Anything 2.1, bin/64bit/ai) ----
 * CPU: the object mask's storage and the keep / remove coverage. GPU: a kept object stays opaque and a removed
 * one goes, in the chroma key. The network (on the processor, MYOBS_AI_CPU): a bright rectangle on a flat
 * background, a point inside - its mask. */
void Marks()
{
	{ /* storage: run-length in base64, exact round trip; a broken one gives nothing */
		std::vector<uint8_t> m(320 * 180, 0);
		for (int y = 40; y < 120; y++)
			for (int x = 100; x < 200; x++)
				m[(size_t)y * 320 + x] = x == 100 || x == 199 ? 128 : 255;
		const std::string enc = myobs::EncodeKeyObjectMask(m);
		const std::vector<uint8_t> dec = myobs::DecodeKeyObjectMask(enc, m.size());
		std::printf("  marks: a 320x180 mask stored in %zu characters\n", enc.size());
		Check(dec == m && enc.size() < 2000, "marks: an object's mask is stored compactly and read back exactly");
		Check(myobs::DecodeKeyObjectMask(enc, m.size() + 1).empty(), "marks: a mask of the wrong size is refused");
		myobs::Key k = GreenKey();
		myobs::KeyObject o;
		o.name = "Desk";
		o.remove = true;
		o.marks = {{0.4f, 0.5f, true}, {0.1f, 0.2f, false}};
		o.mask = m;
		o.maskW = 320;
		o.maskH = 180;
		k.objects.push_back(o);
		const myobs::Key back = myobs::KeyFromJson(myobs::KeyToJson(k));
		Check(back.objects.size() == 1 && back.objects[0].name == "Desk" && back.objects[0].remove && back.objects[0].marks.size() == 2 &&
			      !back.objects[0].marks[1].positive && std::abs(back.objects[0].marks[0].x - 0.4f) < 1e-4f && back.objects[0].mask == m &&
			      back.objects[0].maskW == 320,
		      "marks: objects, their points and masks are saved with the key");
		std::vector<float> keep, rem;
		myobs::RasterKeyObjects(back.objects, 640, 360, keep, rem);
		Check(keep.empty() && rem.size() == 640 * 360 && rem[(size_t)160 * 640 + 300] > 0.99f && rem[(size_t)10 * 640 + 10] < 0.01f,
		      "marks: a removed object's coverage at another size (the mask resampled)");
	}
	{ /* the mask picker of the decoder: one point - the best guess, several - the single answer */
		const float iou[4] = {0.5f, 0.6f, 0.9f, 0.7f};
		Check(myobs::SegPickMask(iou, 4, 1) == 2 && myobs::SegPickMask(iou, 4, 3) == 0, "marks: which of the network's masks is used");
		std::vector<float> lg(16 * 16, -8.0f);
		for (int y = 4; y < 12; y++)
			for (int x = 4; x < 12; x++)
				lg[(size_t)y * 16 + x] = 8.0f;
		std::vector<uint8_t> up;
		myobs::SegMaskFromLogits(lg.data(), 16, 16, 64, 64, up);
		Check(up.size() == 64 * 64 && up[32 * 64 + 32] == 255 && up[2 * 64 + 2] == 0, "marks: the network's low-resolution answer upscaled");
	}
	/* GPU: the key with a kept and a removed object */
	obs_source_t *src = MakePic(0);
	const int cx = kW / 2, cy = kH / 2;
	myobs::Key k = GreenKey();
	myobs::KeyObject keep, rem;
	keep.name = "kept";
	keep.maskW = 160;
	keep.maskH = 90;
	keep.mask.assign(160 * 90, 0);
	for (int y = 0; y < 20; y++) /* the top-left corner of the green background */
		for (int x = 0; x < 30; x++)
			keep.mask[(size_t)y * 160 + x] = 255;
	rem = keep;
	rem.name = "removed";
	rem.remove = true;
	std::fill(rem.mask.begin(), rem.mask.end(), 0);
	for (int y = 35; y < 55; y++) /* the middle of the round object */
		for (int x = 70; x < 90; x++)
			rem.mask[(size_t)y * 160 + x] = 255;
	k.objects = {keep, rem};
	myobs::SetInputKey(src, k);
	uint32_t stride = 0;
	std::vector<uint8_t> px = Read(src, stride);
	px = Read(src, stride);
	const int aKeep = px.empty() ? -1 : At(px, stride, kW / 40, kH / 40).a, aRem = px.empty() ? -1 : At(px, stride, cx, cy).a;
	const int aBg = px.empty() ? -1 : At(px, stride, kW - 5, kH - 5).a;
	std::printf("  marks GPU: kept background corner alpha %d, removed object centre %d, other background %d\n", aKeep, aRem, aBg);
	Check(aKeep >= 250, "marks GPU: a kept object stays opaque where the chroma key removed it");
	Check(aRem <= 5, "marks GPU: a removed object goes where the chroma key kept it");
	Check(aBg <= 5, "marks GPU: the rest of the key is unchanged");
	/* the input as it comes into the key, for the network */
	std::vector<uint8_t> snap;
	uint32_t sw = 0, sh = 0;
	bool got = false;
	for (int i = 0; i < 20 && !got; i++) {
		Read(src, stride);
		got = myobs::SnapshotKeyInput(src, snap, sw, sh, 1024); /* 640 x 360: never blown up */
	}
	const bool snapOk = got && sw == kW && sh == kH && snap.size() == (size_t)sw * sh * 4;
	const uint8_t *c0 = snapOk ? &snap[((size_t)(sh / 2) * sw + sw / 2) * 4] : nullptr;
	std::printf("  marks snapshot: %s %ux%u centre %d,%d,%d\n", got ? "taken" : "NOT taken", sw, sh, c0 ? c0[0] : -1, c0 ? c0[1] : -1, c0 ? c0[2] : -1);
	Check(snapOk && std::abs(c0[0] - kSkin[0]) <= 4 && std::abs(c0[1] - kSkin[1]) <= 4, "marks: the picture of the input for the network (sRGB, scaled)");
	obs_source_release(src);

	std::string why;
	const bool have = myobs::AiAvailable(&why);
#ifdef _WIN32
	_putenv_s("MYOBS_AI_CPU", "1");
#endif
	if (!have) {
		std::printf("  marks: no ONNX Runtime (%s) - the network is not tried\n", why.c_str());
		return;
	}
	/* a bright rectangle on a flat background */
	const uint32_t w = 960, h = 540;
	std::vector<uint8_t> img((size_t)w * h * 4, 255);
	const uint32_t rx0 = 300, rx1 = 620, ry0 = 150, ry1 = 400;
	for (uint32_t y = 0; y < h; y++)
		for (uint32_t x = 0; x < w; x++) {
			uint8_t *p = &img[((size_t)y * w + x) * 4];
			const bool in = x >= rx0 && x < rx1 && y >= ry0 && y < ry1;
			p[0] = in ? 235 : 70;
			p[1] = in ? 225 : 90;
			p[2] = in ? 200 : 110;
		}
	myobs::AiSegmenter seg;
	seg.SetImage(img.data(), w, h, w * 4);
	seg.Request(7, {{(rx0 + rx1) * 0.5f / w, (ry0 + ry1) * 0.5f / h, true}}, w, h);
	const uint64_t t0 = os_gettime_ns();
	const bool idle = seg.WaitIdle(240000);
	myobs::SegResult r;
	const bool res = seg.Take(r);
	const myobs::SegStatus s = seg.Status();
	std::printf("  marks network: %s, device «%s», picture %.0f ms, object %.0f ms, error «%s» (%.1f s)\n", s.ready ? "ready" : "NOT ready", s.device.c_str(),
		    s.encodeMs, s.decodeMs, (res ? r.error : s.error).c_str(), (os_gettime_ns() - t0) / 1e9);
	Check(idle && res && r.id == 7 && r.error.empty(), "marks: the network (Segment Anything 2.1) answers a click (" + (res ? r.error : s.error) + ")");
	if (!res || !r.error.empty())
		return;
	Check(r.w == w && r.h == h && r.mask.size() == (size_t)w * h, "marks: the mask has the asked size");
	size_t inter = 0, uni = 0;
	for (uint32_t y = 0; y < h; y++)
		for (uint32_t x = 0; x < w; x++) {
			const bool a = r.mask[(size_t)y * w + x] >= 128, b = x >= rx0 && x < rx1 && y >= ry0 && y < ry1;
			inter += a && b;
			uni += a || b;
		}
	const double iou = uni ? (double)inter / uni : 0.0;
	std::printf("  marks network: the rectangle's mask IoU %.3f (score %.2f)\n", iou, r.score);
	Check(r.mask[(size_t)((ry0 + ry1) / 2) * w + (rx0 + rx1) / 2] >= 128, "marks: the point clicked is inside its object's mask");
	Check(iou > 0.8, "marks: the mask covers the rectangle clicked (IoU " + std::to_string(iou) + " > 0.8)");
	/* a second object on the same picture: only the decoder runs */
	seg.Request(8, {{0.05f, 0.05f, true}, {(rx0 + rx1) * 0.5f / w, (ry0 + ry1) * 0.5f / h, false}}, w / 2, h / 2);
	seg.WaitIdle(60000);
	const bool res2 = seg.Take(r);
	std::printf("  marks network: background with «not the rectangle»: %s, %ux%u, object %.0f ms\n", res2 ? "done" : "none", r.w, r.h, seg.Status().decodeMs);
	Check(res2 && r.error.empty() && r.w == w / 2 && r.mask[(size_t)(h / 4) * (w / 2) + w / 4] < 128,
	      "marks: «not this» keeps the clicked-off rectangle out of the background's mask");
}

} // namespace keytest
