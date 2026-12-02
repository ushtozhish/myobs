/* Tests of the input layers (core/layers.hpp) and the colour correction (core/colorgrade.hpp).
 * Included by myobs-tests.cpp inside its anonymous namespace (uses Check, ReadSource, kW, kH).
 *
 *   TestColorMath  - CPU maths, no engine: identity, lift / gamma / gain, contrast, saturation, hue,
 *                    white balance, curves, .cube parsing, LUT trilinear against an independent
 *                    implementation in this file.
 *   TestColorGpu   - the shader against the CPU reference: a grid of 144 colours through the filter,
 *                    several grades (wheels, curves, 1D and 3D LUT with intensity), every cell read back.
 *   TestLayers     - layered input rendered and read back: order, positions, scale, opacity, visibility,
 *                    fade, swap, trigger action, recursion guard, sound of layers following the host.
 */

/* ---- test picture: a grid of known colours, or one rectangle on transparency ---- */

struct Swatch {
	gs_texture_t *tex = nullptr;
};

inline void SwatchColor(int i, uint8_t rgb[3])
{
	/* greys first (0, 16, ... 255), then a spread of colours */
	if (i < 18) {
		const int v = std::min(255, i * 15);
		rgb[0] = rgb[1] = rgb[2] = (uint8_t)v;
		return;
	}
	rgb[0] = (uint8_t)((i * 53 + 17) % 256);
	rgb[1] = (uint8_t)((i * 97 + 101) % 256);
	rgb[2] = (uint8_t)((i * 151 + 29) % 256);
}

constexpr int kSwatchCell = 40; /* 16 x 9 cells on 640 x 360 */

void *SwatchCreate(obs_data_t *s, obs_source_t *)
{
	auto *w = new Swatch();
	std::vector<uint8_t> px((size_t)kW * kH * 4, 0);
	const int mode = (int)obs_data_get_int(s, "mode");
	if (mode == 0) {
		for (int y = 0; y < (int)kH; y++)
			for (int x = 0; x < (int)kW; x++) {
				uint8_t c[3];
				SwatchColor((y / kSwatchCell) * (kW / kSwatchCell) + x / kSwatchCell, c);
				uint8_t *p = &px[((size_t)y * kW + x) * 4];
				p[0] = c[0];
				p[1] = c[1];
				p[2] = c[2];
				p[3] = 255;
			}
	} else {
		const int rx = (int)obs_data_get_int(s, "x"), ry = (int)obs_data_get_int(s, "y");
		const int rw = (int)obs_data_get_int(s, "w"), rh = (int)obs_data_get_int(s, "h");
		const uint32_t col = (uint32_t)obs_data_get_int(s, "color"); /* 0xRRGGBB */
		for (int y = std::max(0, ry); y < std::min((int)kH, ry + rh); y++)
			for (int x = std::max(0, rx); x < std::min((int)kW, rx + rw); x++) {
				uint8_t *p = &px[((size_t)y * kW + x) * 4];
				p[0] = (uint8_t)(col >> 16);
				p[1] = (uint8_t)(col >> 8);
				p[2] = (uint8_t)col;
				p[3] = 255;
			}
	}
	obs_enter_graphics();
	const uint8_t *data = px.data();
	w->tex = gs_texture_create(kW, kH, GS_RGBA, 1, &data, 0);
	obs_leave_graphics();
	return w;
}

void SwatchDestroy(void *d)
{
	auto *w = static_cast<Swatch *>(d);
	obs_enter_graphics();
	if (w->tex)
		gs_texture_destroy(w->tex);
	obs_leave_graphics();
	delete w;
}

void SwatchRender(void *d, gs_effect_t *effect)
{
	auto *w = static_cast<Swatch *>(d);
	if (!w->tex)
		return;
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), w->tex);
	gs_draw_sprite(w->tex, 0, kW, kH);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

void RegisterSwatch()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	for (int audio = 0; audio < 2; audio++) {
		obs_source_info info = {};
		info.id = audio ? "myobs_test_swatch_audio" : "myobs_test_swatch";
		info.type = OBS_SOURCE_TYPE_INPUT;
		info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB | (audio ? OBS_SOURCE_AUDIO : 0);
		info.get_name = [](void *) { return "Test swatch"; };
		info.create = SwatchCreate;
		info.destroy = SwatchDestroy;
		info.get_width = [](void *) { return kW; };
		info.get_height = [](void *) { return kH; };
		info.video_render = SwatchRender;
		obs_register_source(&info);
	}
}

