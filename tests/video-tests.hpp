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

/* the same LUT as another tool writes it: line ends, BOM, comments after the values, keywords in any order */
std::string CubeVariant(const std::string &base, const char *nl, bool bom, bool tailComments)
{
	std::string out = bom ? "\xEF\xBB\xBF" : "";
	out += "# Created by DaVinci Resolve\nLUT_IN_VIDEO_RANGE\n";
	size_t a = 0;
	while (a < base.size()) {
		size_t b = base.find('\n', a);
		if (b == std::string::npos)
			b = base.size();
		std::string line = base.substr(a, b - a);
		if (tailComments && !line.empty() && (line[0] >= '0' && line[0] <= '9'))
			line += "   # entry";
		out += line + nl;
		a = b + 1;
	}
	return out;
}

/* .cube files as real tools write them, and refused files with a clear reason */
void TestCubeVariants()
{
	std::string err;
	for (int n : {17, 33, 65}) {
		const std::string base = MakeCubeText(n, true);
		myobs::CubeLut ref;
		myobs::ParseCube(base, ref, &err);
		struct V {
			const char *what, *nl;
			bool bom, comments;
		};
		for (const V &v : {V{"LF", "\n", false, false}, V{"CRLF + BOM (Windows)", "\r\n", true, false}, V{"CR (old Mac)", "\r", false, false},
				   V{"comments after the values", "\r\n", false, true}}) {
			myobs::CubeLut l;
			err.clear();
			const uint64_t t0 = os_gettime_ns();
			const bool ok = myobs::ParseCube(CubeVariant(base, v.nl, v.bom, v.comments), l, &err);
			const double ms = (os_gettime_ns() - t0) / 1e6;
			Check(ok && l.is3d && l.size == n && l.data == ref.data && l.title == "MyOBS test",
			      "cube: 3D " + std::to_string(n) + "³ " + v.what + " (" + std::to_string((int)ms) + " ms) " + err);
		}
	}
	{ /* Resolve: a 1D shaper over 0..2 then a 3D table over 0..1 (here: shaper x/2, 3D = identity) */
		std::string t = "TITLE \"shaper\"\nLUT_1D_SIZE 5\nLUT_1D_INPUT_RANGE 0.0 2.0\nLUT_3D_SIZE 3\nLUT_3D_INPUT_RANGE 0.0 1.0\n";
		for (int i = 0; i < 5; i++)
			t += std::to_string(i / 4.0) + " " + std::to_string(i / 4.0) + " " + std::to_string(i / 4.0) + "\n";
		for (int b = 0; b < 3; b++)
			for (int g = 0; g < 3; g++)
				for (int r = 0; r < 3; r++)
					t += std::to_string(r / 2.0) + " " + std::to_string(g / 2.0) + " " + std::to_string(b / 2.0) + "\n";
		myobs::CubeLut l;
		const bool ok = myobs::ParseCube(t, l, &err);
		float in[3] = {1.0f, 0.5f, 2.0f}, o[3] = {0, 0, 0};
		if (ok)
			myobs::LutLookup(l, in, o);
		Check(ok && l.is3d && Near(l.domainMax[0], 2.0f) && Near(o[0], 0.5f, 1e-3f) && Near(o[1], 0.25f, 1e-3f) && Near(o[2], 1.0f, 1e-3f),
		      "cube: Resolve shaper + 3D baked into one 3D table over the shaper's range " + err);
	}
	{ /* a long 1D table (65536): resampled for the GPU, same curve */
		std::string t = "LUT_1D_SIZE 65536\n";
		char line[64];
		for (int i = 0; i < 65536; i++) {
			const double x = i / 65535.0;
			std::snprintf(line, sizeof(line), "%.7f %.7f %.7f\n", x * x, std::sqrt(x), 1.0 - x);
			t += line;
		}
		myobs::CubeLut l;
		const bool ok = myobs::ParseCube(t, l, &err);
		float in[3] = {0.3f, 0.3f, 0.3f}, o[3] = {0, 0, 0};
		if (ok)
			myobs::LutLookup(l, in, o);
		Check(ok && !l.is3d && l.size == myobs::kGpuLut1d && Near(o[0], 0.09f, 1e-4f) && Near(o[1], std::sqrt(0.3f), 1e-3f),
		      "cube: 1D 65536 entries read (resampled to the GPU table) " + err);
	}
	struct Bad {
		const char *text, *what, *says;
	};
	for (const Bad &b : {Bad{"LUT_3D_SIZE 2\n0 0 0\n1 1 1\n", "entries missing", "must have 8"},
			     Bad{"LUT_1D_SIZE 2\n0 0 0\n1 x 1\n", "a broken value line", "line 3"},
			     Bad{"LUT_1D_SIZE 2\n0 0 nan\n1 1 1\n", "NaN", "not a number"},
			     Bad{"LUT_3D_SIZE 300\n", "3D size 300", "300"},
			     Bad{"just some text\n", "not a LUT", "LUT_3D_SIZE"},
			     Bad{"LUT_1D_SIZE 2\nDOMAIN_MIN 1 1 1\nDOMAIN_MAX 0 0 0\n0 0 0\n1 1 1\n", "inverted domain", "DOMAIN_MAX"}}) {
		myobs::CubeLut l;
		err.clear();
		const bool ok = myobs::ParseCube(b.text, l, &err);
		Check(!ok && err.find(b.says) != std::string::npos, std::string("cube: refused with a reason - ") + b.what + ": «" + err + "»");
	}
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
	TestCubeVariants();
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

/* the filter has taken the settings (next engine tick) and its LUT file is read (worker thread) */
void WaitGradeLut(obs_source_t *src)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(250));
	for (int i = 0; i < 200 && myobs::InputGradeLutState(src) == myobs::LutState::Loading; i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

/* worst difference (0..255) between the filter's picture and the CPU reference over the 144 colours */
int GradeWorst(obs_source_t *src, const myobs::Grade &g, const myobs::CubeLut *lut, int *cellsOut = nullptr)
{
	uint32_t stride = 0;
	const std::vector<uint8_t> px = ReadSource(src, kW, kH, stride);
	const myobs::GradeParams p = myobs::MakeParams(g, lut);
	const std::vector<float> curves = myobs::BakeCurves(g);
	int worst = 0, cells = 0;
	for (int i = 0; i < (int)(kW / kSwatchCell) * (int)(kH / kSwatchCell) && !px.empty(); i++) {
		const int cx = (i % (kW / kSwatchCell)) * kSwatchCell + kSwatchCell / 2;
		const int cy = (i / (kW / kSwatchCell)) * kSwatchCell + kSwatchCell / 2;
		uint8_t in8[3];
		SwatchColor(i, in8);
		float v[3];
		for (int k = 0; k < 3; k++)
			v[k] = myobs::SrgbDecode(in8[k] / 255.0f);
		myobs::ApplyGrade(p, lut, curves, v);
		for (int k = 0; k < 3; k++) {
			const int want = (int)std::lround(std::clamp(myobs::SrgbEncode(v[k]), 0.0f, 1.0f) * 255.0f);
			worst = std::max(worst, std::abs(want - (int)px[(size_t)cy * stride + (size_t)cx * 4 + k]));
		}
		cells++;
	}
	if (cellsOut)
		*cellsOut = cells;
	return px.empty() ? 999 : worst;
}

/* LUTs while the picture runs (the operator's freeze in 0.10): real-world .cube files (17³, 33³, 65³,
 * 1D, Resolve shaper, CRLF), rapid changes of the LUT and its intensity; every call returns at once,
 * the picture never waits, a bad file is refused with its reason and the grade goes on. */
void TestColorLutLive()
{
	RegisterSwatch();
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "mode", 0);
	obs_source_t *src = obs_source_create_private("myobs_test_swatch", "lut swatch", s);
	obs_data_release(s);
	char *exe = os_get_executable_path_ptr("");
	const std::string dir = exe ? exe : "";
	bfree(exe);
	struct File {
		std::string path, text;
	};
	std::vector<File> files = {{dir + "live-17.cube", CubeVariant(MakeCubeText(17, true), "\r\n", true, false)},
				   {dir + "live-33.cube", CubeVariant(MakeCubeText(33, true), "\n", false, true)},
				   {dir + "live-65.cube", CubeVariant(MakeCubeText(65, true), "\r\n", false, false)},
				   {dir + "live-1d.cube", MakeCubeText(1024, false)},
				   {dir + "live-bad.cube", "LUT_3D_SIZE 17\n0 0 0\n"}};
	for (const File &f : files)
		os_quick_write_utf8_file(f.path.c_str(), f.text.c_str(), f.text.size(), false);

	myobs::Grade g;
	g.gain.master = 1.05f;
	double slowestCall = 0.0, slowestFrame = 0.0;
	const uint64_t start = os_gettime_ns();
	for (int i = 0; i < 60; i++) {
		g.lutPath = files[(size_t)(i * 7 % 5)].path;
		g.lutAmount = 0.2f + 0.8f * (float)((i * 13) % 10) / 9.0f;
		const uint64_t t0 = os_gettime_ns();
		myobs::SetInputGrade(src, g); /* what the panel does on every slider step */
		(void)myobs::InputGradeLutError(src);
		(void)myobs::InputGradeLutState(src);
		const uint64_t t1 = os_gettime_ns();
		uint32_t stride = 0;
		const std::vector<uint8_t> px = ReadSource(src, 64, 36, stride); /* a frame, like the panel's preview */
		const uint64_t t2 = os_gettime_ns();
		slowestCall = std::max(slowestCall, (t1 - t0) / 1e6);
		slowestFrame = std::max(slowestFrame, (t2 - t1) / 1e6);
		std::this_thread::sleep_for(std::chrono::milliseconds(i % 3 == 0 ? 0 : 20));
	}
	std::printf("  colour LUT live: 60 changes in %.0f ms, slowest call %.1f ms, slowest frame %.1f ms\n",
		    (os_gettime_ns() - start) / 1e6, slowestCall, slowestFrame);
	Check(slowestCall < 50.0, "colour LUT live: changing the LUT / intensity never blocks the caller (" + std::to_string((int)slowestCall) + " ms)");
	Check(slowestFrame < 1000.0, "colour LUT live: drawing never waits for a LUT file (" + std::to_string((int)slowestFrame) + " ms)");

	for (size_t k = 0; k < files.size(); k++) {
		g.lutPath = files[k].path;
		g.lutAmount = 0.6f;
		myobs::SetInputGrade(src, g);
		WaitGradeLut(src);
		myobs::CubeLut lut;
		std::string err;
		const bool ok = myobs::LoadCube(files[k].path, lut, &err);
		const std::string name = files[k].path.substr(dir.size());
		if (!ok) {
			Check(myobs::InputGradeLutState(src) == myobs::LutState::Error && !myobs::InputGradeLutError(src).empty(),
			      "colour LUT live: " + name + " refused with a reason: «" + myobs::InputGradeLutError(src) + "»");
			const int worst = GradeWorst(src, g, nullptr);
			Check(worst <= 3, "colour LUT live: with a refused LUT the rest of the grade still works (worst " + std::to_string(worst) + ")");
			continue;
		}
		Check(myobs::InputGradeLutState(src) == myobs::LutState::Ready, "colour LUT live: " + name + " read");
		int cells = 0;
		const int worst = GradeWorst(src, g, &lut, &cells);
		Check(cells == 144 && worst <= 3, "colour LUT live: " + name + " at 60 % graded = CPU reference (worst " + std::to_string(worst) + ")");
	}
	/* back to no LUT at once */
	g.lutPath.clear();
	myobs::SetInputGrade(src, g);
	WaitGradeLut(src);
	Check(myobs::InputGradeLutState(src) == myobs::LutState::None && GradeWorst(src, g, nullptr) <= 3, "colour LUT live: LUT removed - the grade without it");
	obs_source_release(src);
	for (const File &f : files)
		os_unlink(f.path.c_str());
}

/* random curve points as a hand makes them: duplicates, points at 0 / 1, steep, unsorted */
std::vector<myobs::CurvePoint> RandomCurve(std::mt19937 &rng)
{
	std::uniform_real_distribution<float> u(0.0f, 1.0f);
	std::vector<myobs::CurvePoint> pts;
	const int n = (int)(rng() % 9);
	for (int k = 0; k < n; k++) {
		myobs::CurvePoint p{u(rng), u(rng)};
		switch (rng() % 7) {
		case 0: p.x = 0.0f; break;
		case 1: p.x = 1.0f; break;
		case 2: if (!pts.empty()) p.x = pts.back().x; break;                 /* the same x */
		case 3: if (!pts.empty()) p.x = pts.back().x + 1e-6f; break;         /* steep */
		case 4: p.y = (float)(rng() % 2); break;
		default: break;
		}
		pts.push_back(p);
	}
	return pts;
}

