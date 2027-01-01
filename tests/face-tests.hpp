/* Tests of «Лицо» (core/face.hpp, core/facetrack.hpp): face effects following the faces.
 * Included by myobs-tests.cpp inside its anonymous namespace, after keyer-tests.hpp (uses keytest::MakePic,
 * Read, At; Check, kW, kH).
 *
 *   facetest::Math - no engine: masks by name, settings save / load, a synthetic face's axes (roll, the
 *                    foreshortening of a turned head), the field (skin region, eyes, the warps), mask placement.
 *   facetest::Run  - the filter on an input: it sits first in the chain (before the key), a synthetic face given
 *                    through the test hook goes the real path (tracker thread, field, GPU passes), the masks
 *                    draw their pixels where the face's eyes / mouth are, brightening lifts the face only, off =
 *                    the input as it is; then the real networks (ONNX Runtime on the processor, MYOBS_AI_CPU)
 *                    load and process frames, their time is printed. No real face picture is used. */

namespace facetest {

void Math()
{
	using namespace myobs;
	for (int i = 0; i < kFaceMaskKinds; i++)
		Check(FaceMaskFromKey(FaceMaskKey((FaceMaskKind)i)) == (FaceMaskKind)i, std::string("face: the mask «") + FaceMaskKey((FaceMaskKind)i) + "» by its name");
	Check(FaceMaskFromKey("nonsense") == FaceMaskKind::None, "face: an unknown mask name is no mask");
	for (int i = 1; i < kFaceMaskKinds; i++)
		Check(!FaceMaskParts((FaceMaskKind)i).empty(), std::string("face: the mask «") + FaceMaskKey((FaceMaskKind)i) + "» has its pictures");
	{
		FaceFx fx;
		fx.bypass = true;
		fx.smooth = 0.8f;
		fx.even = 0.1f;
		fx.bright = 0.0f;
		fx.eyeSharp = 0.6f;
		fx.slim = 0.3f;
		fx.eyes = 0.45f;
		fx.mask = FaceMaskKind::Crown;
		fx.maskOpacity = 0.7f;
		fx.maxFaces = 3;
		const FaceFx back = FaceFromJson(FaceToJson(fx));
		Check(SameFaceFx(fx, back), "face: the settings come back the same from the project file");
		FaceFx bad;
		bad.smooth = 7.0f;
		bad.maxFaces = 99;
		const FaceFx clamped = FaceFromJson(FaceToJson(bad));
		Check(clamped.smooth == 1.0f && clamped.maxFaces == kMaxFaces, "face: values out of range are clamped");
		Check(!FaceFromJson("{}").bypass && FaceFromJson("{}").mask == FaceMaskKind::None, "face: an empty record gives the defaults");
	}
	{ /* a synthetic face: axes */
		const FaceShape f = SyntheticFace(300.0f, 200.0f, 80.0f);
		const FaceAxes a = FaceAxesOf(f);
		std::printf("  face axes: origin %.1f,%.1f ex %.1f,%.1f ey %.1f,%.1f iod %.1f\n", a.ox, a.oy, a.exx, a.exy, a.eyx, a.eyy, a.iod);
		Check(std::fabs(a.iod - 80.0f) < 2.0f && std::fabs(a.ox - 300.0f) < 3.0f && std::fabs(a.oy - 200.0f) < 3.0f,
		      "face: the axes start between the eyes, the eye distance is the face's size");
		Check(a.exx > 75.0f && std::fabs(a.exy) < 4.0f && a.eyy > 75.0f && std::fabs(a.eyx) < 4.0f, "face: a straight face has straight axes");
		const FaceAxes r = FaceAxesOf(SyntheticFace(300.0f, 200.0f, 80.0f, 0.3f));
		Check(std::fabs(std::atan2(r.exy, r.exx) - 0.3f) < 0.05f, "face: a tilted head tilts the axes (roll)");
		const FaceAxes y = FaceAxesOf(SyntheticFace(300.0f, 200.0f, 80.0f, 0.0f, 0.6f));
		const float ex = std::hypot(y.exx, y.exy), ey = std::hypot(y.eyx, y.eyy);
		std::printf("  turned head: ex %.1f ey %.1f (straight 80)\n", ex, ey);
		Check(ex < 70.0f && ey > 75.0f, "face: a turned head shortens the width only (glasses foreshortened)");
		/* placement: the glasses' canvas centre is between the eyes; the medical mask is lower */
		const FaceMaskPart glasses = FaceMaskParts(FaceMaskKind::Sunglasses)[0];
		const FaceQuad q = FaceMaskQuad(a, glasses, 0.375f);
		const float gx = q.x + (q.ax + q.bx) / 2, gy = q.y + (q.ay + q.by) / 2;
		Check(std::fabs(gx - a.ox) < 1.0f && std::fabs(gy - a.oy) < 1.0f && std::fabs(q.ax - glasses.width * a.exx) < 0.01f,
		      "face: the sunglasses are centred between the eyes, as wide as their canvas in face units");
		const FaceQuad m = FaceMaskQuad(a, FaceMaskParts(FaceMaskKind::Medical)[0], 0.72f);
		Check(m.y + (m.ay + m.by) / 2 > a.oy + 60.0f, "face: the medical mask sits below the eyes (on the mouth)");
	}
	{ /* the field */
		const FaceShape f = SyntheticFace(320.0f, 170.0f, 60.0f);
		FaceField fd;
		BuildFaceField({f}, 640, 360, FaceWarp{}, fd);
		auto at = [&](float x, float y, int c) {
			const int fx = std::clamp((int)(x * fd.w / 640), 0, (int)fd.w - 1), fy = std::clamp((int)(y * fd.h / 360), 0, (int)fd.h - 1);
			return fd.px[((size_t)fy * fd.w + fx) * 4 + c];
		};
		const FacePoint cheek = f.pts[205], eye = f.pts[159];
		std::printf("  field %ux%u: skin at the cheek %.2f, at the eye %.2f, corner %.2f; eyes mask at the eye %.2f\n", fd.w, fd.h, at(cheek.x, cheek.y, 2),
			    at(eye.x, eye.y + 3, 2), at(20, 20, 2), at(eye.x, eye.y + 3, 3));
		Check(fd.w == 160 && fd.h == 90, "face: the field is a quarter of the frame");
		Check(at(cheek.x, cheek.y, 2) > 0.5f, "face: the cheek is skin");
		Check(at(eye.x, eye.y + 3, 2) < 0.3f && at(20, 20, 2) == 0.0f, "face: the eye and the background are not skin");
		Check(at(eye.x, eye.y + 3, 3) > 0.5f, "face: the eye is in the eyes' mask (sharpening)");
		float maxOff = 0.0f;
		for (size_t i = 0; i < fd.px.size(); i += 4)
			maxOff = std::max(maxOff, std::fabs(fd.px[i]) + std::fabs(fd.px[i + 1]));
		Check(maxOff == 0.0f, "face: no warp asked - no offsets");
		BuildFaceField({f}, 640, 360, FaceWarp{0.0f, 1.0f}, fd);
		const FaceAxes a = FaceAxesOf(f);
		const float ex = a.ox - a.exx * 0.5f + 8.0f, ey = a.oy; /* right of the right eye's centre */
		std::printf("  bigger eyes: offset right of the eye %.5f (uv)\n", at(ex, ey, 0));
		Check(at(ex, ey, 0) < 0.0f, "face: bigger eyes - a pixel beside the eye samples nearer the eye's centre");
		BuildFaceField({f}, 640, 360, FaceWarp{1.0f, 0.0f}, fd);
		const FacePoint jaw = f.pts[172];
		std::printf("  slimmer face: offset at the right jaw %.5f (uv)\n", at(jaw.x, jaw.y, 0));
		Check(at(jaw.x, jaw.y, 0) < 0.0f, "face: slimmer face - the jaw samples from outside (the cheek comes in)");
	}
	{ /* One-Euro: still when the value is still, follows a big move */
		OneEuro e;
		float v = 0.0f;
		for (int i = 0; i < 30; i++)
			v = e.Filter(100.0f + ((i % 2) ? 0.6f : -0.6f), i / 30.0, 1.0f / 200.0f);
		Check(std::fabs(v - 100.0f) < 0.45f, "face: smoothing removes a tremble of the points");
		for (int i = 30; i < 45; i++)
			v = e.Filter(160.0f, i / 30.0, 1.0f / 200.0f);
		Check(v > 150.0f, "face: smoothing follows a fast move within half a second (" + std::to_string(v) + ")");
	}
}

void Run()
{
	using namespace myobs;
#ifdef _WIN32
	_putenv_s("MYOBS_AI_CPU", "1"); /* the CI machine: the processor (the same plumbing as the video card) */
#endif
	obs_source_t *src = keytest::MakePic(0); /* a skin-coloured disc on a green screen */
	uint32_t stride = 0;
	std::vector<uint8_t> before = keytest::Read(src, stride);
	const FaceShape face = SyntheticFace((float)kW / 2, (float)kH / 2 - 10.0f, 60.0f);
	const FaceAxes ax = FaceAxesOf(face);
	const int lensX = (int)std::lround(ax.ox - ax.exx * 0.5f), lensY = (int)std::lround(ax.oy);
	const int mouthX = (int)std::lround(ax.ox + ax.eyx * 1.0f), mouthY = (int)std::lround(ax.oy + ax.eyy * 1.0f);
	const int cheekX = (int)std::lround(face.pts[205].x), cheekY = (int)std::lround(face.pts[205].y);

	myobs::SetInputKey(src, keytest::GreenKey());
	FaceFx fx;
	fx.mask = FaceMaskKind::Sunglasses;
	fx.smooth = 0.6f;
	fx.bright = 0.0f;
	fx.even = 0.3f;
	SetInputFace(src, fx);
	Check(HasInputFace(src), "face GPU: the face filter is on the input");
	{
		obs_source_t *ff = nullptr;
		obs_source_enum_filters(
			src,
			[](obs_source_t *, obs_source_t *f, void *p) {
				if (std::strcmp(obs_source_get_id(f), kFaceFilterId) == 0)
					*static_cast<obs_source_t **>(p) = f;
			},
			&ff);
		const int at = ff ? obs_source_filter_get_index(src, ff) : -1;
		Check(at == (int)obs_source_filter_count(src) - 1, "face GPU: the face comes first, then the key (" + std::to_string(at) + ")");
	}
	myobs::RemoveInputKey(src);
	SetInputTestFaces(src, {face});
	bool got = false;
	for (int i = 0; i < 400 && !got; i++) {
		keytest::Read(src, stride);
		got = WaitInputFaces(src, 1, 20);
	}
	Check(got, "face GPU: the synthetic face went through the tracker and came back");
	for (int i = 0; i < 4; i++)
		keytest::Read(src, stride);
	std::vector<uint8_t> px = keytest::Read(src, stride);
	if (!px.empty() && !before.empty()) {
		const keytest::Px lens = keytest::At(px, stride, lensX, lensY), corner = keytest::At(px, stride, 5, 5);
		const keytest::Px lens0 = keytest::At(before, stride, lensX, lensY), corner0 = keytest::At(before, stride, 5, 5);
		std::printf("  sunglasses: lens pixel %d,%d,%d (was %d,%d,%d); corner %d,%d,%d (was %d,%d,%d)\n", lens.r, lens.g, lens.b, lens0.r, lens0.g, lens0.b, corner.r,
			    corner.g, corner.b, corner0.r, corner0.g, corner0.b);
		Check(lens.r < 110 && lens.g < 110 && lens0.r > 180, "face GPU: the sunglasses' lens is drawn over the eye");
		Check(std::abs(corner.r - corner0.r) <= 2 && std::abs(corner.g - corner0.g) <= 2 && std::abs(corner.b - corner0.b) <= 2, "face GPU: away from the face the picture is untouched");
	}
	/* medical mask: light blue over the mouth */
	fx.mask = FaceMaskKind::Medical;
	SetInputFace(src, fx);
	for (int i = 0; i < 3; i++)
		px = keytest::Read(src, stride);
	if (!px.empty()) {
		const keytest::Px m = keytest::At(px, stride, mouthX, mouthY);
		std::printf("  medical mask at the mouth: %d,%d,%d\n", m.r, m.g, m.b);
		Check(m.b > m.r + 20, "face GPU: the medical mask covers the mouth (blue over skin)");
	}
	/* brightening: the face lighter, no mask */
	fx.mask = FaceMaskKind::None;
	fx.bright = 1.0f;
	SetInputFace(src, fx);
	for (int i = 0; i < 3; i++)
		px = keytest::Read(src, stride);
	if (!px.empty() && !before.empty()) {
		const keytest::Px c = keytest::At(px, stride, cheekX, cheekY), c0 = keytest::At(before, stride, cheekX, cheekY);
		const keytest::Px lens = keytest::At(px, stride, lensX, lensY);
		std::printf("  brightening: cheek %d,%d,%d (was %d,%d,%d); no mask - lens pixel %d,%d,%d\n", c.r, c.g, c.b, c0.r, c0.g, c0.b, lens.r, lens.g, lens.b);
		Check(c.g + c.b > c0.g + c0.b + 6, "face GPU: brightening lifts the skin");
		Check(lens.r > 150, "face GPU: no mask - no glasses");
	}
	/* off: the input as it is */
	fx.bypass = true;
	SetInputFace(src, fx);
	px = keytest::Read(src, stride);
	if (!px.empty() && !before.empty()) {
		const keytest::Px c = keytest::At(px, stride, cheekX, cheekY), c0 = keytest::At(before, stride, cheekX, cheekY);
		Check(std::abs(c.g - c0.g) <= 2, "face GPU: off - the input as it is");
	}
	SetInputTestFaces(src, {});
	RemoveInputFace(src);
	Check(!HasInputFace(src), "face GPU: the effect is removed");
	obs_source_release(src);

	/* the real networks on the processor */
	std::string why;
	const bool have = AiAvailable(&why);
#ifdef _WIN32
	Check(have, "face: ONNX Runtime is installed next to the program (bin/64bit/ai)");
	_putenv_s("MYOBS_AI_CPU", "1");
#endif
	if (!have)
		return;
	{
		FaceTracker t;
		std::vector<uint8_t> frame((size_t)1280 * 720 * 4, 0);
		for (size_t i = 0; i < frame.size(); i += 4) { /* a skin-coloured ramp: no face in it */
			frame[i] = (uint8_t)(150 + (i / 4) % 80);
			frame[i + 1] = 120;
			frame[i + 2] = 100;
			frame[i + 3] = 255;
		}
		const uint64_t t0 = os_gettime_ns();
		for (int i = 1; i <= 20; i++) {
			t.Push((uint64_t)i, (uint64_t)i * 33333333ULL, frame.data(), 1280, 720, 1280 * 4, 2, FaceWarp{});
			t.WaitIdle(20000);
		}
		const FaceStatus s = t.Status();
		std::printf("  face networks: ready %d device «%s» %s, %.1f ms a frame (1280x720, no face: detector on two tiles), %d faces, error «%s», %.1f s\n",
			    s.ready, s.device.c_str(), s.model.c_str(), s.ms, s.faces, s.error.c_str(), (os_gettime_ns() - t0) / 1e9);
		Check(s.ready && s.error.empty(), "face: the networks load (" + (s.error.empty() ? std::string("no error") : s.error) + ")");
		Check(s.ms > 0.0 && s.faces == 0, "face: the networks process frames and find no face in a ramp");
		/* a synthetic face pushed as points: the real worker builds its field */
		t.SetTestFaces({SyntheticFace(640.0f, 300.0f, 90.0f)});
		t.Push(100, 100 * 33333333ULL, frame.data(), 1280, 720, 1280 * 4, 2, FaceWarp{0.5f, 0.5f});
		t.WaitIdle(5000);
		FaceResult r;
		Check(t.Take(99, r) && r.faces.size() == 1 && r.field.w == 320, "face: test points give a result with a field");
	}
	{ /* the filter with the networks (no test points): starts, reports */
		obs_source_t *s2 = keytest::MakePic(0);
		FaceFx f2;
		f2.mask = FaceMaskKind::Cat;
		SetInputFace(s2, f2);
		FaceStatus st;
		const uint64_t t0 = os_gettime_ns();
		bool ready = false;
		while (!ready && os_gettime_ns() - t0 < 30000000000ULL) {
			keytest::Read(s2, stride);
			ready = InputFaceStatus(s2, st) && st.ready && st.ms > 0.0;
		}
		std::printf("  face filter with the networks: ready %d device «%s» %.1f ms %d faces error «%s»\n", st.ready, st.device.c_str(), st.ms, st.faces,
			    st.error.c_str());
		Check(ready, "face GPU: the filter's networks run on the input's frames");
		px = keytest::Read(s2, stride);
		Check(!px.empty(), "face GPU: the picture keeps coming with the networks on");
		obs_source_release(s2);
	}
}

} // namespace facetest