obs_source_t *MakeRect(int x, int y, int w, int h, uint32_t rgb, bool audio = false)
{
	RegisterSwatch();
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "mode", 1);
	obs_data_set_int(s, "x", x);
	obs_data_set_int(s, "y", y);
	obs_data_set_int(s, "w", w);
	obs_data_set_int(s, "h", h);
	obs_data_set_int(s, "color", rgb);
	obs_source_t *src = obs_source_create_private(audio ? "myobs_test_swatch_audio" : "myobs_test_swatch", "rect", s);
	obs_data_release(s);
	return src;
}

/* ---- CPU maths ---- */

bool Near(float a, float b, float eps = 1e-4f)
{
	return std::fabs(a - b) <= eps;
}

/* the grade of one video-gamma value through ApplyGrade (which works on linear light) */
void GradeVideo(const myobs::Grade &g, const myobs::CubeLut *lut, const float in[3], float out[3])
{
	const myobs::GradeParams p = myobs::MakeParams(g, lut);
	const std::vector<float> curves = myobs::BakeCurves(g);
	float v[3];
	for (int c = 0; c < 3; c++)
		v[c] = myobs::SrgbDecode(in[c]);
	myobs::ApplyGrade(p, lut, curves, v);
	for (int c = 0; c < 3; c++)
		out[c] = myobs::SrgbEncode(v[c]);
}

/* an independent trilinear interpolation (written out per corner, not shared with the core) */
void RefTrilinear(const myobs::CubeLut &l, const float in[3], float out[3])
{
	const int n = l.size;
	double p[3];
	int i[3];
	double f[3];
	for (int c = 0; c < 3; c++) {
		p[c] = std::clamp((double)in[c], 0.0, 1.0) * (n - 1);
		i[c] = std::min((int)p[c], n - 2);
		f[c] = p[c] - i[c];
	}
	for (int c = 0; c < 3; c++) {
		double sum = 0.0;
		for (int corner = 0; corner < 8; corner++) {
			const int dr = corner & 1, dg = (corner >> 1) & 1, db = (corner >> 2) & 1;
			const double w = (dr ? f[0] : 1 - f[0]) * (dg ? f[1] : 1 - f[1]) * (db ? f[2] : 1 - f[2]);
			const size_t idx = (((size_t)(i[2] + db) * n + (i[1] + dg)) * n + (i[0] + dr)) * 3 + c;
			sum += w * l.data[idx];
		}
		out[c] = (float)sum;
	}
}

/* a 3D LUT of a smooth non-linear function, as .cube text */
std::string MakeCubeText(int n, bool is3d)
{
	std::string t = "TITLE \"MyOBS test\"\n# comment\n";
	t += is3d ? "LUT_3D_SIZE " + std::to_string(n) + "\n" : "LUT_1D_SIZE " + std::to_string(n) + "\n";
	t += "DOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n";
	char line[96];
	if (is3d) {
		for (int b = 0; b < n; b++)
			for (int g = 0; g < n; g++)
				for (int r = 0; r < n; r++) {
					const double R = (double)r / (n - 1), G = (double)g / (n - 1), B = (double)b / (n - 1);
					std::snprintf(line, sizeof(line), "%.6f %.6f %.6f\n", 0.9 * R + 0.1 * G * B, G * G, std::sqrt(B) * 0.8 + 0.2 * R);
					t += line;
				}
	} else {
		for (int i = 0; i < n; i++) {
			const double x = (double)i / (n - 1);
			std::snprintf(line, sizeof(line), "%.6f %.6f %.6f\n", x * x, std::sqrt(x), 1.0 - x);
			t += line;
		}
	}
	return t;
}