/* the operator's crash while dragging a curve on contrasty material: thousands of random curves through
 * the CPU maths (finite, inside 0..1), then random curves / LUTs / intensities set from one thread while
 * another draws the input (like the panel's preview and scopes) for several seconds */
void TestColorFuzz()
{
	std::mt19937 rng(20261203);
	int notFinite = 0, outside = 0;
	for (int it = 0; it < 3000; it++) {
		myobs::Grade g;
		for (auto &c : g.curves)
			c = RandomCurve(rng);
		const std::vector<float> t = myobs::BakeCurves(g);
		for (float v : t) {
			notFinite += !std::isfinite(v);
			outside += v < 0.0f || v > 1.0f;
		}
		for (int k = 0; k < 20; k++) {
			const float x = (float)(rng() % 1000) / 700.0f - 0.2f;
			for (const auto &c : g.curves)
				notFinite += !std::isfinite(myobs::CurveValue(c, x));
		}
	}
	Check(notFinite == 0 && outside == 0, "colour fuzz: 3000 random curves (duplicates, ends, steep) - every value finite, inside 0..1 (" +
						      std::to_string(notFinite) + " / " + std::to_string(outside) + ")");

	RegisterSwatch();
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "mode", 0);
	obs_source_t *src = obs_source_create_private("myobs_test_swatch", "fuzz swatch", s);
	obs_data_release(s);
	char *exe = os_get_executable_path_ptr("");
	const std::string dir = exe ? exe : "";
	bfree(exe);
	const std::string luts[3] = {dir + "fuzz-33.cube", dir + "fuzz-1d.cube", dir + "fuzz-bad.cube"};
	const std::string texts[3] = {MakeCubeText(33, true), MakeCubeText(256, false), "LUT_3D_SIZE 9\n1 2\n"};
	for (int i = 0; i < 3; i++)
		os_quick_write_utf8_file(luts[i].c_str(), texts[i].c_str(), texts[i].size(), false);

	std::atomic<bool> run{true};
	std::atomic<int> frames{0}, empty{0};
	std::thread drawer([&]() {
		while (run) {
			uint32_t stride = 0;
			const std::vector<uint8_t> px = ReadSource(src, 96, 54, stride);
			frames++;
			empty += px.empty();
		}
	});
	std::uniform_real_distribution<float> u(0.0f, 1.0f);
	int changes = 0;
	double slowest = 0.0;
	const uint64_t end = os_gettime_ns() + 6000000000ULL;
	while (os_gettime_ns() < end) {
		myobs::Grade g;
		for (auto &c : g.curves)
			c = RandomCurve(rng);
		g.contrast = 0.5f + 2.5f * u(rng); /* contrasty */
		g.gain.master = 0.5f + 1.5f * u(rng);
		g.lutPath = rng() % 4 ? luts[rng() % 3] : std::string();
		g.lutAmount = u(rng);
		if (rng() % 20 == 0)
			g.exposure = std::numeric_limits<float>::quiet_NaN(); /* a damaged preset */
		const uint64_t t0 = os_gettime_ns();
		myobs::SetInputGrade(src, g);
		(void)myobs::InputGradeLutState(src);
		(void)myobs::InputGradeLutError(src);
		slowest = std::max(slowest, (os_gettime_ns() - t0) / 1e6);
		changes++;
		std::this_thread::sleep_for(std::chrono::milliseconds(rng() % 12));
	}
	run = false;
	drawer.join();
	std::printf("  colour fuzz: %d changes, %d frames drawn meanwhile, slowest change %.1f ms\n", changes, frames.load(), slowest);
	Check(frames > 20 && empty == 0, "colour fuzz: the picture kept being drawn during random curve / LUT / intensity changes (" +
						 std::to_string(frames.load()) + " frames)");
	Check(slowest < 50.0, "colour fuzz: no change blocked the caller (" + std::to_string((int)slowest) + " ms)");

	/* NaN in the settings never reaches the picture: the grade falls back to the control's rest value */
	myobs::Grade nan;
	nan.exposure = std::numeric_limits<float>::quiet_NaN();
	nan.gain.master = std::numeric_limits<float>::infinity();
	myobs::SetInputGrade(src, nan);
	WaitGradeLut(src);
	Check(GradeWorst(src, myobs::Grade(), nullptr) <= 1, "colour fuzz: NaN / infinity in a grade - the input shows untouched, not black");
	/* and after all that the filter grades exactly again */
	myobs::Grade g;
	g.curves[0] = {{0, 0.05f}, {0.3f, 0.2f}, {0.3f, 0.25f}, {0.7f, 0.85f}, {1, 0.95f}};
	g.contrast = 1.3f;
	myobs::SetInputGrade(src, g);
	WaitGradeLut(src);
	myobs::Grade expect = g; /* the filter merges points at the same x - so does the CPU maths */
	const int worst = GradeWorst(src, expect, nullptr);
	Check(worst <= 3, "colour fuzz: afterwards the grade = CPU reference (worst " + std::to_string(worst) + ")");
	obs_source_release(src);
	for (const std::string &l : luts)
		os_unlink(l.c_str());
}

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
		WaitGradeLut(src); /* a filter takes new settings on the next tick; the LUT is read on a worker */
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
		{ /* the input's own picture moved up among its layers: a background under a keyed clip */
			myobs::LayerSpec b = sw.Base(0);
			b.level = 1; /* layer 1 (red) under the blue input, layer 2 (green) over it */
			sw.SetBase(0, b);
			px = read();
			Check(is(at(px, stride, 50, 50), 0, 255, 0), "layers: base over layer 1 - layer 2 still on top (green)");
			sw.SetLayerVisible(0, 1, false);
			px = read();
			Check(is(at(px, stride, 50, 50), 0, 0, 255), "layers: base over layer 1 - the red layer lies under the blue input");
			b.level = 10; /* over every layer */
			sw.SetBase(0, b);
			sw.SetLayerVisible(0, 1, true);
			px = read();
			Check(is(at(px, stride, 50, 50), 0, 0, 255) && sw.Base(0).level == 10, "layers: base on top - every layer under it");
			b.level = 0;
			sw.SetBase(0, b);
			px = read();
			Check(is(at(px, stride, 50, 50), 0, 255, 0) && is(at(px, stride, 300, 200), 0, 0, 255), "layers: base back under all layers");
		}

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

/* ---- «Пустой» (blank.hpp): a transparent canvas of its own; layers lie and end inside it; fitted into the
 * project's frame; its settings saved and read back ---- */

void TestBlank()
{
	RegisterSwatch();
	auto px = [](const std::vector<uint8_t> &img, uint32_t stride, int x, int y) {
		const uint8_t *p = &img[(size_t)y * stride + (size_t)x * 4];
		return std::array<int, 4>{p[0], p[1], p[2], p[3]};
	};
	auto red = [](std::array<int, 4> c) { return c[0] > 240 && c[1] < 15 && c[2] < 15 && c[3] > 240; };
	auto clear = [](std::array<int, 4> c) { return c[3] == 0; };
	auto white = [](std::array<int, 4> c) { return c[0] > 240 && c[1] > 240 && c[2] > 240 && c[3] > 240; };
	obs_source_t *square = MakeRect(0, 0, 100, 100, 0xFF0000, true); /* red square top left of the frame, transparent around */
	{
		myobs::Switcher sw; /* registers «Пустой» */
		Check(obs_source_get_display_name(myobs::kBlankSourceId) != nullptr, "blank: «Blank» input registered (myobs_blank)");
		obs_source_t *bg = MakeRect(0, 0, kW, kH, 0x202020); /* the program: something else */
		sw.AddInput(bg, "Studio");
		sw.AddInput(square, "Square");
		obs_source_t *blank = obs_source_create_private(myobs::kBlankSourceId, "Blank", nullptr);
		const int b = sw.AddInput(blank, "Blank");
		uint32_t stride = 0;
		auto read = [&](obs_source_t *s, uint32_t w, uint32_t h) {
			std::this_thread::sleep_for(std::chrono::milliseconds(200)); /* items take a transform on the next tick */
			return ReadSource(s, w, h, stride);
		};
		Check(myobs::IsBlank(blank) && obs_source_get_width(blank) == kW && obs_source_get_height(blank) == kH,
		      "blank: a new one has the project's canvas (" + std::to_string(obs_source_get_width(blank)) + "x" +
			      std::to_string(obs_source_get_height(blank)) + ")");
		auto img = read(sw.InputScene(b), kW, kH);
		int maxAlpha = 0;
		for (size_t i = 3; i < img.size(); i += 4)
			maxAlpha = std::max(maxAlpha, (int)img[i]);
		Check(!img.empty() && maxAlpha == 0, "blank: empty and transparent (alpha 0 everywhere, max " + std::to_string(maxAlpha) + ")");

		/* a square canvas (360 x 360 in a 640 x 360 project = 1080 x 1080 in 1920 x 1080): fitted in the middle */
		obs_data_t *st = obs_source_get_settings(blank);
		obs_data_set_string(st, "canvas", "custom");
		obs_data_set_int(st, "width", 360);
		obs_data_set_int(st, "height", 360);
		obs_source_update(blank, st);
		std::this_thread::sleep_for(std::chrono::milliseconds(200)); /* a video source takes its settings on the next frame */
		Check(obs_source_get_width(blank) == 360 && obs_source_get_height(blank) == 360, "blank: canvas of its own size (360 × 360)");
		Check(myobs::BlankScene(blank) != nullptr, "blank: has the scene its layers go into");

		/* a layer inside the canvas: the square input's frame with its top left at the canvas's top left */
		myobs::LayerSpec l;
		l.input = square;
		l.transition = myobs::LayerSpec::Transition::Cut;
		l.x = kW / 2.0f; /* the layer's picture (640 x 360) centred at 320,180 of the canvas: its 0,0 at the canvas's 0,0 */
		l.y = kH / 2.0f;
		Check(sw.SetLayer(b, 0, l), "blank: an input as its layer");
		img = read(sw.InputScene(b), kW, kH);
		/* the canvas lies at x 140..500 of the frame: the square at 140..240 */
		Check(red(px(img, stride, 190, 50)) && clear(px(img, stride, 100, 50)) && clear(px(img, stride, 260, 50)),
		      "blank: the layer is drawn at its place in the canvas, the canvas in the middle of the frame");
		/* moved 300 px right: the square at 300..400 of the canvas - cut at its edge (360) */
		l.x = kW / 2.0f + 300.0f;
		sw.SetLayer(b, 0, l);
		img = read(sw.InputScene(b), kW, kH);
		Check(red(px(img, stride, 470, 50)) && red(px(img, stride, 496, 50)) && clear(px(img, stride, 506, 50)) && clear(px(img, stride, 530, 50)),
		      "blank: a layer past the canvas's edge is cut there (red up to 500, nothing at 506..540)");
		auto own = read(blank, 360, 360);
		Check(red(px(own, stride, 330, 50)) && clear(px(own, stride, 290, 50)), "blank: its own picture is its canvas (the square at 300..360)");
		sw.ClearLayer(b, 0);

		/* a background colour: the canvas is seen, fitted in the middle of the frame (bands left and right) */
		obs_data_set_string(st, "background", "color");
		obs_data_set_int(st, "color", 0xFFFFFFFF);
		obs_source_update(blank, st);
		img = read(sw.InputScene(b), kW, kH);
		Check(white(px(img, stride, 320, 180)) && white(px(img, stride, 143, 10)) && white(px(img, stride, 496, 350)) &&
			      clear(px(img, stride, 136, 180)) && clear(px(img, stride, 504, 180)),
		      "blank: a 1:1 canvas in a 16:9 project is fitted in the middle (x 140..500, transparent bands)");
		obs_data_set_int(st, "color", 0x80FF0000); /* blue at 50 % */
		obs_source_update(blank, st);
		own = read(blank, 360, 360);
		const auto half = px(own, stride, 180, 180);
		Check(half[3] > 100 && half[3] < 160 && half[2] > half[0] + 50, "blank: background colour with its opacity (alpha " + std::to_string(half[3]) + ")");

		/* saved and read back: the same canvas and background */
		const std::string json = obs_data_get_json(st);
		obs_data_release(st);
		obs_data_t *back = obs_data_create_from_json(json.c_str());
		obs_source_t *again = obs_source_create_private(myobs::kBlankSourceId, "Blank 2", back);
		obs_data_release(back);
		const auto c2 = px(read(again, 360, 360), stride, 180, 180);
		Check(obs_source_get_width(again) == 360 && obs_source_get_height(again) == 360 && std::abs(c2[3] - half[3]) <= 2 && std::abs(c2[2] - half[2]) <= 2,
		      "blank: saved and read back - canvas 360 × 360 and the background the same");
		obs_source_release(again);
		obs_data_t *proj = obs_data_create_from_json(json.c_str());
		Check(std::string(obs_data_get_string(proj, "canvas")) == "custom" && obs_data_get_int(proj, "width") == 360 &&
			      std::string(obs_data_get_string(proj, "background")) == "color",
		      "blank: its settings in the saved text");
		obs_data_release(proj);
		sw.RemoveInput(b);
		obs_source_release(blank);
		obs_source_release(bg);
	}
	obs_source_release(square);
}

