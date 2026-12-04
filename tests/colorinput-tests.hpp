/* The «Цвет» input (core/colorsource.hpp): a solid colour with its opacity, linear and radial gradients
 * read back pixel by pixel (the GPU against the CPU maths of gradient.hpp), saved and read back, an input
 * of an older project (OBS's color_source_v3 settings) as before, the input as a full frame in its scene
 * and as the background layer of a «Пустой» input.
 *
 * Included by myobs-tests.cpp inside its anonymous namespace (uses Check, RenderRGBA, Px, ReadSource, kW, kH). */
namespace colorin {

obs_source_t *Make(const myobs::ColorFill &f, const char *name = "Colour")
{
	obs_data_t *s = obs_data_create();
	myobs::WriteColorFill(s, f);
	obs_source_t *src = obs_source_create_private(myobs::kColorSourceId, name, s);
	obs_data_release(s);
	return src;
}

/* the largest difference of a GPU pixel from the CPU maths at (x, y) over the colour channels and alpha */
int Diff(const std::vector<uint8_t> &img, const myobs::ColorFill &f, int x, int y)
{
	float c[4];
	myobs::ColorFillAt(f, x + 0.5f, y + 0.5f, (float)kW, (float)kH, c);
	const uint8_t *p = Px(img, x, y);
	int worst = 0;
	for (int k = 0; k < 4; k++)
		worst = std::max(worst, std::abs((int)p[k] - (int)std::lround(c[k] * 255.0f)));
	return worst;
}

void Run()
{
	myobs::Switcher sw; /* registers «Цвет» (and «Пустой») */
	Check(obs_source_get_display_name(myobs::kColorSourceId) != nullptr, "colour: «Colour» input registered (myobs_color)");

	/* a solid colour: the project's size, every pixel the colour */
	{
		myobs::ColorFill f;
		f.color = 0xFF5F3A1E; /* #1E3A5F */
		obs_source_t *c = Make(f);
		const auto img = RenderRGBA(c);
		const uint8_t *p = Px(img, 10, 10), *q = Px(img, kW - 3, kH - 3), *m = Px(img, kW / 2, kH / 2);
		std::printf("  solid #1E3A5F: RGBA %d %d %d %d (corner %d %d %d %d), size %ux%u\n", m[0], m[1], m[2], m[3], q[0], q[1], q[2], q[3],
			    obs_source_get_width(c), obs_source_get_height(c));
		auto exact = [](const uint8_t *px) {
			return std::abs(px[0] - 0x1E) <= 1 && std::abs(px[1] - 0x3A) <= 1 && std::abs(px[2] - 0x5F) <= 1 && px[3] == 255;
		};
		Check(obs_source_get_width(c) == kW && obs_source_get_height(c) == kH, "colour: the size of the project");
		Check(exact(p) && exact(q) && exact(m), "colour: solid #1E3A5F - every pixel that colour, opaque");
		obs_source_release(c);
	}
	/* opacity 50 %: half transparent, premultiplied */
	{
		myobs::ColorFill f;
		f.color = 0x80FFFFFF;
		obs_source_t *c = Make(f);
		const auto img = RenderRGBA(c);
		const uint8_t *p = Px(img, kW / 3, kH / 3);
		std::printf("  solid white at 50 %%: RGBA %d %d %d %d\n", p[0], p[1], p[2], p[3]);
		Check(std::abs(p[3] - 128) <= 2 && std::abs(p[0] - p[3]) <= 2 && std::abs(p[2] - p[3]) <= 2,
		      "colour: opacity 50 % - alpha 128, the colour premultiplied");
		f.color = 0x00FFFFFF;
		obs_source_t *z = Make(f);
		const auto none = RenderRGBA(z);
		Check(Px(none, kW / 2, kH / 2)[3] == 0, "colour: opacity 0 % - invisible");
		obs_source_release(z);
		obs_source_release(c);
	}
	/* linear gradient, top (black) to bottom (white) */
	{
		myobs::ColorFill f;
		f.mode = myobs::ColorMode::Gradient;
		f.gradient.type = myobs::GradientType::Linear;
		f.gradient.angle = 270.0f;
		f.gradient.stops = {{0.0f, 0xFF000000}, {1.0f, 0xFFFFFFFF}};
		obs_source_t *c = Make(f);
		const auto img = RenderRGBA(c);
		const int top = Px(img, kW / 2, 4)[0], mid = Px(img, kW / 2, kH / 2)[0], bottom = Px(img, kW / 2, kH - 5)[0];
		const int left = Px(img, 5, kH / 2)[0], right = Px(img, kW - 6, kH / 2)[0];
		int worst = 0;
		for (int y = 2; y < (int)kH; y += 17)
			for (int x = 3; x < (int)kW; x += 31)
				worst = std::max(worst, Diff(img, f, x, y));
		std::printf("  linear 270°: top %d, middle %d, bottom %d; left %d, right %d; worst difference from the CPU %d\n", top, mid, bottom, left,
			    right, worst);
		Check(top < 10 && bottom > 245 && std::abs(mid - 128) <= 6 && std::abs(left - right) <= 2,
		      "colour: linear gradient 270° goes from black at the top to white at the bottom, the same left and right");
		Check(worst <= 3, "colour: linear gradient - every sampled pixel as the CPU maths (±1 dithering)");
		obs_source_release(c);
	}
	/* radial gradient: black in the middle, white at the edges (radius 100 % = to the edges) */
	{
		myobs::ColorFill f;
		f.mode = myobs::ColorMode::Gradient;
		f.gradient.type = myobs::GradientType::Radial;
		f.gradient.stops = {{0.0f, 0xFF000000}, {1.0f, 0xFFFFFFFF}};
		obs_source_t *c = Make(f);
		const auto img = RenderRGBA(c);
		const int centre = Px(img, kW / 2, kH / 2)[0], half = Px(img, kW / 2 + kW / 4, kH / 2)[0];
		const int halfY = Px(img, kW / 2, kH / 2 + kH / 4)[0], edge = Px(img, kW - 2, kH / 2)[0], corner = Px(img, 2, 2)[0];
		int worst = 0;
		for (int y = 2; y < (int)kH; y += 13)
			for (int x = 3; x < (int)kW; x += 23)
				worst = std::max(worst, Diff(img, f, x, y));
		std::printf("  radial: centre %d, half way right %d / down %d, edge %d, corner %d; worst difference from the CPU %d\n", centre, half,
			    halfY, edge, corner, worst);
		Check(centre < 10 && std::abs(half - 128) <= 8 && std::abs(halfY - 128) <= 8 && edge > 245 && corner > 245,
		      "colour: radial gradient - dark in the middle, half way at half the radius, white at the edges and corners");
		Check(worst <= 3, "colour: radial gradient - every sampled pixel as the CPU maths");
		obs_source_release(c);
	}
	/* a gradient stop with opacity: transparent at the bottom */
	{
		myobs::ColorFill f;
		f.mode = myobs::ColorMode::Gradient;
		f.gradient.angle = 270.0f;
		f.gradient.stops = {{0.0f, 0xFF0000FF}, {1.0f, 0x000000FF}};
		obs_source_t *c = Make(f);
		const auto img = RenderRGBA(c);
		const uint8_t *t = Px(img, kW / 2, 2), *b = Px(img, kW / 2, kH - 3);
		Check(t[3] > 250 && t[0] > 250 && b[3] < 8, "colour: gradient with a transparent stop - opaque red at the top, transparent at the bottom");
		obs_source_release(c);
	}
	/* saved and read back (the project keeps obs_data_get_json of the settings) */
	{
		myobs::ColorFill f;
		f.mode = myobs::ColorMode::Gradient;
		f.color = 0xC0336699;
		f.gradient = myobs::ApplyColorPreset(myobs::Gradient{{}, 0, 0.5f, 0.5f, 1.0f, {{0.0f, 0xFF5F3A1E}, {1.0f, 0xFF120A06}}}, "vignette");
		f.gradient.stops.push_back({0.8f, 0x8020C0E0});
		obs_source_t *a = Make(f);
		obs_data_t *s = obs_source_get_settings(a);
		const std::string json = obs_data_get_json(s);
		obs_data_release(s);
		obs_data_t *back = obs_data_create_from_json(json.c_str());
		obs_source_t *b = obs_source_create_private(myobs::kColorSourceId, "Colour 2", back);
		const myobs::ColorFill r = myobs::ReadColorFill(back);
		obs_data_release(back);
		const bool same = r.mode == f.mode && r.color == f.color && r.gradient.type == myobs::GradientType::Radial &&
				  r.gradient.stops.size() == 4 && std::abs(r.gradient.scale - 1.42f) < 1e-4f && r.gradient.stops[2].color == 0x8020C0E0u;
		const auto ia = RenderRGBA(a), ib = RenderRGBA(b);
		int worst = 0;
		for (size_t i = 0; i < std::min(ia.size(), ib.size()); i++)
			worst = std::max(worst, std::abs((int)ia[i] - (int)ib[i]));
		std::printf("  saved and read back: %zu stops, picture difference %d\n", r.gradient.stops.size(), worst);
		Check(same && !ia.empty() && ia.size() == ib.size() && worst == 0,
		      "colour: saved and read back - the same mode, colour, gradient (4 stops, vignette) and the same picture");
		/* back to solid: the gradient is kept for later */
		obs_data_t *st = obs_source_get_settings(b);
		obs_data_set_string(st, "mode", "solid");
		obs_source_update(b, st); /* applied on the next engine tick */
		obs_data_release(st);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		const auto solid = RenderRGBA(b);
		const uint8_t *p = Px(solid, kW / 2, kH / 2);
		Check(std::abs(p[3] - 0xC0) <= 1 && std::abs(p[0] - (0x99 * 0xC0 + 127) / 255) <= 2,
		      "colour: switched to «Solid» - the solid colour with its opacity (75 %)");
		obs_source_release(a);
		obs_source_release(b);
	}
	/* an input «Цвет» of an older project: the settings of OBS's color_source_v3 (colour, width, height), as
	 * the inputs list keeps them; it opens as the same solid colour at the project's size */
	{
		const char *saved = R"({"color":4278190335,"width":1920,"height":1080})"; /* 0xFF0000FF: red */
		obs_data_t *s = obs_data_create_from_json(saved);
		obs_source_t *c = obs_source_create_private(myobs::kColorSourceId, "Colour #ff0000", s);
		const myobs::ColorFill r = myobs::ReadColorFill(s);
		obs_data_release(s);
		const auto img = RenderRGBA(c);
		const uint8_t *p = Px(img, kW / 2, kH / 2), *q = Px(img, kW - 2, kH - 2);
		std::printf("  older project's colour: RGBA %d %d %d %d, size %ux%u\n", p[0], p[1], p[2], p[3], obs_source_get_width(c),
			    obs_source_get_height(c));
		Check(r.mode == myobs::ColorMode::Solid && r.color == 0xFF0000FFu && p[0] > 250 && p[1] < 3 && p[2] < 3 && p[3] == 255 &&
			      q[0] > 250 && q[3] == 255 && obs_source_get_width(c) == kW,
		      "colour: an input «Colour» of an older project opens as before (solid red, the whole frame)");
		/* and a black one with no colour set at all (OBS default never saved): opaque black */
		obs_data_t *e = obs_data_create_from_json(R"({"width":1920,"height":1080})");
		obs_source_t *k = obs_source_create_private(myobs::kColorSourceId, "Colour", e);
		obs_data_release(e);
		const auto ki = RenderRGBA(k);
		Check(Px(ki, 5, 5)[3] == 255 && Px(ki, 5, 5)[0] < 2, "colour: an older input without a colour shows opaque black");
		obs_source_release(k);

		/* as an input: its scene is the full frame of the colour (the scene's linear blending) */
		const int idx = sw.AddInput(c, "Old colour");
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		uint32_t stride = 0;
		const auto scene = ReadSource(sw.InputScene(idx), kW, kH, stride);
		auto at = [&](int x, int y) { return &scene[(size_t)y * stride + (size_t)x * 4]; };
		Check(!scene.empty() && at(3, 3)[0] > 250 && at(3, 3)[3] == 255 && at(kW - 4, kH - 4)[0] > 250 && at(kW / 2, kH / 2)[1] < 3,
		      "colour: the input's scene (program, overlays, screens, NDI take it) is the whole frame in the colour");
		/* the background layer of a «Пустой» input */
		obs_source_t *blank = obs_source_create_private(myobs::kBlankSourceId, "Blank", nullptr);
		const int bi = sw.AddInput(blank, "Blank");
		myobs::LayerSpec l;
		l.input = c;
		l.transition = myobs::LayerSpec::Transition::Cut;
		const bool set = sw.SetLayer(bi, 0, l);
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
		const auto host = ReadSource(sw.InputScene(bi), kW, kH, stride);
		auto hat = [&](int x, int y) { return &host[(size_t)y * stride + (size_t)x * 4]; };
		Check(set && !host.empty() && hat(kW / 2, kH / 2)[0] > 250 && hat(kW / 2, kH / 2)[3] == 255 && hat(5, kH - 6)[0] > 250,
		      "colour: as a layer it is the background of another input (the whole frame)");
		sw.ClearLayer(bi, 0);
		sw.RemoveInput(bi);
		sw.RemoveInput(idx);
		obs_source_release(blank);
		obs_source_release(c);
	}
	/* the presets: «Сверху вниз», «Виньетка», «Диагональ» keep the first and last colour */
	{
		myobs::Gradient from;
		from.stops = {{0.0f, 0xFF112233}, {1.0f, 0xFF445566}};
		const myobs::Gradient td = myobs::ApplyColorPreset(from, "top_down"), vg = myobs::ApplyColorPreset(from, "vignette"),
				      dg = myobs::ApplyColorPreset(from, "diagonal");
		Check(td.type == myobs::GradientType::Linear && td.angle == 270.0f && td.stops.front().color == 0xFF112233 &&
			      td.stops.back().color == 0xFF445566 && vg.type == myobs::GradientType::Radial && vg.stops.back().color == 0xFF445566 &&
			      dg.angle == 315.0f && myobs::ColorPresets().size() == 3,
		      "colour: presets top to bottom, vignette, diagonal keep the colours");
		/* diagonal: top left first colour, bottom right last */
		myobs::ColorFill f;
		f.mode = myobs::ColorMode::Gradient;
		f.gradient = myobs::ApplyColorPreset(myobs::Gradient{{}, 0, 0.5f, 0.5f, 1.0f, {{0.0f, 0xFF000000}, {1.0f, 0xFFFFFFFF}}}, "diagonal");
		obs_source_t *c = Make(f);
		const auto img = RenderRGBA(c);
		Check(Px(img, 2, 2)[0] < 12 && Px(img, kW - 3, kH - 3)[0] > 243 && Px(img, kW / 2, kH / 2)[0] > 110 && Px(img, kW / 2, kH / 2)[0] < 146,
		      "colour: diagonal - dark top left, light bottom right");
		obs_source_release(c);
	}
}

} // namespace colorin