void TestColorMath()
{
	using myobs::Grade;
	const float samples[][3] = {{0, 0, 0}, {1, 1, 1}, {0.5f, 0.5f, 0.5f}, {0.2f, 0.6f, 0.9f}, {0.95f, 0.1f, 0.3f}};
	bool ok = true;
	for (auto &s : samples) {
		float o[3];
		GradeVideo(Grade(), nullptr, s, o);
		for (int c = 0; c < 3; c++)
			ok = ok && Near(o[c], s[c], 2e-5f);
	}
	Check(ok, "colour math: an untouched grade changes nothing");
	Check(Grade().IsIdentity(), "colour math: a new grade is identity (the filter skips itself)");
	{
		Grade g;
		g.gain.master = 2.0f;
		float in[3] = {0.1f, 0.25f, 0.4f}, o[3];
		GradeVideo(g, nullptr, in, o);
		Check(Near(o[0], 0.2f) && Near(o[1], 0.5f) && Near(o[2], 0.8f), "colour math: gain 2 doubles the video value, black stays");
	}
	{
		Grade g;
		g.lift.master = 0.1f;
		float black[3] = {0, 0, 0}, white[3] = {1, 1, 1}, o1[3], o2[3];
		GradeVideo(g, nullptr, black, o1);
		GradeVideo(g, nullptr, white, o2);
		Check(Near(o1[0], 0.1f) && Near(o2[0], 1.0f, 2e-4f), "colour math: lift 0.1 raises black to 0.1, white stays 1");
	}
	{
		Grade g;
		g.gamma.master = 1.0f; /* exponent 2^-1 = 0.5 */
		float in[3] = {0.25f, 0.0f, 1.0f}, o[3];
		GradeVideo(g, nullptr, in, o);
		Check(Near(o[0], 0.5f) && Near(o[1], 0.0f) && Near(o[2], 1.0f, 2e-4f), "colour math: gamma +1 brightens mids (0.25 → 0.5), black and white stay");
	}
	{
		Grade g;
		g.contrast = 2.0f;
		g.pivot = 0.5f;
		float in[3] = {0.6f, 0.5f, 0.45f}, o[3];
		GradeVideo(g, nullptr, in, o);
		Check(Near(o[0], 0.7f) && Near(o[1], 0.5f) && Near(o[2], 0.4f), "colour math: contrast 2 around pivot 0.5");
	}
	{
		Grade g;
		g.saturation = 0.0f;
		float in[3] = {0.8f, 0.2f, 0.4f}, o[3];
		GradeVideo(g, nullptr, in, o);
		const float y = 0.2126f * 0.8f + 0.7152f * 0.2f + 0.0722f * 0.4f;
		Check(Near(o[0], y) && Near(o[1], y) && Near(o[2], y), "colour math: saturation 0 = Rec.709 luma grey");
	}
	{
		Grade g;
		g.hue = 120.0f;
		float in[3] = {0.8f, 0.2f, 0.4f}, o[3];
		GradeVideo(g, nullptr, in, o);
		Check(Near(o[0], 0.4f, 1e-3f) && Near(o[1], 0.8f, 1e-3f) && Near(o[2], 0.2f, 1e-3f), "colour math: hue 120° turns R→G→B→R");
	}
	{
		Grade g;
		g.temperature = 60.0f;
		g.tint = -30.0f;
		const myobs::GradeParams p = myobs::MakeParams(g, nullptr);
		const float luma = 0.2126f * p.wb[0] + 0.7152f * p.wb[1] + 0.0722f * p.wb[2];
		Check(Near(luma, 1.0f) && p.wb[0] > 1.0f && p.wb[2] < 1.0f, "colour math: warmer white balance keeps the luma, R up, B down");
		g.exposure = 1.0f;
		const myobs::GradeParams q = myobs::MakeParams(g, nullptr);
		Check(Near(q.wb[1], p.wb[1] * 2.0f), "colour math: exposure +1 stop doubles linear light");
	}
	{
		float rgb[3];
		myobs::WheelRgb(0.0f, 1.0f, rgb); /* toward Cr+ = red */
		Check(rgb[0] > 0 && rgb[1] < 0 && std::fabs(0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2]) < 1e-3f,
		      "colour math: a wheel push toward red adds red, luma unchanged");
	}
	{
		std::vector<myobs::CurvePoint> pts = {{0, 0}, {0.25f, 0.4f}, {0.75f, 0.8f}, {1, 1}};
		bool mono = true, through = true;
		float prev = -1;
		for (int i = 0; i <= 100; i++) {
			const float v = myobs::CurveValue(pts, i / 100.0f);
			mono = mono && v >= prev - 1e-6f;
			prev = v;
		}
		for (auto &p : pts)
			through = through && Near(myobs::CurveValue(pts, p.x), p.y);
		Check(mono && through, "colour math: curves pass through their points and never overshoot");
		Grade g;
		g.curves[0] = pts;
		float in[3] = {0.25f, 0.25f, 0.25f}, o[3];
		GradeVideo(g, nullptr, in, o);
		Check(Near(o[0], 0.4f, 2e-3f), "colour math: master curve applied (0.25 → 0.4 through the 1024 table)");
	}
	{
		myobs::CubeLut l;
		std::string err;
		Check(myobs::ParseCube(MakeCubeText(17, true), l, &err) && l.is3d && l.size == 17 && l.title == "MyOBS test",
		      "cube: 3D LUT parsed " + err);
		bool exact = true, tri = true;
		for (int k = 0; k < 400; k++) {
			float in[3] = {(k * 37 % 101) / 100.0f, (k * 61 % 103) / 102.0f, (k * 13 % 97) / 96.0f}, a[3], b[3];
			myobs::LutLookup(l, in, a);
			RefTrilinear(l, in, b);
			for (int c = 0; c < 3; c++)
				tri = tri && Near(a[c], b[c], 1e-5f);
		}
		for (int r = 0; r < 17; r += 4) { /* at the grid points the LUT gives its entries */
			float in[3] = {r / 16.0f, 0.5f, 1.0f}, a[3];
			myobs::LutLookup(l, in, a);
			const double R = r / 16.0, G = 0.5, B = 1.0;
			exact = exact && Near(a[0], (float)(0.9 * R + 0.1 * G * B), 2e-5f) && Near(a[1], (float)(G * G), 2e-5f) &&
				Near(a[2], (float)(std::sqrt(B) * 0.8 + 0.2 * R), 2e-5f);
		}
		Check(tri, "cube: 3D lookup = trilinear interpolation (independent reference)");
		Check(exact, "cube: 3D lookup at the grid points = the LUT entries");
		myobs::CubeLut l1;
		Check(myobs::ParseCube(MakeCubeText(33, false), l1, &err) && !l1.is3d, "cube: 1D LUT parsed");
		float in[3] = {0.5f, 0.5f, 0.5f}, o[3];
		myobs::LutLookup(l1, in, o);
		Check(Near(o[0], 0.25f, 1e-3f) && Near(o[1], std::sqrt(0.5f), 1e-3f) && Near(o[2], 0.5f, 1e-3f), "cube: 1D lookup per channel");
		myobs::CubeLut bad;
		Check(!myobs::ParseCube("LUT_3D_SIZE 2\n0 0 0\n1 1 1\n", bad, &err), "cube: a LUT with missing entries is refused");
	}
	{
		Grade g;
		g.lift = {0.2f, -0.3f, 0.05f};
		g.gain.master = 1.3f;
		g.curves[2] = {{0, 0}, {0.5f, 0.6f}, {1, 1}};
		g.lutPath = "C:/luts/look.cube";
		g.lutAmount = 0.7f;
		const Grade back = myobs::GradeFromJson(myobs::GradeToJson(g));
		Check(back.lift.x == g.lift.x && back.lift.y == g.lift.y && back.gain.master == g.gain.master &&
			      back.curves[2].size() == 3 && back.lutPath == g.lutPath && Near(back.lutAmount, 0.7f),
		      "colour: a grade saved and read back is the same");
	}
}