/* ---- overlay preview (vMix: right click on an overlay button): the channel over PREVIEW only; a left click
 * (show) takes it on air and out of the preview; a transition of the program leaves it in PREVIEW ---- */

void TestOverlayPreview()
{
	RegisterSwatch();
	auto px = [](const std::vector<uint8_t> &img, uint32_t stride, int x, int y) {
		const uint8_t *p = &img[(size_t)y * stride + (size_t)x * 4];
		return std::array<int, 3>{p[0], p[1], p[2]};
	};
	auto is = [](std::array<int, 3> c, int r, int g, int b) {
		return std::abs(c[0] - r) <= 8 && std::abs(c[1] - g) <= 8 && std::abs(c[2] - b) <= 8;
	};
	obs_source_t *blue = MakeRect(0, 0, kW, kH, 0x0000FF);
	obs_source_t *green = MakeRect(0, 0, kW, kH, 0x00FF00);
	obs_source_t *red = MakeRect(0, 0, 100, 100, 0xFF0000, true); /* the overlay: a red square top left */
	{
		myobs::Switcher sw;
		sw.AddInput(blue, "Program");
		sw.AddInput(green, "Preview");
		sw.AddInput(red, "Lower third");
		for (int i = 0; i < 100 && sw.Program() != 0; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		sw.SetPreview(1);
		sw.SetOverlayTransition(0, myobs::OverlayTransition::Cut, 1);
		sw.OverlaySetInput(0, 2);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		uint32_t stride = 0;
		/* the program as the stream and the recording get it (output channel 0) */
		auto program = [&]() {
			obs_source_t *out = obs_get_output_source(0);
			auto img = ReadSource(out, kW, kH, stride);
			obs_source_release(out);
			return img;
		};
		auto preview = [&]() { return ReadSource(sw.PreviewView(), kW, kH, stride); };
		auto settle = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };

		Check(sw.OverlayPreview(0, -1, 1) && sw.OverlayPreviewInput(0) == 2 && sw.AnyOverlayPreview(), "overlay preview: channel 1 in PREVIEW");
		settle(200);
		auto pv = preview(), pg = program();
		Check(!pv.empty() && is(px(pv, stride, 50, 50), 255, 0, 0) && is(px(pv, stride, 300, 200), 0, 255, 0),
		      "overlay preview: the overlay is drawn over the Preview picture in PREVIEW");
		Check(!pg.empty() && is(px(pg, stride, 50, 50), 0, 0, 255) && !sw.OverlayOnAir(0),
		      "overlay preview: not on air - the program (stream, recording) is unchanged");
		/* a left click on the cube: on air with its transition, out of the preview */
		sw.OverlayShow(0, sw.OverlayPreviewInput(0));
		settle(300);
		pv = preview();
		pg = program();
		Check(sw.OverlayOnAir(0) && sw.OverlayPreviewInput(0) == -1 && is(px(pg, stride, 50, 50), 255, 0, 0) && is(px(pv, stride, 50, 50), 0, 255, 0),
		      "overlay preview: a left click takes it on air and out of PREVIEW");
		sw.OverlayHide(0);
		settle(300);
		Check(!sw.OverlayOnAir(0), "overlay preview: taken off air");
		/* toggled twice: gone from PREVIEW */
		sw.OverlayPreview(0, 2, 2);
		sw.OverlayPreview(0, 2, 2);
		Check(sw.OverlayPreviewInput(0) == -1 && !sw.AnyOverlayPreview(), "overlay preview: a second right click takes it out of PREVIEW");
		/* a CUT or a FADE of the program NEVER takes a previewed overlay on air (the operator asked for it,
		 * 05.12): it stays in PREVIEW until the cube is clicked */
		sw.OverlayPreview(0, 2, 1);
		settle(100);
		sw.Cut();
		settle(400);
		pg = program();
		/* the program is input 2 «Preview» (green) and NOTHING of the overlay is in it: its red square
		 * would be at 50,50 */
		Check(sw.Program() == 1 && !sw.OverlayOnAir(0) && sw.OverlayPreviewInput(0) == 2 && is(px(pg, stride, 50, 50), 0, 255, 0),
		      "overlay preview: a CUT leaves the previewed overlay in PREVIEW, never on air");
		sw.Fade(200);
		settle(900);
		pg = program();
		Check(sw.Program() == 0 && !sw.OverlayOnAir(0) && sw.OverlayPreviewInput(0) == 2 && is(px(pg, stride, 50, 50), 0, 0, 255),
		      "overlay preview: a FADE leaves it in PREVIEW too");
		/* a click on the cube is the only way on air */
		sw.OverlayShow(0, 2);
		settle(400);
		pg = program();
		Check(sw.OverlayOnAir(0) && sw.OverlayPreviewInput(0) == -1 && is(px(pg, stride, 50, 50), 255, 0, 0),
		      "overlay preview: a click on the cube takes it on air and out of PREVIEW");
		sw.OverlayHide(0);
		settle(300);
	}
	obs_source_release(blue);
	obs_source_release(green);
	obs_source_release(red);
}

/* ---- MERGE (vMix-like): matching inputs move between Program and Preview, the rest fades ---- */