/* ---- GPU against the CPU reference ---- */

void TestColorGpu()
{
	RegisterSwatch();
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "mode", 0);
	obs_source_t *src = obs_source_create_private("myobs_test_swatch", "swatch", s);
	obs_data_release(s);
	/* LUT files next to the test program */
	char *exe = os_get_executable_path_ptr("");
	const std::string dir = exe ? exe : "";
	bfree(exe);
	const std::string lut3 = dir + "test-lut-3d.cube", lut1 = dir + "test-lut-1d.cube";
	os_quick_write_utf8_file(lut3.c_str(), MakeCubeText(17, true).c_str(), MakeCubeText(17, true).size(), false);
	os_quick_write_utf8_file(lut1.c_str(), MakeCubeText(33, false).c_str(), MakeCubeText(33, false).size(), false);

	struct Case {
		const char *name;
		myobs::Grade g;
	};
	std::vector<Case> cases;
	{
		myobs::Grade g;
		g.lift = {0.3f, 0.2f, 0.05f};
		g.gamma = {-0.2f, 0.4f, 0.3f};
		g.gain = {0.1f, -0.3f, 1.2f};
		g.offset = {0.0f, 0.0f, -0.02f};
		cases.push_back({"wheels lift/gamma/gain/offset", g});
	}
	{
		myobs::Grade g;
		g.contrast = 1.4f;
		g.pivot = 0.45f;
		g.saturation = 1.6f;
		g.hue = 25.0f;
		g.temperature = 40.0f;
		g.tint = 15.0f;
		g.exposure = -0.5f;
		cases.push_back({"contrast, saturation, hue, white balance, exposure", g});
	}
	{
		myobs::Grade g;
		g.curves[0] = {{0, 0.05f}, {0.3f, 0.2f}, {0.7f, 0.85f}, {1, 0.95f}};
		g.curves[1] = {{0, 0}, {0.5f, 0.6f}, {1, 1}};
		g.lutPath = lut3;
		g.lutAmount = 0.8f;
		cases.push_back({"curves + 3D LUT at 80 %", g});
	}
	{
		myobs::Grade g;
		g.lutPath = lut1;
		g.lutAmount = 1.0f;
		g.gain.master = 0.9f;
		cases.push_back({"1D LUT", g});
	}
	for (Case &c : cases) {
		myobs::SetInputGrade(src, c.g);
		std::this_thread::sleep_for(std::chrono::milliseconds(200)); /* a filter takes new settings on the next tick */
		myobs::CubeLut lut;
		const bool hasLut = !c.g.lutPath.empty() && myobs::LoadCube(c.g.lutPath, lut);
		Check(myobs::InputGradeLutError(src).empty(), std::string("colour GPU: ") + c.name + ": LUT read by the filter");
		uint32_t stride = 0;
		const std::vector<uint8_t> px = ReadSource(src, kW, kH, stride);
		const myobs::GradeParams p = myobs::MakeParams(c.g, hasLut ? &lut : nullptr);
		const std::vector<float> curves = myobs::BakeCurves(c.g);
		int worst = 0, cells = 0;
		for (int i = 0; i < (int)(kW / kSwatchCell) * (int)(kH / kSwatchCell) && !px.empty(); i++) {
			const int cx = (i % (kW / kSwatchCell)) * kSwatchCell + kSwatchCell / 2;
			const int cy = (i / (kW / kSwatchCell)) * kSwatchCell + kSwatchCell / 2;
			uint8_t in8[3];
			SwatchColor(i, in8);
			float v[3];
			for (int k = 0; k < 3; k++)
				v[k] = myobs::SrgbDecode(in8[k] / 255.0f);
			myobs::ApplyGrade(p, hasLut ? &lut : nullptr, curves, v);
			const uint8_t *g = &px[(size_t)cy * stride + (size_t)cx * 4];
			for (int k = 0; k < 3; k++) {
				const int want = (int)std::lround(std::clamp(myobs::SrgbEncode(v[k]), 0.0f, 1.0f) * 255.0f);
				const int diff = std::abs(want - (int)g[k]);
				if (diff > worst) {
					worst = diff;
					if (diff > 3)
						std::printf("  %s: cell %d ch %d in %u got %u want %d\n", c.name, i, k, in8[k], g[k], want);
				}
			}
			cells++;
		}
		Check(cells == 144 && worst <= 3, std::string("colour GPU = CPU reference: ") + c.name + " (worst " +
							     std::to_string(worst) + "/255 over " + std::to_string(cells) + " colours)");
	}
	/* before / after: bypass shows the input as it is */
	myobs::SetInputGradeBypass(src, true);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	uint32_t stride = 0;
	const std::vector<uint8_t> px = ReadSource(src, kW, kH, stride);
	int worst = 0;
	for (int i = 0; i < 144 && !px.empty(); i++) {
		const int cx = (i % 16) * kSwatchCell + kSwatchCell / 2, cy = (i / 16) * kSwatchCell + kSwatchCell / 2;
		uint8_t in8[3];
		SwatchColor(i, in8);
		for (int k = 0; k < 3; k++)
			worst = std::max(worst, std::abs((int)in8[k] - (int)px[(size_t)cy * stride + (size_t)cx * 4 + k]));
	}
	Check(!px.empty() && worst <= 1, "colour: bypass (before) shows the input untouched (worst " + std::to_string(worst) + ")");
	Check(myobs::InputGrade(src).bypass && myobs::HasInputGrade(src), "colour: the grade is kept on the input while bypassed");
	obs_source_release(src);
	os_unlink(lut3.c_str());
	os_unlink(lut1.c_str());
}