void TestMergeLayers()
{
	using myobs::MergeEasing;
	RegisterSwatch();
	auto at = [](const std::vector<uint8_t> &px, uint32_t stride, int x, int y) {
		const uint8_t *p = &px[(size_t)y * stride + (size_t)x * 4];
		return std::array<int, 3>{p[0], p[1], p[2]};
	};
	/* CPU: easing curves */
	bool easeOk = true;
	for (MergeEasing e : {MergeEasing::Linear, MergeEasing::EaseInOut, MergeEasing::EaseOut, MergeEasing::Overshoot})
		easeOk = easeOk && std::fabs(myobs::MergeEase(e, 0.0f)) < 1e-4f && std::fabs(myobs::MergeEase(e, 1.0f) - 1.0f) < 1e-4f;
	Check(easeOk && myobs::MergeEase(MergeEasing::Overshoot, 0.8f) > 1.02f && myobs::MergeEase(MergeEasing::EaseInOut, 0.25f) < 0.1f &&
		      myobs::MergeEase(MergeEasing::EaseOut, 0.25f) > 0.5f,
	      "merge: easing curves (linear, ease-in-out, ease-out, overshoot past 1) start at 0 and end at 1");

	obs_source_t *bg = MakeRect(0, 0, kW, kH, 0x0000FF); /* the 2-up's own picture: blue */
	obs_source_t *a = MakeRect(0, 0, kW, kH, 0xFF0000);  /* A: red */
	obs_source_t *b = MakeRect(0, 0, kW, kH, 0x00FF00);  /* B: green */
	obs_source_t *c = MakeRect(0, 0, kW, kH, 0xFFFFFF);  /* C: white, in no other input */
	{
		myobs::Switcher sw;
		sw.AddInput(bg, "2-up");
		sw.AddInput(a, "A");
		sw.AddInput(b, "B");
		sw.AddInput(c, "C");
		for (int i = 0; i < 100 && sw.Program() != 0; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		/* the 2-up: A in the left box, B in the right one (40 %): A = 44.8..300.8 x 108..252 */
		myobs::LayerSpec la;
		la.input = a;
		la.transition = myobs::LayerSpec::Transition::Cut;
		la.scaleX = la.scaleY = 0.4f;
		la.x = kW * 0.27f;
		la.y = kH * 0.5f;
		myobs::LayerSpec lb = la;
		lb.input = b;
		lb.x = kW * 0.73f;
		Check(sw.SetLayer(0, 0, la) && sw.SetLayer(0, 1, lb), "merge: a 2-up input (A and B as layers in two boxes)");
		std::this_thread::sleep_for(std::chrono::milliseconds(150));

		/* the elements and the plan (CPU) */
		const auto e2 = sw.MergeElements(0), eA = sw.MergeElements(1);
		Check(e2.size() == 3 && eA.size() == 1 && e2[0].source == bg && e2[1].source == a && e2[2].source == b &&
			      std::fabs(e2[1].sx - 0.4f) < 1e-4f && std::fabs(e2[1].cx - kW * 0.27f) < 0.01f && eA[0].source == a &&
			      std::fabs(eA[0].sx - 1.0f) < 1e-4f,
		      "merge: elements of the 2-up = its own picture, A and B with their boxes; of A = A full frame");
		const myobs::MergePlan fwdPlan = myobs::BuildMergePlan(e2, eA, myobs::MergeOptions());
		Check(fwdPlan.anyMatch && fwdPlan.items.size() == 3 && fwdPlan.items[0].a == 0 && fwdPlan.items[0].b < 0 &&
			      fwdPlan.items[1].a == 2 && fwdPlan.items[1].b < 0 && fwdPlan.items[2].a == 1 && fwdPlan.items[2].b == 0,
		      "merge plan 2-up -> A: A matched, background and B fade out under it, A (growing) on top");
		const myobs::MergePlan backPlan = myobs::BuildMergePlan(eA, e2, myobs::MergeOptions());
		Check(backPlan.anyMatch && backPlan.items.size() == 3 && backPlan.items[0].b == 0 && backPlan.items[0].a < 0 &&
			      backPlan.items[1].a == 0 && backPlan.items[1].b == 1 && backPlan.items[2].b == 2 && backPlan.items[2].a < 0,
		      "merge plan A -> 2-up: the background comes in under A, B over it in its box");
		Check(!myobs::BuildMergePlan(e2, sw.MergeElements(3), myobs::MergeOptions()).anyMatch, "merge plan: nothing in common = no match (FADE)");

		/* the picture at 25 / 50 / 75 % (T-bar moving a MERGE: the level holds still for the reading) */
		uint32_t stride = 0;
		auto program = [&]() {
			obs_source_t *o = obs_get_output_source(0);
			auto px = ReadSource(o, kW, kH, stride);
			obs_source_release(o);
			return px;
		};
		auto level = [&](float pos) {
			sw.SetTBar(pos);
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
			return program();
		};
		struct Box {
			int l = -1, r = -1, t = -1, b = -1;
			int W() const { return r - l + 1; }
		};
		auto isA = [](std::array<int, 3> p) { return p[0] > 200 && p[1] < 70 && p[2] < 70; };
		auto box = [&](const std::vector<uint8_t> &px) {
			Box bx;
			if (px.empty())
				return bx;
			for (int x = 0; x < (int)kW; x++)
				if (isA(at(px, stride, x, kH / 2))) {
					if (bx.l < 0)
						bx.l = x;
					bx.r = x;
				}
			for (int y = 0; y < (int)kH; y++)
				if (isA(at(px, stride, 200, y))) {
					if (bx.t < 0)
						bx.t = y;
					bx.b = y;
				}
			return bx;
		};
		auto describe = [](const Box &x) {
			return std::to_string(x.l) + ".." + std::to_string(x.r) + " x " + std::to_string(x.t) + ".." + std::to_string(x.b);
		};
		const float levels[3] = {0.25f, 0.5f, 0.75f};
		sw.SetPreview(1);
		sw.SetTBarTransition(myobs::MixTransition::Merge);
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		Box fwd[3];
		int green[3] = {}, blue[3] = {};
		bool widthOk = true;
		std::string seen;
		for (int i = 0; i < 3; i++) {
			const auto px = level(levels[i]);
			fwd[i] = box(px);
			if (!px.empty()) {
				green[i] = at(px, stride, 567, kH / 2)[1]; /* inside B's box, right of A all the way to 75 % ... */
				blue[i] = at(px, stride, 630, 10)[2];     /* the 2-up's own picture in the corner */
			}
			const float e = myobs::MergeEase(MergeEasing::EaseInOut, levels[i]);
			widthOk = widthOk && std::abs(fwd[i].W() - (256.0f + 384.0f * e)) <= 4.0f;
			seen += " " + describe(fwd[i]);
		}
		const bool grows = fwd[0].l > fwd[1].l && fwd[1].l > fwd[2].l && fwd[0].r < fwd[1].r && fwd[1].r < fwd[2].r &&
				   fwd[0].t > fwd[1].t && fwd[1].t > fwd[2].t && fwd[0].b < fwd[1].b && fwd[1].b < fwd[2].b && fwd[0].l > 40 && fwd[0].l < 60;
		Check(grows && widthOk, "merge 2-up -> A: A's rectangle grows monotonically out of its box to the full frame (25/50/75 %:" + seen + ")");
		Check(green[0] > 20 && green[0] < 250 && green[1] < green[0] && green[1] > 5 && blue[0] > blue[1] && blue[1] > blue[2],
		      "merge 2-up -> A: B and the background fade out (B " + std::to_string(green[0]) + " > " + std::to_string(green[1]) +
			      ", background " + std::to_string(blue[0]) + " > " + std::to_string(blue[1]) + " > " + std::to_string(blue[2]) + ")");
		sw.SetTBar(1.0f);
		for (int i = 0; i < 100 && sw.Transitioning(); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		auto same = [&](const std::vector<uint8_t> &x, const std::vector<uint8_t> &y) {
			int worst = x.empty() || x.size() != y.size() ? 255 : 0;
			for (size_t k = 0; worst < 255 && k < x.size(); k++)
				worst = std::max(worst, std::abs((int)x[k] - (int)y[k]));
			return worst;
		};
		{
			const auto out = program();
			uint32_t s2 = 0;
			const auto want = ReadSource(sw.InputScene(1), kW, kH, s2);
			const int worst = same(out, want);
			Check(sw.Program() == 1 && sw.Preview() == 0 && worst <= 1,
			      "merge 2-up -> A: the end frame is the Preview input exactly (worst " + std::to_string(worst) + ")");
		}

		/* back: A full -> the 2-up (the bar rests at the other end now) */
		Box back[3];
		seen.clear();
		widthOk = true;
		int greenBack[3] = {};
		for (int i = 0; i < 3; i++) {
			const auto px = level(1.0f - levels[i]);
			back[i] = box(px);
			if (!px.empty())
				greenBack[i] = at(px, stride, 567, kH / 2)[1];
			const float e = myobs::MergeEase(MergeEasing::EaseInOut, levels[i]);
			/* B's box lies over A (B is above A in the 2-up): the size is read along the column (height) */
			widthOk = widthOk && std::abs((back[i].b - back[i].t + 1) - (360.0f - 216.0f * e)) <= 4.0f;
			seen += " " + describe(back[i]);
		}
		const bool shrinks = back[0].l < back[1].l && back[1].l < back[2].l && back[0].t < back[1].t && back[1].t < back[2].t &&
				     back[0].b > back[1].b && back[1].b > back[2].b;
		Check(shrinks && widthOk, "merge A -> 2-up: A zooms back into its box (25/50/75 %:" + seen + ")");
		Check(greenBack[2] > greenBack[1] && greenBack[2] > 20, "merge A -> 2-up: B fades in (" + std::to_string(greenBack[1]) + " < " +
										  std::to_string(greenBack[2]) + ")");
		sw.SetTBar(0.0f);
		for (int i = 0; i < 100 && sw.Transitioning(); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		{
			const auto out = program();
			uint32_t s2 = 0;
			const auto want = ReadSource(sw.InputScene(0), kW, kH, s2);
			const int worst = same(out, want);
			Check(sw.Program() == 0 && worst <= 1, "merge A -> 2-up: the end frame is the 2-up exactly (worst " + std::to_string(worst) + ")");
		}

		/* nothing in common (2-up -> C): MERGE = FADE */
		sw.SetPreview(3);
		std::this_thread::sleep_for(std::chrono::milliseconds(80));
		const auto mergeMid = level(0.5f);
		level(0.0f); /* back at rest: cancelled */
		sw.SetTBarTransition(myobs::MixTransition::Fade);
		const auto fadeMid = level(0.5f);
		level(0.0f);
		const int worst = same(mergeMid, fadeMid);
		Check(sw.Program() == 0 && !mergeMid.empty() && worst <= 2 && at(mergeMid, stride, 600, 20)[0] > 60,
		      "merge without a match looks exactly like a FADE (worst " + std::to_string(worst) + ")");

		/* options: «cut» - the rest is gone at once; the move goes on */
		myobs::MergeOptions o;
		o.unmatched = myobs::MergeUnmatched::Cut;
		sw.SetMergeOptions(o);
		sw.SetPreview(1);
		sw.SetTBarTransition(myobs::MixTransition::Merge);
		std::this_thread::sleep_for(std::chrono::milliseconds(80));
		const auto cutMid = level(0.25f);
		Check(!cutMid.empty() && at(cutMid, stride, 567, kH / 2)[1] < 8 && at(cutMid, stride, 630, 10)[2] < 8 && box(cutMid).l < 45,
		      "merge «non-matching: cut»: B and the background gone at once, A moving");
		level(0.0f);
		sw.SetMergeOptions(myobs::MergeOptions());
		sw.SetTBarTransition(myobs::MixTransition::Fade);
	}
	obs_source_release(bg);
	obs_source_release(a);
	obs_source_release(b);
	obs_source_release(c);

	/* frame-coded inputs in a 2-up, automatic MERGE on the switcher tick: exactly 15 frames for 500 ms,
	 * the 2-up's own code before, A's code clean after */
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_codes.clear();
	}
	obs_source_t *in[3] = {MakeInput(3), MakeInput(1), MakeInput(2)};
	uint64_t startFrame = 0, endFrame = 0;
	std::mutex m;
	{
		myobs::Switcher sw;
		sw.SetEventCallback([&](const myobs::Switcher::Event &e) {
			std::lock_guard<std::mutex> lock(m);
			if (e.kind == myobs::Switcher::Event::Kind::FadeStart)
				startFrame = e.frame;
			if (e.kind == myobs::Switcher::Event::Kind::FadeEnd)
				endFrame = e.frame;
		});
		sw.AddInput(in[0], "2-up");
		sw.AddInput(in[1], "A");
		sw.AddInput(in[2], "B");
		myobs::LayerSpec la;
		la.input = in[1];
		la.transition = myobs::LayerSpec::Transition::Cut;
		la.scaleX = la.scaleY = 0.4f;
		la.x = kW * 0.27f;
		la.y = kH * 0.6f;
		myobs::LayerSpec lb = la;
		lb.input = in[2];
		lb.x = kW * 0.73f;
		sw.SetLayer(0, 0, la);
		sw.SetLayer(0, 1, lb);
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		video_scale_info conv = {};
		conv.format = VIDEO_FORMAT_I420;
		conv.width = kW;
		conv.height = kH;
		conv.range = VIDEO_RANGE_PARTIAL;
		conv.colorspace = VIDEO_CS_709;
		obs_add_raw_video_callback(&conv, OnFrame, nullptr);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		sw.SetPreview(1);
		myobs::MergeOptions o;
		o.easing = MergeEasing::Overshoot;
		sw.Merge(500, o);
		for (int i = 0; i < 300 && (sw.PendingRequests() || sw.Transitioning() || !endFrame); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		obs_remove_raw_video_callback(OnFrame, nullptr);
		Check(sw.Program() == 1 && sw.Preview() == 0, "merge (frame-coded 2-up): A on air, the 2-up to Preview");
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
	std::vector<int> codes;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		codes = g_codes;
	}
	Check(endFrame - startFrame == 15, "merge (frame-coded 2-up): 500 ms at 30 fps takes exactly 15 frames (" +
						   std::to_string(endFrame - startFrame) + ")");
	Check(codes.size() > 10 && (codes.front() >> 12) == 3 && (codes.back() >> 12) == 1,
	      "merge (frame-coded 2-up): the 2-up before, A clean after (" + std::to_string(codes.size()) + " clean frames)");
}

/* ---- zones and «remove a colour cast» (colorgrade.hpp 7b) ---- */

/* CIE Lab (D65) of a linear sRGB colour */
std::array<float, 3> LabOf(const float lin[3])
{
	const float X = 0.4124f * lin[0] + 0.3576f * lin[1] + 0.1805f * lin[2];
	const float Y = 0.2126f * lin[0] + 0.7152f * lin[1] + 0.0722f * lin[2];
	const float Z = 0.0193f * lin[0] + 0.1192f * lin[1] + 0.9505f * lin[2];
	auto f = [](float t) { return t > 0.008856f ? std::cbrt(t) : 7.787f * t + 16.0f / 116.0f; };
	const float fx = f(X / 0.95047f), fy = f(Y), fz = f(Z / 1.08883f);
	return {116.0f * fy - 16.0f, 500.0f * (fx - fy), 200.0f * (fy - fz)};
}
float DeltaE(std::array<float, 3> a, std::array<float, 3> b)
{
	return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}
/* a video-gamma colour through a grade (CPU), back in video gamma */
std::array<float, 3> GradeVideo3(const myobs::Grade &g, std::array<float, 3> in)
{
	float v[3];
	for (int k = 0; k < 3; k++)
		v[k] = myobs::SrgbDecode(in[(size_t)k]);
	myobs::ApplyGrade(myobs::MakeParams(g, nullptr), nullptr, myobs::BakeCurves(g), v);
	return {myobs::SrgbEncode(v[0]), myobs::SrgbEncode(v[1]), myobs::SrgbEncode(v[2])};
}
std::array<float, 3> LabOfVideo(std::array<float, 3> v)
{
	const float lin[3] = {myobs::SrgbDecode(v[0]), myobs::SrgbDecode(v[1]), myobs::SrgbDecode(v[2])};
	return LabOf(lin);
}

void TestColorZones()
{
	/* green light: a grey scale with a green shift; after «Green light: remove in greys» neutral, a saturated
	 * green patch (clothes, trees) almost unchanged */
	myobs::Grade cast;
	myobs::ApplyZonePreset(0, cast);
	float worstGrey = 0.0f;
	for (int i = 1; i <= 9; i++) {
		const float v = i / 10.0f;
		const auto lab = LabOfVideo(GradeVideo3(cast, {v, std::min(1.0f, v + 0.05f), v}));
		worstGrey = std::max(worstGrey, std::sqrt(lab[1] * lab[1] + lab[2] * lab[2]));
	}
	float worstGreen = 0.0f;
	for (std::array<float, 3> green : {std::array<float, 3>{0.2f, 0.7f, 0.2f}, {0.1f, 0.5f, 0.15f}, {0.35f, 0.8f, 0.3f}})
		worstGreen = std::max(worstGreen, DeltaE(LabOfVideo(green), LabOfVideo(GradeVideo3(cast, green))));
	Check(worstGrey < 2.0f && worstGreen < 3.0f, "colour zones: «remove the cast» - green-shifted greys neutral (ΔE " + std::to_string(worstGrey) +
							     " < 2), saturated greens kept (ΔE " + std::to_string(worstGreen) + " < 3)");
	myobs::Grade magenta;
	myobs::ApplyZonePreset(1, magenta);
	const auto mg = LabOfVideo(GradeVideo3(magenta, {0.55f, 0.5f, 0.55f}));
	const auto gUntouched = GradeVideo3(magenta, {0.5f, 0.55f, 0.5f});
	Check(std::sqrt(mg[1] * mg[1] + mg[2] * mg[2]) < 2.0f && std::fabs(gUntouched[1] - 0.55f) < 0.005f,
	      "colour zones: «magenta light» removes magenta in greys, a green cast stays (other hue)");
	/* limited to zones: only the shadows ticked - a cast mid grey stays */
	myobs::Grade onlyShadows = cast;
	onlyShadows.cast.lum = {true, 0.0f, 0.2f, 0.0f, 0.15f};
	const auto darkOut = LabOfVideo(GradeVideo3(onlyShadows, {0.1f, 0.15f, 0.1f}));
	const auto midOut = GradeVideo3(onlyShadows, {0.5f, 0.55f, 0.5f});
	Check(std::sqrt(darkOut[1] * darkOut[1] + darkOut[2] * darkOut[2]) < 2.0f && midOut[1] - midOut[0] > 0.04f,
	      "colour zones: the cast removal limited to the shadows leaves the mids alone");

	/* hue in the shadows changes only the dark patches */
	myobs::Grade sh;
	sh.zones[0].hue = 90.0f;
	float darkMove = 0.0f, brightMove = 0.0f;
	for (int i = 0; i < 10; i++) {
		const float v = 0.05f + i * 0.1f;
		const std::array<float, 3> in = {std::min(1.0f, v * 1.3f), v, v * 0.7f};
		const float d = DeltaE(LabOfVideo(in), LabOfVideo(GradeVideo3(sh, in)));
		if (v < 0.2f)
			darkMove = std::max(darkMove, d);
		else if (v > 0.5f)
			brightMove = std::max(brightMove, d);
	}
	Check(darkMove > 3.0f && brightMove < 0.01f, "colour zones: hue in «Shadows» turns the dark patches (ΔE " + std::to_string(darkMove) +
							 "), the bright ones not at all (ΔE " + std::to_string(brightMove) + ")");
	/* smooth: no step between neighbouring levels */
	myobs::Grade warm;
	myobs::ApplyZonePreset(3, warm);
	float worstStep = 0.0f;
	std::array<float, 3> prev = GradeVideo3(warm, {0, 0, 0});
	for (int i = 1; i <= 200; i++) {
		const float v = i / 200.0f;
		const auto o = GradeVideo3(warm, {v, v, v});
		for (int k = 0; k < 3; k++)
			worstStep = std::max(worstStep, std::fabs(o[(size_t)k] - prev[(size_t)k]));
		prev = o;
	}
	Check(worstStep < 0.02f, "colour zones: «Highlights warmer» changes smoothly over the grey scale (largest step " + std::to_string(worstStep) + ")");

	/* the «make neutral» eyedropper: a mid grey with a green-yellow cast, clicked -> neutral */
	myobs::Grade n;
	const std::array<float, 3> cast3 = {0.5f, 0.56f, 0.46f};
	const auto seen = GradeVideo3(n, cast3);
	const float seenF[3] = {seen[0], seen[1], seen[2]};
	const bool took = myobs::NeutralizeZone(n, 1, seenF);
	const auto after = LabOfVideo(GradeVideo3(n, cast3));
	Check(took && std::sqrt(after[1] * after[1] + after[2] * after[2]) < 1.0f, "colour zones: «make neutral» in the mids makes the clicked grey neutral");
	const float black[3] = {0.02f, 0.03f, 0.02f};
	Check(!myobs::NeutralizeZone(n, 2, black), "colour zones: «make neutral» in the highlights refuses a dark colour");

	/* saved and read back */
	myobs::Grade z;
	z.zones[0] = {12.0f, 1.3f, -0.2f, 0.4f, 0.1f};
	z.zones[2].bright = -0.3f;
	z.zoneEdges = {0.15f, 0.3f, 0.75f, 0.85f};
	z.showZones = true;
	z.cast.on = true;
	z.cast.hue = {true, 150.0f, 200.0f, 10.0f, 20.0f}; /* past +180 */
	z.cast.sat = {false, 0.1f, 0.5f, 0.05f, 0.2f};
	z.cast.lum = {true, 0.2f, 0.6f, 0.1f, 0.1f};
	z.cast.shift = -35.0f;
	z.cast.sat2 = 0.7f;
	z.cast.bright = 0.2f;
	z.cast.show = true;
	const myobs::Grade back = myobs::GradeFromJson(myobs::GradeToJson(z));
	auto same = [](const myobs::GradeRange &a, const myobs::GradeRange &b) {
		return a.on == b.on && std::fabs(a.begin - b.begin) < 1e-4f && std::fabs(a.end - b.end) < 1e-4f && std::fabs(a.slopeLow - b.slopeLow) < 1e-4f &&
		       std::fabs(a.slopeHigh - b.slopeHigh) < 1e-4f;
	};
	bool edgesBack = true;
	for (size_t i = 0; i < 4; i++)
		edgesBack = edgesBack && std::fabs(back.zoneEdges[i] - z.zoneEdges[i]) < 1e-5f;
	Check(back.zones[0].hue == 12.0f && std::fabs(back.zones[0].sat - 1.3f) < 1e-5f && std::fabs(back.zones[0].green + 0.2f) < 1e-5f &&
		      std::fabs(back.zones[0].yellow - 0.4f) < 1e-5f && std::fabs(back.zones[2].bright + 0.3f) < 1e-5f && edgesBack && back.showZones &&
		      back.cast.on && same(back.cast.hue, z.cast.hue) && same(back.cast.sat, z.cast.sat) && same(back.cast.lum, z.cast.lum) &&
		      back.cast.shift == -35.0f && std::fabs(back.cast.sat2 - 0.7f) < 1e-5f && std::fabs(back.cast.bright - 0.2f) < 1e-5f && back.cast.show,
	      "colour zones: saved and read back (zones, 4 edges, show, the selection with its ranges and corrections)");
	{ /* an old grade (two edges + softness, «remove a cast» with width / strength / protect / zones) reads as the same picture */
		obs_data_t *d = obs_data_create();
		obs_data_set_double(d, "zone_low", 0.3);
		obs_data_set_double(d, "zone_high", 0.7);
		obs_data_set_double(d, "zone_soft", 0.2);
		obs_data_set_bool(d, "cast_on", true);
		obs_data_set_double(d, "cast_hue", -130.0);
		obs_data_set_double(d, "cast_width", 60.0);
		obs_data_set_double(d, "cast_strength", 1.0);
		obs_data_set_double(d, "cast_protect", 0.5);
		const myobs::Grade old = myobs::GradeFromData(d);
		obs_data_release(d);
		const auto e = old.zoneEdges;
		float worst = 0.0f;
		for (int i = 1; i <= 9; i++) {
			const float v = i / 10.0f;
			const auto lab = LabOfVideo(GradeVideo3(old, {v, std::min(1.0f, v + 0.05f), v}));
			worst = std::max(worst, std::sqrt(lab[1] * lab[1] + lab[2] * lab[2]));
		}
		Check(std::fabs(e[0] - 0.2f) < 1e-5f && std::fabs(e[1] - 0.4f) < 1e-5f && std::fabs(e[2] - 0.6f) < 1e-5f && std::fabs(e[3] - 0.8f) < 1e-5f &&
			      old.cast.Active() && worst < 2.0f,
		      "colour zones: an old saved grade (edges + softness, «remove a cast») reads into the new zones and selection (greys ΔE " +
			      std::to_string(worst) + ")");
	}
	{ /* Edius-style edges: zones add up to 1; fully shadows / mids / highlights inside their ranges */
		myobs::Grade e;
		e.zoneEdges = {0.2f, 0.4f, 0.6f, 0.8f};
		const myobs::GradeParams p = myobs::MakeParams(e, nullptr);
		bool ok = true;
		for (int i = 0; i <= 100; i++) {
			float w[3];
			myobs::ZoneWeights(p, i / 100.0f, w);
			ok = ok && std::fabs(w[0] + w[1] + w[2] - 1.0f) < 1e-5f;
		}
		float a[3], m[3], h[3];
		myobs::ZoneWeights(p, 0.1f, a);
		myobs::ZoneWeights(p, 0.5f, m);
		myobs::ZoneWeights(p, 0.9f, h);
		Check(ok && a[0] == 1.0f && m[1] == 1.0f && h[2] == 1.0f, "colour zones: the four edges - shadows, mids, highlights full in their ranges, sum 1");
	}
	{ /* the selection: hue range across ±180, slopes, saturation and luminance ranges */
		myobs::GradeCast c;
		c.on = true;
		c.hue = {true, 170.0f, 190.0f, 10.0f, 10.0f};
		c.sat = {false, 0, 1, 0, 0};
		auto hueColour = [](float deg) {
			std::array<float, 3> v;
			myobs::HueBarRgb(deg, v.data());
			return v;
		};
		const float in1 = myobs::SelectionWeight(c, hueColour(179.0f).data());
		const float in2 = myobs::SelectionWeight(c, hueColour(-175.0f).data()); /* = 185 */
		const float half = myobs::SelectionWeight(c, hueColour(-165.0f).data()); /* = 195: half way down the slope */
		const float out = myobs::SelectionWeight(c, hueColour(90.0f).data());
		Check(in1 > 0.97f && in2 > 0.97f && half > 0.3f && half < 0.7f && out == 0.0f,
		      "colour selection: a hue range across ±180 selects both sides, the slope is gradual, other hues not");
		myobs::GradeCast g;
		g.on = true;
		g.hue.on = false;
		g.sat = {true, 0.0f, 0.1f, 0.0f, 0.1f};
		g.lum = {true, 0.4f, 0.6f, 0.1f, 0.1f};
		const float grey[3] = {0.5f, 0.52f, 0.5f}, red[3] = {0.8f, 0.2f, 0.2f}, dark[3] = {0.1f, 0.11f, 0.1f};
		Check(myobs::SelectionWeight(g, grey) > 0.97f && myobs::SelectionWeight(g, red) == 0.0f && myobs::SelectionWeight(g, dark) == 0.0f,
		      "colour selection: saturation and luminance ranges - a near-grey mid selected, a red and a dark one not");
		/* the eyedropper centres the hue range on the clicked colour */
		myobs::GradeCast p;
		const auto skin = hueColour(123.0f);
		myobs::PickSelection(p, skin.data());
		Check(p.on && std::fabs((p.hue.begin + p.hue.end) * 0.5f - 123.0f) < 1.0f, "colour selection: the eyedropper centres the hue range");
	}
	{ /* «turn the cast»: the hue shift moves the selected colour toward another hue, unselected colours stay */
		myobs::Grade t;
		t.cast.on = true;
		t.cast.hue = {true, -150.0f, -110.0f, 20.0f, 20.0f};
		t.cast.sat = {false, 0, 1, 0, 0};
		t.cast.sat2 = 1.0f;
		t.cast.shift = 60.0f;
		std::array<float, 3> green;
		myobs::HueBarRgb(-130.0f, green.data());
		const auto o = GradeVideo3(t, green);
		const float before = myobs::CastHueOf(green.data()), after = myobs::CastHueOf(o.data());
		float turned = after - before;
		if (turned > 180.0f)
			turned -= 360.0f;
		if (turned < -180.0f)
			turned += 360.0f;
		std::array<float, 3> red;
		myobs::HueBarRgb(110.0f, red.data());
		const auto ro = GradeVideo3(t, red);
		Check(std::fabs(std::fabs(turned) - 60.0f) < 12.0f && DeltaE(LabOfVideo(red), LabOfVideo(ro)) < 0.05f,
		      "colour selection: «hue shift» turns the selected colour by about 60° (" + std::to_string(turned) + "°), other colours stay");
		myobs::Grade r = t;
		r.cast.shift = 0.0f;
		r.cast.sat2 = 0.0f;
		const auto gone = LabOfVideo(GradeVideo3(r, green));
		Check(std::sqrt(gone[1] * gone[1] + gone[2] * gone[2]) < 2.0f, "colour selection: saturation 0 removes the selected colour (grey)");
	}
	Check(myobs::GradeFromJson(myobs::GradeToJson(myobs::Grade())).IsIdentity() && !cast.IsIdentity(),
	      "colour zones: an old grade without zones reads as none; a zone preset is a grade");

	/* GPU = CPU reference over the 144 colours: cast removal, zones with hue / balance / brightness / edges, the
	 * eyedropper's result, on a source and on a layer */
	RegisterSwatch();
	obs_data_t *sd = obs_data_create();
	obs_data_set_int(sd, "mode", 0);
	obs_source_t *src = obs_source_create_private("myobs_test_swatch", "zones swatch", sd);
	obs_data_release(sd);
	myobs::Grade mix;
	mix.zones[0] = {-40.0f, 1.4f, 0.2f, -0.5f, 0.05f};
	mix.zones[1] = {15.0f, 0.7f, -0.3f, 0.2f, 0.0f};
	mix.zones[2] = {0.0f, 1.2f, 0.1f, 0.6f, -0.1f};
	mix.zoneEdges = {0.15f, 0.45f, 0.55f, 0.85f};
	mix.contrast = 1.1f;
	struct Case {
		const char *name;
		myobs::Grade g;
	};
	myobs::Grade shown;
	shown.showZones = true;
	myobs::Grade turn; /* a selection over ±180 with all three ranges, turned, desaturated, brighter */
	turn.cast.on = true;
	turn.cast.hue = {true, 160.0f, 215.0f, 25.0f, 30.0f};
	turn.cast.sat = {true, 0.05f, 0.6f, 0.05f, 0.3f};
	turn.cast.lum = {true, 0.25f, 0.7f, 0.15f, 0.2f};
	turn.cast.shift = 70.0f;
	turn.cast.sat2 = 0.6f;
	turn.cast.bright = 0.15f;
	myobs::Grade selShown = turn;
	selShown.cast.show = true;
	for (const Case &c : {Case{"cast removal (green light)", cast}, Case{"zones: hue, saturation, balance, brightness", mix},
			      Case{"«make neutral» result", n}, Case{"show zones", shown}, Case{"selection: hue shift, saturation, brightness", turn},
			      Case{"show the selection", selShown}}) {
		myobs::SetInputGrade(src, c.g);
		WaitGradeLut(src);
		int cells = 0;
		myobs::SetZonesViewRender(c.g.showZones || c.g.cast.show); /* the zone colours are drawn only for the «Цвет» panel's picture */
		const int worst = GradeWorst(src, c.g, nullptr, &cells);
		myobs::SetZonesViewRender(false);
		Check(cells == 144 && worst <= 3, std::string("colour zones GPU = CPU reference: ") + c.name + " (worst " + std::to_string(worst) + ")");
	}
	{ /* «Show zones» never on air: every other render draws the grade without the zone colours */
		myobs::SetInputGrade(src, shown);
		WaitGradeLut(src);
		myobs::Grade onAir = shown;
		onAir.showZones = false;
		int cells = 0;
		const int worst = GradeWorst(src, onAir, nullptr, &cells);
		Check(cells == 144 && worst <= 3, "colour zones: «Show zones» is not seen on air, only in the panel (worst " + std::to_string(worst) + ")");
	}
	obs_source_release(src);
	/* the speed: zones cost a few ALU per pixel, no extra pass */
	{
		obs_source_t *a = MakeRect(0, 0, kW, kH, 0x608060);
		myobs::Grade only;
		only.gain.master = 1.01f;
		myobs::SetInputGrade(a, only);
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		uint32_t st = 0;
		auto timeIt = [&]() {
			const uint64_t t0 = os_gettime_ns();
			for (int i = 0; i < 20; i++)
				(void)ReadSource(a, kW, kH, st);
			return (os_gettime_ns() - t0) / 1e6 / 20.0;
		};
		const double plain = timeIt();
		myobs::Grade full = mix;
		full.cast = cast.cast;
		myobs::SetInputGrade(a, full);
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		const double zoned = timeIt();
		std::printf("  colour zones: a frame %.2f ms without zones, %.2f ms with zones + cast removal\n", plain, zoned);
		Check(zoned < plain * 1.6 + 2.0, "colour zones: no extra pass - a frame with zones costs about the same (" + std::to_string(plain) + " / " +
							  std::to_string(zoned) + " ms)");
		obs_source_release(a);
	}
}

/* ---- colour of ONE layer (Switcher::SetLayerGrade): the grade on the layer's own source ---- */

/* the CPU reference: an 8-bit colour through the grades in order (each in linear light, as the shader) */
std::array<int, 3> GradeChain(uint32_t rgb, std::initializer_list<const myobs::Grade *> grades, const myobs::CubeLut *lut = nullptr)
{
	float v[3] = {myobs::SrgbDecode(((rgb >> 16) & 255) / 255.0f), myobs::SrgbDecode(((rgb >> 8) & 255) / 255.0f),
		      myobs::SrgbDecode((rgb & 255) / 255.0f)};
	for (const myobs::Grade *g : grades)
		myobs::ApplyGrade(myobs::MakeParams(*g, g->lutPath.empty() ? nullptr : lut), g->lutPath.empty() ? nullptr : lut, myobs::BakeCurves(*g), v);
	std::array<int, 3> out;
	for (int k = 0; k < 3; k++)
		out[(size_t)k] = (int)std::lround(std::clamp(myobs::SrgbEncode(v[k]), 0.0f, 1.0f) * 255.0f);
	return out;
}

void TestLayerGrade()
{
	RegisterSwatch();
	auto at = [](const std::vector<uint8_t> &px, uint32_t stride, int x, int y) {
		const uint8_t *p = &px[(size_t)y * stride + (size_t)x * 4];
		return std::array<int, 3>{p[0], p[1], p[2]};
	};
	auto diff = [](std::array<int, 3> a, std::array<int, 3> b) {
		return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
	};
	auto text = [](std::array<int, 3> c) { return std::to_string(c[0]) + "," + std::to_string(c[1]) + "," + std::to_string(c[2]); };
	constexpr uint32_t kGrey = 0x606060;
	obs_source_t *hostB = MakeRect(0, 0, kW, kH, 0x0000FF); /* Б: blue */
	obs_source_t *inA = MakeRect(0, 0, kW, kH, kGrey);       /* А: grey, full frame */
	obs_source_t *hostC = MakeRect(0, 0, kW, kH, 0x000000);  /* another input that shows А too */
	{
		myobs::Switcher sw;
		sw.AddInput(hostB, "B");
		sw.AddInput(inA, "A");
		sw.AddInput(hostC, "C");
		for (int i = 0; i < 100 && sw.Program() != 0; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		uint32_t stride = 0;
		auto scene = [&](int input) {
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
			return ReadSource(sw.InputScene(input), kW, kH, stride);
		};
		/* А as layer 1 of Б (half size, in the middle) and of C */
		myobs::LayerSpec l;
		l.input = inA;
		l.transition = myobs::LayerSpec::Transition::Cut;
		l.scaleX = l.scaleY = 0.5f;
		Check(sw.SetLayer(0, 0, l) && sw.SetLayer(2, 0, l), "layer colour: А is a layer of Б and of C");
		Check(!sw.HasLayerGrade(0, 0) && !sw.SetLayerGrade(0, 5, myobs::Grade()), "layer colour: none at first; an empty slot takes none");

		/* «red» gain on the layer of Б only */
		myobs::Grade red;
		red.gain.y = 0.6f; /* toward red on the vectorscope */
		red.gain.master = 1.1f;
		Check(sw.SetLayerGrade(0, 0, red) && sw.HasLayerGrade(0, 0) && sw.LayerGraded(0, 0), "layer colour: a red gain set on layer 1 of Б");
		const std::array<int, 3> wantRed = GradeChain(kGrey, {&red});
		auto px = scene(0);
		const auto inB = px.empty() ? std::array<int, 3>{} : at(px, stride, kW / 2, kH / 2);
		const auto bgB = px.empty() ? std::array<int, 3>{} : at(px, stride, 20, 20);
		Check(!px.empty() && diff(inB, wantRed) <= 3 && inB[0] > inB[1] + 30 && inB[0] > inB[2] + 30 && diff(bgB, {0, 0, 255}) <= 3,
		      "layer colour: in Б's picture the layer is red (" + text(inB) + ", reference " + text(wantRed) + "), Б's own picture untouched");
		px = scene(1);
		const auto ownA = px.empty() ? std::array<int, 3>{} : at(px, stride, kW / 2, kH / 2);
		Check(!px.empty() && diff(ownA, {0x60, 0x60, 0x60}) <= 1 && !myobs::HasInputGrade(inA),
		      "layer colour: А in its own picture is not changed (" + text(ownA) + ")");
		px = scene(2);
		const auto inC = px.empty() ? std::array<int, 3>{} : at(px, stride, kW / 2, kH / 2);
		Check(!px.empty() && diff(inC, {0x60, 0x60, 0x60}) <= 1, "layer colour: А as a layer of another input is not changed (" + text(inC) + ")");

		/* order: the source's grade first, then the layer's (gain 0.5 then offset +0.2 != offset then gain) */
		myobs::Grade src;
		src.gain.master = 0.5f;
		myobs::Grade lay;
		lay.offset.master = 0.2f;
		myobs::SetInputGrade(inA, src);
		sw.SetLayerGrade(0, 0, lay);
		const auto right = GradeChain(kGrey, {&src, &lay}), wrong = GradeChain(kGrey, {&lay, &src});
		px = scene(0);
		const auto both = px.empty() ? std::array<int, 3>{} : at(px, stride, kW / 2, kH / 2);
		Check(!px.empty() && diff(both, right) <= 3 && diff(right, wrong) > 15,
		      "layer colour: the source's grade first, the layer's on top (" + text(both) + ", reference " + text(right) + ", the other order " +
			      text(wrong) + ")");
		px = scene(1);
		const auto srcOnly = px.empty() ? std::array<int, 3>{} : at(px, stride, kW / 2, kH / 2);
		Check(diff(srcOnly, GradeChain(kGrey, {&src})) <= 3, "layer colour: А's own picture has only the source's grade (" + text(srcOnly) + ")");
		myobs::SetInputGrade(inA, myobs::Grade());
		myobs::Grade bypassed = lay;
		bypassed.bypass = true;
		sw.SetLayerGrade(0, 0, bypassed);
		px = scene(0);
		Check(!px.empty() && diff(at(px, stride, kW / 2, kH / 2), {0x60, 0x60, 0x60}) <= 1 && sw.HasLayerGrade(0, 0) && !sw.LayerGraded(0, 0),
		      "layer colour: bypass shows the layer as it is, the grade kept");

		/* kept with the slot: saved and read back, another input in the slot, moved with the layer, gone when cleared */
		sw.SetLayerGrade(0, 0, red);
		const std::string saved = myobs::GradeToJson(sw.LayerGrade(0, 0));
		sw.ClearLayer(0, 0);
		Check(!sw.HasLayerGrade(0, 0), "layer colour: a cleared layer has no grade");
		sw.SetLayer(0, 0, l);
		Check(!sw.HasLayerGrade(0, 0) && sw.SetLayerGrade(0, 0, myobs::GradeFromJson(saved)), "layer colour: the saved grade put back (project load)");
		px = scene(0);
		const auto loaded = px.empty() ? std::array<int, 3>{} : at(px, stride, kW / 2, kH / 2);
		Check(diff(loaded, wantRed) <= 3 && myobs::GradeToJson(sw.LayerGrade(0, 0)) == saved,
		      "layer colour: saved and loaded - the same grade, the same picture (" + text(loaded) + ")");
		myobs::LayerSpec lc = l;
		lc.input = hostC;
		sw.SetLayer(0, 0, lc);
		const bool kept = sw.HasLayerGrade(0, 0) && myobs::GradeToJson(sw.LayerGrade(0, 0)) == saved;
		sw.SetLayer(0, 0, l);
		sw.MoveLayer(0, 0, 3);
		const bool moved = sw.HasLayerGrade(0, 3) && !sw.HasLayerGrade(0, 0);
		sw.MoveLayer(0, 0, 3);
		Check(kept && moved && sw.HasLayerGrade(0, 0), "layer colour: stays with the slot (another input in it) and moves with the layer");

		/* MERGE Б -> А: the layer keeps its colour while it grows (the merge draws inputs apart) */
		sw.SetPreview(1);
		sw.SetTBarTransition(myobs::MixTransition::Merge);
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		auto program = [&](float pos) {
			sw.SetTBar(pos);
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
			obs_source_t *o = obs_get_output_source(0);
			auto out = ReadSource(o, kW, kH, stride);
			obs_source_release(o);
			return out;
		};
		px = program(0.1f);
		const auto early = px.empty() ? std::array<int, 3>{} : at(px, stride, kW / 2, kH / 2);
		px = program(0.9f);
		const auto late = px.empty() ? std::array<int, 3>{} : at(px, stride, kW / 2, kH / 2);
		Check(early[0] > early[1] + 20 && early[0] > early[2] + 20 && std::abs(late[0] - late[1]) < early[0] - early[1],
		      "layer colour: MERGE Б -> А - red layer at 10 % (" + text(early) + "), turning into А's own look by 90 % (" + text(late) + ")");
		sw.SetTBar(0.0f);
		for (int i = 0; i < 100 && sw.Transitioning(); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		sw.SetTBarTransition(myobs::MixTransition::Fade);

		/* LUT on a layer: changes while the picture runs never wait for the file */
		char *exe = os_get_executable_path_ptr("");
		const std::string dir = exe ? exe : "";
		bfree(exe);
		const std::string luts[2] = {dir + "layer-33.cube", dir + "layer-65.cube"};
		const std::string texts[2] = {MakeCubeText(33, true), MakeCubeText(65, true)};
		for (int i = 0; i < 2; i++)
			os_quick_write_utf8_file(luts[i].c_str(), texts[i].c_str(), texts[i].size(), false);
		std::atomic<bool> run{true};
		std::atomic<int> frames{0}, empty{0};
		std::thread drawer([&]() {
			while (run) {
				uint32_t st = 0;
				const std::vector<uint8_t> f = ReadSource(sw.InputScene(0), 96, 54, st);
				frames++;
				empty += f.empty();
			}
		});
		myobs::Grade lg;
		double slowest = 0.0;
		for (int i = 0; i < 40; i++) {
			lg.lutPath = luts[i % 2];
			lg.lutAmount = 0.3f + 0.7f * (float)(i % 5) / 4.0f;
			const uint64_t t0 = os_gettime_ns();
			sw.SetLayerGrade(0, 0, lg);
			obs_source_t *holder = sw.LayerGradeHolderRef(0, 0);
			(void)myobs::InputGradeLutState(holder);
			obs_source_release(holder);
			slowest = std::max(slowest, (os_gettime_ns() - t0) / 1e6);
			std::this_thread::sleep_for(std::chrono::milliseconds(15));
		}
		run = false;
		drawer.join();
		Check(slowest < 50.0 && frames > 10 && empty == 0, "layer colour: LUT changes on a layer never block, the picture kept running (" +
									     std::to_string(frames.load()) + " frames, slowest change " + std::to_string((int)slowest) + " ms)");
		lg.lutPath = luts[0];
		lg.lutAmount = 1.0f;
		sw.SetLayerGrade(0, 0, lg);
		{
			obs_source_t *holder = sw.LayerGradeHolderRef(0, 0);
			WaitGradeLut(holder);
			Check(myobs::InputGradeLutState(holder) == myobs::LutState::Ready, "layer colour: the layer's LUT read");
			obs_source_release(holder);
		}
		myobs::CubeLut lut;
		myobs::LoadCube(luts[0], lut);
		const auto wantLut = GradeChain(kGrey, {&lg}, &lut);
		px = scene(0);
		const auto gotLut = px.empty() ? std::array<int, 3>{} : at(px, stride, kW / 2, kH / 2);
		Check(diff(gotLut, wantLut) <= 3, "layer colour: the layer through its LUT = CPU reference (" + text(gotLut) + " / " + text(wantLut) + ")");
		for (const std::string &f : luts)
			os_unlink(f.c_str());
	}
	obs_source_release(hostB);
	obs_source_release(inA);
	obs_source_release(hostC);
}

/* ---- the base picture's transform (an input's own picture under its layers) ---- */

void TestBaseTransform()
{
	RegisterSwatch();
	auto at = [](const std::vector<uint8_t> &px, uint32_t stride, int x, int y) {
		const uint8_t *p = &px[(size_t)y * stride + (size_t)x * 4];
		return std::array<int, 4>{p[0], p[1], p[2], p[3]};
	};
	auto red = [](std::array<int, 4> c) { return c[0] > 200 && c[1] < 60 && c[2] < 60; };
	auto empty = [](std::array<int, 4> c) { return c[0] < 30 && c[1] < 30 && c[2] < 30; };
	obs_source_t *full = MakeRect(0, 0, kW, kH, 0xFF0000);          /* red full frame */
	obs_source_t *corner = MakeRect(0, 0, 100, 100, 0xFF0000, true); /* red square top left, transparent around */
	obs_source_t *blue = MakeRect(0, 0, kW, kH, 0x0000FF);
	{
		myobs::Switcher sw;
		sw.AddInput(full, "Full");
		sw.AddInput(corner, "Corner");
		sw.AddInput(blue, "Blue");
		for (int i = 0; i < 100 && sw.Program() != 0; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		uint32_t stride = 0;
		auto read = [&](int i) {
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
			return ReadSource(sw.InputScene(i), kW, kH, stride);
		};
		myobs::LayerSpec b;
		b.scaleX = b.scaleY = 0.5f;
		b.x = 160.0f;
		b.y = 90.0f;
		Check(sw.SetBase(0, b), "base: transform set");
		std::vector<uint8_t> px;
		bool quarter = false;
		for (int t = 0; t < 14 && !quarter; t++) { /* the new transform from the next frames on (a loaded runner: later) */
			px = read(0);
			quarter = !px.empty() && red(at(px, stride, 160, 90)) && red(at(px, stride, 10, 10)) && empty(at(px, stride, 330, 190)) &&
				  empty(at(px, stride, 500, 300));
		}
		Check(quarter, "base: scale 50 % moved to the top left quarter");
		b = myobs::LayerSpec();
		b.cropL = 320; /* the left half cut away; the rest stays centred: 160..480 */
		sw.SetBase(0, b);
		px = read(0);
		Check(red(at(px, stride, 200, 180)) && red(at(px, stride, 470, 180)) && empty(at(px, stride, 100, 180)) && empty(at(px, stride, 560, 180)),
		      "base: crop (left half) keeps the rest centred");
		b = myobs::LayerSpec();
		b.flipH = true;
		sw.SetBase(1, b);
		px = read(1);
		Check(red(at(px, stride, kW - 50, 50)) && empty(at(px, stride, 50, 50)), "base: mirror left-right");
		b.flipH = false;
		b.flipV = true;
		sw.SetBase(1, b);
		px = read(1);
		Check(red(at(px, stride, 50, kH - 50)) && empty(at(px, stride, 50, 50)), "base: mirror upside down");
		b.flipV = false;
		b.rotation = 180.0f;
		sw.SetBase(1, b);
		px = read(1);
		Check(red(at(px, stride, kW - 50, kH - 50)) && empty(at(px, stride, 50, 50)), "base: rotation 180°");
		b = myobs::LayerSpec();
		b.opacity = 0.5f;
		sw.SetBase(1, b);
		px = read(1);
		const auto half = at(px, stride, 50, 50);
		Check(half[0] > 60 && half[0] < 230 && half[3] > 60 && half[3] < 200,
		      "base: opacity 50 % (" + std::to_string(half[0]) + ", alpha " + std::to_string(half[3]) + ")");
		sw.SetBase(1, myobs::LayerSpec());
		px = read(1);
		Check(red(at(px, stride, 50, 50)) && at(px, stride, 50, 50)[3] > 250 && empty(at(px, stride, kW - 50, 50)),
		      "base: back to the plain picture (opacity filter gone, no transform)");
		/* the fit applies first: «stretch» still fills the frame under a transform */
		{
			obs_data_t *s = obs_source_get_settings(full);
			obs_data_set_string(s, myobs::Switcher::kFitKey, "stretch");
			obs_source_update(full, s);
			obs_data_release(s);
		}
		b = myobs::LayerSpec();
		b.scaleX = b.scaleY = 0.5f;
		b.x = 160.0f;
		b.y = 90.0f;
		sw.ApplyFit(0);
		sw.SetBase(0, b);
		px = read(0);
		Check(red(at(px, stride, 160, 90)) && empty(at(px, stride, 330, 190)), "base: transform on top of the fit mode");

		/* MERGE treats the base like a layer: Full (base 50 % top left) -> Blue holding Full as a layer
		 * scaled 2x so that quarter fills the frame: the red rectangle grows from 320x180 to the frame */
		myobs::LayerSpec l;
		l.input = full;
		l.transition = myobs::LayerSpec::Transition::Cut;
		l.scaleX = l.scaleY = 2.0f;
		l.x = 640.0f;
		l.y = 360.0f;
		Check(sw.SetLayer(2, 0, l), "base + merge: Blue shows Full as a layer (2x)");
		const auto e0 = sw.MergeElements(0), e2 = sw.MergeElements(2);
		Check(e0.size() == 1 && std::fabs(e0[0].cx - 160.0f) < 0.01f && std::fabs(e0[0].sx - 0.5f) < 1e-4f && e2.size() == 2 &&
			      e2[1].source == full && std::fabs(e2[1].cx - 320.0f) < 0.01f && std::fabs(e2[1].sx - 1.0f) < 1e-4f,
		      "base + merge: the base transform is in the elements (composed with the layer's)");
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		px = read(2);
		Check(red(at(px, stride, 20, 20)) && red(at(px, stride, kW - 20, kH - 20)), "base + merge: the layer shows the base quarter full frame");
		sw.SetPreview(2);
		sw.SetTBarTransition(myobs::MixTransition::Merge);
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		sw.SetTBar(0.5f);
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		obs_source_t *o = obs_get_output_source(0);
		px = ReadSource(o, kW, kH, stride);
		obs_source_release(o);
		int l0 = -1, r0 = -1;
		for (int x = 0; x < (int)kW && !px.empty(); x++)
			if (red(at(px, stride, x, 100))) {
				if (l0 < 0)
					l0 = x;
				r0 = x;
			}
		const float e = myobs::MergeEase(myobs::MergeEasing::EaseInOut, 0.5f);
		const float want = 320.0f + 320.0f * e;
		Check(l0 >= 0 && l0 <= 2 && std::abs((r0 - l0 + 1) - want) <= 5.0f,
		      "base + merge: halfway the base grows from its quarter (" + std::to_string(l0) + ".." + std::to_string(r0) + ")");
		sw.SetTBar(1.0f);
		for (int i = 0; i < 100 && sw.Transitioning(); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		sw.SetTBarTransition(myobs::MixTransition::Fade);
		Check(sw.Program() == 2, "base + merge: Blue on air at the end");
	}
	obs_source_release(full);
	obs_source_release(corner);
	obs_source_release(blue);
}

/* «3D студия» (core/studio.hpp): the camera's maths, then a set with two screens drawn and flown through */
void TestStudio()
{
	{ /* maths, no engine */
		const int two = myobs::StudioTemplateIndex("two");
		Check(two >= 0 && myobs::StudioScreens(two) == 2 && myobs::StudioAngleCount(two) == 4, "studio: template «two» has 2 screens, 4 angles");
		Check(myobs::StudioAngleFromText(two, "wide", 2) == 0 && myobs::StudioAngleFromText(two, "2", 0) == 2 &&
			      myobs::StudioAngleFromText(two, "screen1", 0) == 1 && myobs::StudioAngleFromText(two, "presenter", 0) == 3 &&
			      myobs::StudioAngleFromText(two, "next", 3) == 0 && myobs::StudioAngleFromText(two, "prev", 0) == 3 &&
			      myobs::StudioAngleFromText(two, "7", 0) == -1,
		      "studio: angle words (wide, 2, screen1, presenter, next, prev; 7 refused)");
		myobs::StudioSpeed sp;
		Check(myobs::StudioSpeedFromName("fast", sp) && sp == myobs::StudioSpeed::Fast && myobs::StudioSpeedMs(myobs::StudioSpeed::Cut) == 0 &&
			      !myobs::StudioSpeedFromName("warp", sp),
		      "studio: speeds cut / fast / medium / slow");
		for (int t = 0; t < myobs::StudioTemplateCount(); t++)
			for (int n = 1; n <= myobs::StudioScreens(t); n++) {
				double x, y, z, px = 0, py = 0;
				myobs::StudioScreenCentre(t, n, x, y, z);
				const bool wide = myobs::StudioProject(t, 0, x, y, z, 1920, 1080, px, py);
				Check(wide && px > 0 && px < 1920 && py > 0 && py < 1080,
				      std::string("studio: ") + myobs::StudioTemplateId(t) + " screen " + std::to_string(n) + " is in the wide shot");
				const bool close = myobs::StudioProject(t, n, x, y, z, 1920, 1080, px, py);
				Check(close && std::abs(px - 960) < 2 && std::abs(py - 540) < 2,
				      std::string("studio: ") + myobs::StudioTemplateId(t) + " angle " + std::to_string(n) + " looks at the centre of its screen");
			}
	}
	auto at = [](const std::vector<uint8_t> &img, uint32_t stride, int x, int y) {
		const uint8_t *p = &img[(size_t)y * stride + (size_t)x * 4];
		return std::array<int, 3>{p[0], p[1], p[2]};
	};
	auto close3 = [](std::array<int, 3> c, int r, int g, int b) { return std::abs(c[0] - r) < 40 && std::abs(c[1] - g) < 40 && std::abs(c[2] - b) < 40; };
	auto str = [](std::array<int, 3> c) { return std::to_string(c[0]) + "," + std::to_string(c[1]) + "," + std::to_string(c[2]); };
	obs_source_t *red = MakeRect(0, 0, kW, kH, 0xFF0000);
	obs_source_t *green = MakeRect(0, 0, kW, kH, 0x00FF00);
	{
		myobs::Switcher sw;
		obs_source_t *prog = MakeRect(0, 0, kW, kH, 0x202020);
		sw.AddInput(prog, "Program");
		const int r = sw.AddInput(red, "Red");
		const int g = sw.AddInput(green, "Green");
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "studio", "two");
		obs_source_t *studio = obs_source_create_private(myobs::kBlankSourceId, "Studio", s);
		obs_data_release(s);
		const int st = sw.AddInput(studio, "Studio");
		Check(myobs::IsStudio(studio) && myobs::StudioTemplateOf(studio) == myobs::StudioTemplateIndex("two"), "studio: a blank with «studio: two» is a 3D studio");
		myobs::LayerSpec l;
		l.transition = myobs::LayerSpec::Transition::Cut;
		l.input = red;
		Check(sw.SetLayer(st, myobs::kStudioScreenSlot, l), "studio: the red input on screen 1 (layer 2)");
		l.input = green;
		Check(sw.SetLayer(st, myobs::kStudioScreenSlot + 1, l), "studio: the green input on screen 2 (layer 3)");
		uint32_t stride = 0;
		auto read = [&]() {
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			return ReadSource(sw.InputScene(st), kW, kH, stride);
		};
		const int tw = myobs::StudioTemplateIndex("two");
		double x1, y1, z1, x2, y2, z2, p1x, p1y, p2x, p2y;
		myobs::StudioScreenCentre(tw, 1, x1, y1, z1);
		myobs::StudioScreenCentre(tw, 2, x2, y2, z2);
		myobs::StudioProject(tw, 0, x1, y1, z1, kW, kH, p1x, p1y);
		myobs::StudioProject(tw, 0, x2, y2, z2, kW, kH, p2x, p2y);
		auto img = read();
		Check(!img.empty(), "studio: the set is drawn");
		if (!img.empty()) {
			const auto c1 = at(img, stride, (int)p1x, (int)p1y), c2 = at(img, stride, (int)p2x, (int)p2y), top = at(img, stride, kW / 2, 8);
			std::printf("  studio wide: screen 1 %s, screen 2 %s, background top %s\n", str(c1).c_str(), str(c2).c_str(), str(top).c_str());
			Check(close3(c1, 255, 0, 0), "studio wide: screen 1 shows the red input in its place (" + str(c1) + ")");
			Check(close3(c2, 0, 255, 0), "studio wide: screen 2 shows the green input (" + str(c2) + ")");
			Check(!close3(top, 255, 0, 0) && !close3(top, 0, 255, 0), "studio wide: the built-in background around the screens (" + str(top) + ")");
		}
		{ /* every built-in background draws (its shader compiled), each its own; the background's brightness */
			auto set = [&](const char *key, double v, bool isInt) {
				obs_data_t *d = obs_data_create();
				if (isInt)
					obs_data_set_int(d, key, (long long)v);
				else
					obs_data_set_double(d, key, v);
				obs_source_update(studio, d);
				obs_data_release(d);
			};
			std::vector<std::string> seen;
			for (int look = 0; look < myobs::kStudioLooks; look++) {
				set("studio_look", look, true);
				const auto im = read();
				if (im.empty())
					continue;
				const auto a = at(im, stride, kW / 2, kH / 20), b = at(im, stride, kW / 10, kH * 3 / 10), f = at(im, stride, kW / 2, kH * 19 / 20);
				const std::string sig = str(a) + str(b) + str(f);
				std::printf("  studio look %d (%s): %s\n", look, myobs::StudioLookName(look), sig.c_str());
				Check(a[0] + a[1] + a[2] + b[0] + b[1] + b[2] + f[0] + f[1] + f[2] > 20, std::string("studio look «") + myobs::StudioLookName(look) + "» draws a background");
				Check(std::find(seen.begin(), seen.end(), sig) == seen.end(), std::string("studio look «") + myobs::StudioLookName(look) + "» differs from the others");
				seen.push_back(sig);
			}
			set("studio_look", 4, true);
			set("studio_bg_bright", 0.0, false);
			auto im = read();
			if (!im.empty()) {
				const auto a = at(im, stride, kW / 2, kH / 20);
				Check(a[0] + a[1] + a[2] < 12, "studio: background brightness 0 - a black background (" + str(a) + ")");
			}
			set("studio_bg_bright", 1.0, false);
			set("studio_look", 0, true);
		}
		{ /* a photo set: the studio picture, its screens, the presenter behind its desk (data/studio-sets) */
			const int ps = myobs::StudioTemplateIndex("set-01_beige_news");
			int photos = 0;
			for (int t = 0; t < myobs::StudioTemplateCount(); t++)
				photos += myobs::StudioIsPhotoSet(t) ? 1 : 0;
			Check(photos >= 10 && ps >= 0 && myobs::StudioScreens(ps) == 2, "studio: the 10 photo sets are installed as templates (" + std::to_string(photos) + ")");
			auto tmpl = [&](const char *id) {
				obs_data_t *d = obs_data_create();
				obs_data_set_string(d, "studio", id);
				obs_source_update(studio, d);
				obs_data_release(d);
			};
			if (ps >= 0) {
				tmpl("set-01_beige_news");
				myobs::SetStudioAngle(studio, 0, 0);
				auto im = read();
				std::this_thread::sleep_for(std::chrono::milliseconds(300)); /* the pictures load once */
				im = read();
				auto px = [&](double x, double y) { return at(im, stride, (int)(x / 3840.0 * kW), (int)(y / 2160.0 * kH)); };
				if (!im.empty()) {
					const auto s1 = px(615 + 535, 641 + 303), s2 = px(2159 + 535, 641 + 303), desk = px(1920, 1700), wall = px(200, 300);
					std::printf("  photo set: screen 1 %s, screen 2 %s, desk %s, wall %s\n", str(s1).c_str(), str(s2).c_str(), str(desk).c_str(), str(wall).c_str());
					Check(close3(s1, 255, 0, 0) && close3(s2, 0, 255, 0), "photo set: the inputs in the picture's two screens (" + str(s1) + " / " + str(s2) + ")");
					Check(!close3(desk, 255, 0, 0) && !close3(desk, 0, 255, 0) && desk[0] + desk[1] + desk[2] > 150, "photo set: the desk drawn (" + str(desk) + ")");
					Check(wall[0] + wall[1] + wall[2] > 100, "photo set: the studio picture around (" + str(wall) + ")");
				}
				/* the presenter (green, a full frame) stands behind the desk: seen above it, hidden by it */
				l.input = green;
				sw.SetLayer(st, myobs::kStudioPresenterSlot, l);
				im = read();
				if (!im.empty()) {
					const auto above = px(1920, 1100), behind = px(1920, 1420);
					Check(close3(above, 0, 255, 0), "photo set: the presenter above the desk (" + str(above) + ")");
					Check(!close3(behind, 0, 255, 0), "photo set: the desk in front of the presenter (" + str(behind) + ")");
				}
				sw.ClearLayer(st, myobs::kStudioPresenterSlot);
				/* the desk is layer 7: an input of the operator's takes the place of the set's own desk; hidden with
				 * «Show the desk» off; moved down out of the frame by its place in the set */
				l.input = red;
				Check(sw.SetLayer(st, myobs::kStudioDeskSlot, l), "photo set: an input as the desk (layer 7)");
				im = read();
				if (!im.empty()) {
					const auto d = px(1920, 1700);
					Check(close3(d, 255, 0, 0), "photo set: the desk layer drawn where the desk stands (" + str(d) + ")");
				}
				auto setNum = [&](const char *key, double v, bool isBool = false) {
					obs_data_t *d = obs_data_create();
					if (isBool)
						obs_data_set_bool(d, key, v != 0.0);
					else
						obs_data_set_double(d, key, v);
					obs_source_update(studio, d);
					obs_data_release(d);
				};
				setNum("studio_desk_on", 0.0, true);
				im = read();
				if (!im.empty()) {
					const auto d = px(1920, 1700);
					Check(!close3(d, 255, 0, 0), "photo set: «Show the desk» off hides it (" + str(d) + ")");
				}
				setNum("studio_desk_on", 1.0, true);
				setNum("studio_obj5_dy", -20.0); /* far below the frame */
				im = read();
				if (!im.empty()) {
					const auto d = px(1920, 1700);
					Check(!close3(d, 255, 0, 0), "photo set: the desk moved by its place in the set (" + str(d) + ")");
				}
				setNum("studio_obj5_dy", 0.0);
				sw.ClearLayer(st, myobs::kStudioDeskSlot);
				/* the camera to screen 1: the input itself fills the frame */
				myobs::SetStudioAngle(studio, 1, 0);
				im = read();
				if (!im.empty()) {
					const auto c = at(im, stride, kW / 2, kH / 2), e = at(im, stride, 3, 3);
					Check(close3(c, 255, 0, 0) && close3(e, 255, 0, 0), "photo set angle 1: screen 1 fills the frame (" + str(e) + " | " + str(c) + ")");
				}
				myobs::SetStudioAngle(studio, 0, 0);
				tmpl("two");
			}
		}
		/* cut to screen 1: it fills the frame */
		Check(myobs::SetStudioAngle(studio, 1, 0), "studio: the camera cuts to screen 1");
		img = read();
		if (!img.empty()) {
			const auto c = at(img, stride, kW / 2, kH / 2), l2 = at(img, stride, kW / 6, kH / 2), r2 = at(img, stride, kW * 5 / 6, kH / 2);
			Check(close3(c, 255, 0, 0) && close3(l2, 255, 0, 0) && close3(r2, 255, 0, 0),
			      "studio angle 1: screen 1 fills the frame (" + str(l2) + " | " + str(c) + " | " + str(r2) + ")");
		}
		/* fly to screen 2 at «fast»: moving, then there */
		Check(myobs::SetStudioAngle(studio, 2, myobs::StudioSpeedMs(myobs::StudioSpeed::Fast)) && myobs::StudioAngleOf(studio) == 2, "studio: the camera flies to screen 2");
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
		ReadSource(sw.InputScene(st), kW, kH, stride);
		const bool moving = myobs::StudioCameraMoving(studio);
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		img = read();
		if (!img.empty()) {
			const auto c = at(img, stride, kW / 2, kH / 2);
			Check(close3(c, 0, 255, 0) && !myobs::StudioCameraMoving(studio), "studio angle 2: after the flight screen 2 fills the frame (" + str(c) + ")");
		}
		Check(moving, "studio: the camera was moving during the flight (not a cut)");
		/* a screen switched off: its bezel stays a dark screen, not the input */
		sw.SetLayerVisible(st, myobs::kStudioScreenSlot + 1, false);
		img = read();
		if (!img.empty()) {
			const auto c = at(img, stride, kW / 2, kH / 2);
			Check(!close3(c, 0, 255, 0), "studio: a layer switched off leaves its screen (" + str(c) + ")");
		}
		{ /* the operator's corrections: angle 1 pulled back - the screen no longer fills the frame; reset - it does */
			sw.SetLayerVisible(st, myobs::kStudioScreenSlot + 1, true);
			obs_data_t *d = obs_data_create();
			obs_data_set_double(d, "studio_cam1_dz", -3.0);
			obs_data_set_double(d, "studio_refl_strength", 0.0);
			obs_source_update(studio, d);
			obs_data_release(d);
			myobs::SetStudioAngle(studio, 1, 0);
			img = read();
			if (!img.empty()) {
				const auto edge = at(img, stride, 4, 4), c = at(img, stride, kW / 2, kH / 2);
				Check(close3(c, 255, 0, 0) && !close3(edge, 255, 0, 0),
				      "studio editor: angle 1 moved back - the screen in the middle, the studio around it (" + str(edge) + ")");
			}
			myobs::StudioView v;
			Check(myobs::StudioViewOf(studio, v) && v.objects.size() == 3 && v.w == (uint32_t)kW,
			      "studio editor: the view lists 2 screens and the presenter (" + std::to_string(v.objects.size()) + ")");
			double px = 0, py = 0;
			if (!v.objects.empty())
				Check(myobs::StudioViewProject(v, v.objects[0].x, v.objects[0].y, v.objects[0].z, px, py) && std::abs(px - kW / 2) < 3 &&
					      std::abs(py - kH / 2) < 3,
				      "studio editor: screen 1's centre projects to the middle at angle 1 (" + std::to_string((int)px) + "," + std::to_string((int)py) + ")");
			d = obs_data_create();
			obs_data_set_double(d, "studio_cam1_dz", 0.0);
			obs_data_set_double(d, "studio_obj0_dx", 1.5);
			obs_source_update(studio, d);
			obs_data_release(d);
			myobs::SetStudioAngle(studio, 1, 0);
			img = read();
			if (!img.empty()) {
				const auto edge = at(img, stride, 4, 4);
				Check(close3(edge, 255, 0, 0), "studio editor: angle back to its place and screen 1 moved - the camera follows it, full frame again (" + str(edge) + ")");
			}
		}
		Check(!myobs::SetStudioAngle(studio, 9, 0), "studio: no angle 9 in «two»");
		obs_source_t *plain = sw.InputSource(r);
		Check(!myobs::IsStudio(plain) && !myobs::SetStudioAngle(plain, 1, 0), "studio: another input has no studio camera");
		(void)g;
		sw.RemoveInput(st);
		obs_source_release(studio);
		obs_source_release(prog);
	}
	obs_source_release(red);
	obs_source_release(green);
}