/* ---- layers ---- */

void TestLayers()
{
	RegisterSwatch();
	auto at = [](const std::vector<uint8_t> &px, uint32_t stride, int x, int y) {
		const uint8_t *p = &px[(size_t)y * stride + (size_t)x * 4];
		return std::array<int, 3>{p[0], p[1], p[2]};
	};
	auto is = [](std::array<int, 3> c, int r, int g, int b) {
		return std::abs(c[0] - r) <= 6 && std::abs(c[1] - g) <= 6 && std::abs(c[2] - b) <= 6;
	};
	obs_source_t *base = MakeRect(0, 0, kW, kH, 0x0000FF);          /* blue full frame */
	obs_source_t *red = MakeRect(0, 0, 100, 100, 0xFF0000, true);    /* red square top left, transparent around */
	obs_source_t *green = MakeRect(0, 0, 100, 100, 0x00FF00, true);  /* green square, same place */
	obs_source_t *white = MakeRect(500, 250, 60, 60, 0xFFFFFF);      /* white square bottom right */
	{
		myobs::Switcher sw;
		sw.AddInput(base, "Base");
		sw.AddInput(red, "Red");
		sw.AddInput(green, "Green");
		sw.AddInput(white, "White");
		for (int i = 0; i < 100 && sw.Program() != 0; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		uint32_t stride = 0;
		/* scene items take a new transform on the scene's next tick: wait a few frames */
		auto read = [&]() {
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
			return ReadSource(sw.InputScene(0), kW, kH, stride);
		};

		myobs::LayerSpec l;
		l.input = red;
		l.transition = myobs::LayerSpec::Transition::Cut;
		Check(sw.SetLayer(0, 0, l), "layers: an input set as layer 1 of another input");
		auto px = read();
		Check(!px.empty() && is(at(px, stride, 50, 50), 255, 0, 0) && is(at(px, stride, 300, 200), 0, 0, 255),
		      "layers: the layer is drawn over the input (red square on blue)");
		l.x = kW / 2.0f + 200.0f; /* moved 200 px to the right */
		sw.SetLayer(0, 0, l);
		px = read();
		Check(is(at(px, stride, 250, 50), 255, 0, 0) && is(at(px, stride, 50, 50), 0, 0, 255), "layers: position (moved by 200 px)");
		l.x = -1.0f;
		l.scaleX = l.scaleY = 0.5f; /* around the canvas centre (320,180): the square goes to 160..210, 90..140 */
		sw.SetLayer(0, 0, l);
		px = read();
		Check(is(at(px, stride, 185, 115), 255, 0, 0) && is(at(px, stride, 50, 50), 0, 0, 255) && is(at(px, stride, 220, 115), 0, 0, 255),
		      "layers: scale 50 % around the centre");
		l.scaleX = l.scaleY = 1.0f;
		l.cropL = 50; /* crop the left half of the square away; the cropped picture stays centred on x */
		sw.SetLayer(0, 0, l);
		px = read();
		/* 590 px wide, centred: its left edge at 25, the square's right half (50..100) at 25..75 */
		Check(is(at(px, stride, 50, 50), 255, 0, 0) && is(at(px, stride, 10, 50), 0, 0, 255) && is(at(px, stride, 90, 50), 0, 0, 255),
		      "layers: crop (left 50 px of the layer cut away)");
		l.cropL = 0;
		l.rotation = 180.0f; /* around the centre: the square goes to the bottom right corner */
		sw.SetLayer(0, 0, l);
		px = read();
		Check(is(at(px, stride, kW - 50, kH - 50), 255, 0, 0) && is(at(px, stride, 50, 50), 0, 0, 255), "layers: rotation 180°");
		l.rotation = 0.0f;
		sw.SetLayer(0, 0, l);

		myobs::LayerSpec l2;
		l2.input = green;
		l2.transition = myobs::LayerSpec::Transition::Cut;
		Check(sw.SetLayer(0, 1, l2), "layers: second layer");
		px = read();
		Check(is(at(px, stride, 50, 50), 0, 255, 0), "layers: layer 2 lies over layer 1 (green over red)");
		sw.MoveLayer(0, 0, 1);
		px = read();
		Check(is(at(px, stride, 50, 50), 255, 0, 0) && sw.Layer(0, 1).input == red, "layers: z-order swapped (red on top)");
		sw.MoveLayer(0, 0, 1);

		l2.opacity = 0.5f;
		sw.SetLayer(0, 1, l2);
		px = read();
		const auto half = at(px, stride, 50, 50); /* green at 50 % over red, mixed in linear light: ~188 / 188 */
		Check(half[0] > 165 && half[0] < 205 && half[1] > 165 && half[1] < 205 && half[2] < 10,
		      "layers: opacity 50 % (" + std::to_string(half[0]) + "," + std::to_string(half[1]) + "," + std::to_string(half[2]) + ")");
		l2.opacity = 1.0f;
		sw.SetLayer(0, 1, l2);

		const bool offOk = sw.SetLayerVisible(0, 1, false);
		px = read();
		Check(offOk && is(at(px, stride, 50, 50), 255, 0, 0), "layers: layer off (cut): the one below shows");
		sw.SetLayerVisible(0, 1, true);
		/* fade */
		l2.transition = myobs::LayerSpec::Transition::Fade;
		l2.ms = 400;
		sw.SetLayer(0, 1, l2);
		sw.ToggleLayer(0, 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(120));
		const float mid = sw.LayerAlpha(0, 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		Check(mid > 0.05f && mid < 0.95f && sw.LayerAlpha(0, 1) == 0.0f && !sw.Layer(0, 1).visible,
		      "layers: toggle off with a fade (" + std::to_string(mid) + " on the way, 0 at the end)");

		/* trigger action «Слой»: Base going on air switches its layer 2 on */
		myobs::TriggerAction a;
		a.kind = myobs::TriggerAction::Kind::Layer;
		a.layer = 1;
		a.layerOp = myobs::TriggerAction::LayerOp::On;
		sw.SetTriggers(0, {{myobs::TriggerEvent::OnAir, {a}}});
		sw.FireInputTriggers(0, myobs::TriggerEvent::OnAir);
		for (int i = 0; i < 100 && !sw.Layer(0, 1).visible; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		Check(sw.Layer(0, 1).visible, "layers: trigger action «Layer» switches a layer on");

		/* the composed input is what goes on air */
		std::this_thread::sleep_for(std::chrono::milliseconds(600));
		px = ReadSource(sw.InputScene(sw.Program()), kW, kH, stride);
		Check(sw.Program() == 0 && is(at(px, stride, 50, 50), 0, 255, 0), "layers: the program shows the composed input");

		/* recursion */
		myobs::LayerSpec self;
		self.input = base;
		Check(!sw.SetLayer(0, 2, self), "layers: an input cannot be its own layer");
		Check(!sw.SetLayer(1, 0, self), "layers: an input cannot take as a layer an input that contains it");
		myobs::LayerSpec w;
		w.input = white;
		Check(sw.SetLayer(2, 0, w), "layers: layers of layers (Green holds White)");
		Check(!sw.CanBeLayer(3, 0) && !sw.CanBeLayer(3, 2) && sw.CanBeLayer(3, 1), "layers: recursion through two levels refused (White cannot hold Base or Green)");
		w.input = base;
		Check(!sw.SetLayer(3, 0, w), "layers: Base → Green → White → Base refused");
		px = read();
		Check(is(at(px, stride, 530, 280), 255, 255, 255), "layers: a layer's own layers are drawn too (white from Green's layer)");

		/* sound: a layer with sound sounds while its host is on air (automix), without it it is silent */
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		const float withSound = sw.Audio().MixGain(green);
		l2 = sw.Layer(0, 1);
		l2.sound = false;
		sw.SetLayer(0, 1, l2);
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		const float without = sw.Audio().MixGain(green);
		Check(withSound > 0.99f && without < 0.01f, "layers: the layer's sound follows the host on air, «sound» off silences it (" +
								 std::to_string(withSound) + " / " + std::to_string(without) + ")");

		/* removing an input takes it out of every layer */
		Check(sw.RemoveInput(2) && sw.Layer(0, 1).input == nullptr && sw.LayerCount(0) == 1, "layers: a removed input leaves the layers it was in");
	}
	obs_source_release(base);
	obs_source_release(red);
	obs_source_release(green);
	obs_source_release(white);
}
