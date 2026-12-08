#include "program.hpp"
#include "colorgrade.hpp"
#include "stinger.hpp"

#include <graphics/graphics.h>
#include <graphics/vec4.h>
#include <graphics/math-defs.h>

#include <algorithm>
#include <cmath>

namespace myobs {
namespace {

const char *kFadeEffect = R"(
uniform float4x4 ViewProj;
uniform texture2d tex_a;
uniform texture2d tex_b;
uniform float fade_val;
uniform float4 uv_rect;

sampler_state textureSampler {
	Filter    = Linear;
	AddressU  = Clamp;
	AddressV  = Clamp;
};

struct VertData {
	float4 pos : POSITION;
	float2 uv  : TEXCOORD0;
};

VertData VSDefault(VertData v_in)
{
	VertData vert_out;
	vert_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);
	vert_out.uv  = v_in.uv;
	return vert_out;
}

float4 PSFade(VertData v_in) : TARGET
{
	float4 a = tex_a.Sample(textureSampler, v_in.uv);
	float4 b = tex_b.Sample(textureSampler, v_in.uv);
	return lerp(a, b, fade_val);
}

/* Merge: one element - a part (uv_rect) of an input's content texture on a quad, with an opacity */
float4 PSElement(VertData v_in) : TARGET
{
	float2 uv = lerp(uv_rect.xy, uv_rect.zw, v_in.uv);
	return tex_a.Sample(textureSampler, uv) * fade_val;
}

float4 PSOpacity(VertData v_in) : TARGET
{
	return tex_a.Sample(textureSampler, v_in.uv) * fade_val;
}

technique Fade
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSFade(v_in);
	}
}

technique Element
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSElement(v_in);
	}
}

technique Opacity
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSOpacity(v_in);
	}
}
)";

uint32_t BaseWidth(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_width : 0;
}

uint32_t BaseHeight(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_height : 0;
}

void Register()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	{ /* the program without overlays */
		obs_source_info info = {};
		info.id = "myobs_program_clean";
		info.type = OBS_SOURCE_TYPE_INPUT;
		info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
		info.get_name = [](void *) { return "MyOBS program (no overlays)"; };
		info.create = [](obs_data_t *settings, obs_source_t *) -> void * {
			return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "mix"));
		};
		info.destroy = [](void *) {};
		info.get_width = BaseWidth;
		info.get_height = BaseHeight;
		info.video_render = [](void *data, gs_effect_t *) {
			if (data)
				static_cast<ProgramMix *>(data)->RenderBase();
		};
		obs_register_source(&info);
	}
	obs_source_info info = {};
	info.id = "myobs_program";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS program"; };
	info.create = [](obs_data_t *settings, obs_source_t *) -> void * {
		return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "mix"));
	};
	info.destroy = [](void *) {};
	info.get_width = BaseWidth;
	info.get_height = BaseHeight;
	info.video_render = [](void *data, gs_effect_t *) {
		if (data)
			static_cast<ProgramMix *>(data)->Render();
	};
	obs_register_source(&info);
}

bool RenderInto(gs_texrender_t *tr, obs_source_t *scene, uint32_t w, uint32_t h)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, w, h))
		return false;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_video_render(scene);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	return true;
}

} // namespace

/* ---- MERGE: plan and geometry (CPU) ---- */

const char *MergeEasingName(MergeEasing e)
{
	switch (e) {
	case MergeEasing::Linear:
		return "linear";
	case MergeEasing::EaseOut:
		return "out";
	case MergeEasing::Overshoot:
		return "overshoot";
	default:
		return "inout";
	}
}

const char *MergeUnmatchedName(MergeUnmatched u)
{
	return u == MergeUnmatched::Cut ? "cut" : u == MergeUnmatched::After ? "after" : "fade";
}

bool MergeEasingFromName(const std::string &n, MergeEasing &out)
{
	for (MergeEasing e : {MergeEasing::Linear, MergeEasing::EaseInOut, MergeEasing::EaseOut, MergeEasing::Overshoot})
		if (n == MergeEasingName(e)) {
			out = e;
			return true;
		}
	return false;
}

bool MergeUnmatchedFromName(const std::string &n, MergeUnmatched &out)
{
	for (MergeUnmatched u : {MergeUnmatched::Fade, MergeUnmatched::Cut, MergeUnmatched::After})
		if (n == MergeUnmatchedName(u)) {
			out = u;
			return true;
		}
	return false;
}

float MergeEase(MergeEasing e, float t)
{
	t = std::clamp(t, 0.0f, 1.0f);
	switch (e) {
	case MergeEasing::Linear:
		return t;
	case MergeEasing::EaseOut: { /* cubic: fast start, soft landing */
		const float u = 1.0f - t;
		return 1.0f - u * u * u;
	}
	case MergeEasing::Overshoot: { /* «back» ease-out: goes ~10 % past the target and settles */
		const float c1 = 1.70158f, c3 = c1 + 1.0f, u = t - 1.0f;
		return 1.0f + c3 * u * u * u + c1 * u * u;
	}
	default: /* cubic ease-in-out */
		return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
	}
}

float MergeElement::Area() const
{
	const float cw = std::max(0.0f, w - cropL - cropR), ch = std::max(0.0f, h - cropT - cropB);
	return std::fabs(sx * cw) * std::fabs(sy * ch);
}

MergePlan BuildMergePlan(const std::vector<MergeElement> &a, const std::vector<MergeElement> &b, const MergeOptions &o)
{
	MergePlan plan;
	/* matching: the same input; the n-th occurrence in A with the n-th in B */
	std::vector<int> pairOfA(a.size(), -1), pairOfB(b.size(), -1);
	for (size_t i = 0; i < a.size(); i++)
		for (size_t j = 0; j < b.size(); j++)
			if (pairOfB[j] < 0 && a[i].source && a[i].source == b[j].source) {
				pairOfA[i] = (int)j;
				pairOfB[j] = (int)i;
				plan.anyMatch = true;
				break;
			}
	/* the matched ones in Program's (or Preview's) order */
	std::vector<MergeItem> matched;
	if (!o.reorderFirst) {
		for (size_t i = 0; i < a.size(); i++)
			if (pairOfA[i] >= 0)
				matched.push_back({(int)i, pairOfA[i]});
	} else {
		for (size_t j = 0; j < b.size(); j++)
			if (pairOfB[j] >= 0)
				matched.push_back({pairOfB[j], (int)j});
	}
	/* elements of one picture only: above the matched one below them in their own picture (-1 = bottom) */
	auto anchorA = [&](size_t i) {
		for (int k = (int)i - 1; k >= 0; k--)
			if (pairOfA[k] >= 0)
				return k;
		return -1;
	};
	auto anchorB = [&](size_t j) {
		for (int k = (int)j - 1; k >= 0; k--)
			if (pairOfB[k] >= 0)
				return pairOfB[k]; /* as an index of A */
		return -1;
	};
	auto gap = [&](int anchor) {
		for (size_t i = 0; i < a.size(); i++)
			if (pairOfA[i] < 0 && anchorA(i) == anchor)
				plan.items.push_back({(int)i, -1});
		for (size_t j = 0; j < b.size(); j++)
			if (pairOfB[j] < 0 && anchorB(j) == anchor)
				plan.items.push_back({-1, (int)j});
	};
	gap(-1);
	for (const MergeItem &m : matched) {
		plan.items.push_back(m);
		gap(m.a);
	}
	/* a matched element that grows goes above every leaving element (keeps its place among the rest) */
	int lastLeaving = -1;
	for (size_t k = 0; k < plan.items.size(); k++)
		if (plan.items[k].b < 0)
			lastLeaving = (int)k;
	std::vector<MergeItem> lifted, rest;
	for (size_t k = 0; k < plan.items.size(); k++) {
		const MergeItem &it = plan.items[k];
		const bool grows = it.a >= 0 && it.b >= 0 && b[it.b].Area() > a[it.a].Area() * 1.001f;
		if (grows && (int)k < lastLeaving)
			lifted.push_back(it);
		else
			rest.push_back(it);
	}
	if (!lifted.empty()) {
		int at = 0; /* right after the last leaving element in `rest` */
		for (size_t k = 0; k < rest.size(); k++)
			if (rest[k].b < 0)
				at = (int)k + 1;
		rest.insert(rest.begin() + at, lifted.begin(), lifted.end());
		plan.items = std::move(rest);
	}
	return plan;
}

MergeElement MergeItemAt(const MergePlan &plan, size_t i, const std::vector<MergeElement> &a, const std::vector<MergeElement> &b,
			 const MergeOptions &o, float t)
{
	const MergeItem &it = plan.items[i];
	t = std::clamp(t, 0.0f, 1.0f);
	constexpr float kMovePart = 0.6f; /* «dissolve after move»: the move, then the dissolve */
	if (it.a >= 0 && it.b >= 0) {
		const float m = o.unmatched == MergeUnmatched::After ? std::min(1.0f, t / kMovePart) : t;
		const float e = MergeEase(o.easing, m);
		const MergeElement &x = a[it.a], &y = b[it.b];
		auto mix = [e](float p, float q) { return p + (q - p) * e; };
		MergeElement r = x;
		r.cx = mix(x.cx, y.cx);
		r.cy = mix(x.cy, y.cy);
		r.sx = mix(x.sx, y.sx);
		r.sy = mix(x.sy, y.sy);
		r.rot = mix(x.rot, y.rot);
		r.cropL = std::max(0.0f, mix(x.cropL, y.cropL));
		r.cropT = std::max(0.0f, mix(x.cropT, y.cropT));
		r.cropR = std::max(0.0f, mix(x.cropR, y.cropR));
		r.cropB = std::max(0.0f, mix(x.cropB, y.cropB));
		r.opacity = std::clamp(mix(x.opacity, y.opacity), 0.0f, 1.0f);
		return r;
	}
	float in; /* how far the arriving elements are in (the leaving ones: 1 - in) */
	switch (o.unmatched) {
	case MergeUnmatched::Cut:
		in = 1.0f;
		break;
	case MergeUnmatched::After:
		in = std::clamp((t - kMovePart) / (1.0f - kMovePart), 0.0f, 1.0f);
		break;
	default:
		in = t;
	}
	MergeElement r = it.a >= 0 ? a[it.a] : b[it.b];
	r.opacity *= it.a >= 0 ? 1.0f - in : in;
	return r;
}

ProgramMix::ProgramMix()
{
	Register();
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "mix", (long long)(uintptr_t)this);
	self_ = obs_source_create_private("myobs_program", "MyOBS program", s);
	clean_ = obs_source_create_private("myobs_program_clean", "MyOBS program (no overlays)", s);
	obs_data_release(s);
	if (self_)
		obs_set_output_source(0, self_);
}

ProgramMix::~ProgramMix()
{
	if (self_)
		obs_set_output_source(0, nullptr); /* the video thread no longer renders it after this */
	obs_enter_graphics();
	if (texA_)
		gs_texrender_destroy(texA_);
	if (texB_)
		gs_texrender_destroy(texB_);
	if (texO_)
		gs_texrender_destroy(texO_);
	if (stingerTex_)
		gs_texture_destroy(stingerTex_);
	if (effect_)
		gs_effect_destroy(effect_);
	for (Content &c : content_)
		DestroyContent(c);
	content_.clear();
	obs_leave_graphics();
	ClearMerge();
	Deactivate(a_);
	Deactivate(b_);
	obs_source_release(a_);
	obs_source_release(b_);
	for (Overlay &o : ov_) {
		Deactivate(o.scene);
		obs_source_release(o.scene);
		o.scene = nullptr;
	}
	obs_source_release(clean_);
	obs_source_release(self_);
}

void ProgramMix::Activate(obs_source_t *scene)
{
	if (scene && self_)
		obs_source_add_active_child(self_, scene);
}

void ProgramMix::Deactivate(obs_source_t *scene)
{
	if (scene && self_)
		obs_source_remove_active_child(self_, scene);
}

void ProgramMix::SetA(obs_source_t *scene)
{
	if (scene == a_)
		return;
	obs_source_t *old = a_;
	a_ = obs_source_get_ref(scene);
	Activate(a_); /* new one first: an input in both keeps running */
	Deactivate(old);
	obs_source_release(old);
}

void ProgramMix::Cut(obs_source_t *scene)
{
	ClearMerge();
	if (b_) { /* cut during a fade (not used by the switcher, which queues it) */
		Deactivate(b_);
		obs_source_release(b_);
		b_ = nullptr;
	}
	SetA(scene);
}

void ProgramMix::StartFade(obs_source_t *scene, uint32_t frames, MixTransition kind)
{
	ClearMerge();
	kind_ = kind;
	if (!a_ || scene == a_ || frames == 0) {
		Cut(scene);
		return;
	}
	if (b_) {
		Deactivate(b_);
		obs_source_release(b_);
	}
	b_ = obs_source_get_ref(scene);
	Activate(b_);
	t_ = 0.0f;
	step_ = 1.0f / (float)frames;
}

bool ProgramMix::Advance(uint32_t steps)
{
	if (!b_)
		return false;
	t_ += step_ * (float)std::max<uint32_t>(1, steps);
	if (t_ < 1.0f - 1e-4f)
		return false;
	/* fade done: B becomes A (B is already active; drop the old A) */
	ClearMerge();
	obs_source_t *old = a_;
	a_ = b_;
	b_ = nullptr;
	Deactivate(old);
	obs_source_release(old);
	t_ = 0.0f;
	return true;
}

void ProgramMix::StartManual(obs_source_t *scene, MixTransition kind)
{
	ClearMerge();
	kind_ = kind;
	if (!a_ || scene == a_)
		return;
	if (b_) {
		Deactivate(b_);
		obs_source_release(b_);
	}
	b_ = obs_source_get_ref(scene);
	Activate(b_);
	t_ = 0.0f;
	step_ = 0.0f;
}

void ProgramMix::SetLevel(float t)
{
	if (b_)
		t_ = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
}

void ProgramMix::FinishFade()
{
	if (!b_)
		return;
	ClearMerge();
	obs_source_t *old = a_;
	a_ = b_;
	b_ = nullptr;
	if (old) {
		Deactivate(old);
		obs_source_release(old);
	}
	t_ = 0.0f;
	step_ = 0.0f;
}

void ProgramMix::CancelFade()
{
	if (!b_)
		return;
	ClearMerge();
	Deactivate(b_);
	obs_source_release(b_);
	b_ = nullptr;
	t_ = 0.0f;
	step_ = 0.0f;
}

void ProgramMix::SetRemaining(uint32_t frames)
{
	if (b_)
		step_ = frames ? (1.0f - t_) / (float)frames : 1.0f;
}

/* ---- merge ---- */

void ProgramMix::SetMergeElements(std::vector<MergeElement> a, std::vector<MergeElement> b, const MergeOptions &o)
{
	ClearMerge();
	if (!b_ || kind_ != MixTransition::Merge)
		return;
	ma_ = std::move(a);
	mb_ = std::move(b);
	for (std::vector<MergeElement> *list : {&ma_, &mb_})
		for (MergeElement &e : *list) {
			e.source = obs_source_get_ref(e.source);
			for (obs_source_t *&g : e.grades)
				g = obs_source_get_ref(g);
		}
	mopt_ = o;
	plan_ = BuildMergePlan(ma_, mb_, mopt_);
}

void ProgramMix::ClearMerge()
{
	for (std::vector<MergeElement> *list : {&ma_, &mb_})
		for (MergeElement &e : *list) {
			obs_source_release(e.source);
			for (obs_source_t *g : e.grades)
				obs_source_release(g);
		}
	ma_.clear();
	mb_.clear();
	plan_ = MergePlan();
}

void ProgramMix::DestroyContent(Content &c)
{
	if (c.tr)
		gs_texrender_destroy(c.tr);
	for (gs_texrender_t *&g : c.graded)
		if (g) {
			gs_texrender_destroy(g);
			g = nullptr;
		}
	c.tr = nullptr;
	c.out = nullptr;
}

/* the merge frame at t_: every input of the plan drawn once into a canvas texture as in its own scene
 * (its fit) - once per look: an input inside a graded layer also through that layer's grade (16-bit float
 * passes, innermost layer first) - then every element as a part of that texture on a moved / scaled /
 * turned quad. A matched element whose look differs in A and B (a layer grade on one side) dissolves from
 * A's look to B's while it moves. */
bool ProgramMix::RenderMerge(uint32_t w, uint32_t h)
{
	if (!plan_.anyMatch)
		return false;
	struct Look {
		obs_source_t *source;
		std::vector<obs_source_t *> grades;
		bool operator==(const Look &o) const { return source == o.source && grades == o.grades; }
	};
	/* the grades that change the picture now (a bypassed / reset layer grade: the plain input, shared) */
	auto lookOf = [](const MergeElement &e) {
		Look l{e.source, {}};
		for (obs_source_t *g : e.grades)
			if (GradeActive(g))
				l.grades.push_back(g);
		return l;
	};
	/* content textures: one per look in the plan; drop those no longer used */
	std::vector<Look> used;
	auto use = [&](const MergeElement &e) {
		const Look l = lookOf(e);
		if (l.source && std::find(used.begin(), used.end(), l) == used.end())
			used.push_back(l);
	};
	for (const MergeElement &e : ma_)
		use(e);
	for (const MergeElement &e : mb_)
		use(e);
	for (size_t k = 0; k < content_.size();)
		if (std::find(used.begin(), used.end(), Look{content_[k].source, content_[k].grades}) == used.end()) {
			DestroyContent(content_[k]);
			content_.erase(content_.begin() + (long)k);
		} else {
			k++;
		}
	for (const Look &l : used) {
		obs_source_t *src = l.source;
		auto it = std::find_if(content_.begin(), content_.end(), [&l](const Content &c) { return c.source == l.source && c.grades == l.grades; });
		if (it == content_.end()) {
			Content c;
			c.source = src;
			c.tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
			c.grades = l.grades;
			content_.push_back(c);
			it = content_.end() - 1;
		}
		it->out = nullptr;
		int fit = 0;
		for (const MergeElement &e : ma_)
			if (e.source == src)
				fit = e.fit;
		for (const MergeElement &e : mb_)
			if (e.source == src)
				fit = e.fit;
		if (!it->tr)
			continue;
		gs_texrender_reset(it->tr);
		if (!gs_texrender_begin(it->tr, w, h))
			continue;
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		const float sw = (float)obs_source_get_width(src), sh = (float)obs_source_get_height(src);
		if (sw > 0.0f && sh > 0.0f) {
			/* the input in its frame like Switcher's ApplyFitTo: fit (inner), fill (outer, cropped by the
			 * frame), stretch */
			float kx = (float)w / sw, ky = (float)h / sh;
			if (fit == 0)
				kx = ky = std::min(kx, ky);
			else if (fit == 1)
				kx = ky = std::max(kx, ky);
			gs_blend_state_push();
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			gs_matrix_push();
			gs_matrix_translate3f(((float)w - sw * kx) * 0.5f, ((float)h - sh * ky) * 0.5f, 0.0f);
			gs_matrix_scale3f(kx, ky, 1.0f);
			obs_source_video_render(src);
			gs_matrix_pop();
			gs_blend_state_pop();
		}
		gs_texrender_end(it->tr);
		it->out = gs_texrender_get_texture(it->tr);
		/* the layer grades, one pass each (the texture read as linear light, the result 16-bit float) */
		int pass = 0;
		for (obs_source_t *g : it->grades) {
			if (!it->out)
				break;
			gs_texrender_t *&dst = it->graded[pass & 1];
			if (!dst)
				dst = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
			if (!dst)
				break;
			gs_texrender_reset(dst);
			if (!gs_texrender_begin_with_color_space(dst, w, h, GS_CS_SRGB_16F))
				break;
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
			const bool drawn = DrawGraded(g, it->out, w, h);
			gs_blend_state_pop();
			gs_texrender_end(dst);
			if (drawn) {
				it->out = gs_texrender_get_texture(dst);
				pass++;
			}
		}
	}
	auto texOf = [&](const MergeElement &e) -> gs_texture_t * {
		const Look l = lookOf(e);
		auto found = std::find_if(content_.begin(), content_.end(), [&l](const Content &c) { return c.source == l.source && c.grades == l.grades; });
		return found == content_.end() ? nullptr : found->out;
	};
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_eparam_t *pTex = gs_effect_get_param_by_name(effect_, "tex_a");
	gs_eparam_t *pAlpha = gs_effect_get_param_by_name(effect_, "fade_val");
	gs_eparam_t *pRect = gs_effect_get_param_by_name(effect_, "uv_rect");
	for (size_t i = 0; i < plan_.items.size(); i++) {
		const MergeElement e = MergeItemAt(plan_, i, ma_, mb_, mopt_, t_);
		if (e.opacity <= 0.002f || e.w <= 0.0f || e.h <= 0.0f)
			continue;
		const MergeItem &item = plan_.items[i];
		/* the look of A, and of B where a matched element changes its look (dissolved in over A's) */
		gs_texture_t *texA = texOf(e), *texB = nullptr;
		if (item.a >= 0 && item.b >= 0) {
			gs_texture_t *b = texOf(mb_[(size_t)item.b]);
			if (b != texA)
				texB = b;
		}
		const float cw = e.w - e.cropL - e.cropR, ch = e.h - e.cropT - e.cropB;
		if (cw <= 0.5f || ch <= 0.5f)
			continue;
		/* a mirrored element (negative scale): the texture read the other way round */
		float u0 = e.cropL / e.w, u1 = (e.w - e.cropR) / e.w, v0 = e.cropT / e.h, v1 = (e.h - e.cropB) / e.h;
		if (e.sx < 0.0f)
			std::swap(u0, u1);
		if (e.sy < 0.0f)
			std::swap(v0, v1);
		vec4 rect;
		vec4_set(&rect, u0, v0, u1, v1);
		const float tb = std::clamp(t_, 0.0f, 1.0f);
		for (int k = 0; k < 2; k++) {
			gs_texture_t *tex = k == 0 ? texA : texB;
			const float alpha = k == 0 ? e.opacity : e.opacity * tb;
			if (!tex || alpha <= 0.002f)
				continue;
			gs_effect_set_texture_srgb(pTex, tex);
			gs_effect_set_float(pAlpha, alpha);
			gs_effect_set_vec4(pRect, &rect);
			gs_matrix_push();
			gs_matrix_translate3f(e.cx, e.cy, 0.0f);
			gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, RAD(e.rot));
			gs_matrix_scale3f(std::fabs(e.sx) * cw, std::fabs(e.sy) * ch, 1.0f);
			gs_matrix_translate3f(-0.5f, -0.5f, 0.0f);
			while (gs_effect_loop(effect_, "Element"))
				gs_draw_sprite(tex, 0, 1, 1);
			gs_matrix_pop();
		}
	}
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
	return true;
}

/* ---- stinger ---- */

void ProgramMix::SetStinger(std::shared_ptr<const StingerClip> clip, int index)
{
	stinger_ = std::move(clip);
	stingerIndex_ = stinger_ ? std::clamp(index, 0, (int)stinger_->frames.size() - 1) : -1;
}

void ProgramMix::ClearStinger()
{
	stinger_.reset();
	stingerIndex_ = -1;
	texClip_ = nullptr; /* a later clip may get the same address: upload again */
	texIndex_ = -1;
}

/* the stinger frame of this tick over the picture: one upload per new frame, premultiplied alpha,
 * values as they are (no sRGB conversion: the frame's own colours), fitted to the canvas */
void ProgramMix::RenderStinger(uint32_t w, uint32_t h)
{
	if (!stinger_ || stingerIndex_ < 0 || !EnsureGraphics())
		return;
	const StingerClip &c = *stinger_;
	if (!stingerTex_ || texClip_ != &c || gs_texture_get_width(stingerTex_) != c.width ||
	    gs_texture_get_height(stingerTex_) != c.height) {
		if (stingerTex_)
			gs_texture_destroy(stingerTex_);
		stingerTex_ = gs_texture_create(c.width, c.height, GS_RGBA, 1, nullptr, GS_DYNAMIC);
		texClip_ = &c;
		texIndex_ = -1;
	}
	if (!stingerTex_)
		return;
	if (texIndex_ != stingerIndex_) {
		gs_texture_set_image(stingerTex_, c.frames[(size_t)stingerIndex_].data(), c.width * 4, false);
		texIndex_ = stingerIndex_;
	}
	const double scale = std::min((double)w / c.width, (double)h / c.height);
	const float dw = (float)(c.width * scale), dh = (float)(c.height * scale);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_effect_set_texture(gs_effect_get_param_by_name(effect_, "tex_a"), stingerTex_);
	gs_effect_set_float(gs_effect_get_param_by_name(effect_, "fade_val"), 1.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	gs_matrix_translate3f(((float)w - dw) * 0.5f, ((float)h - dh) * 0.5f, 0.0f);
	while (gs_effect_loop(effect_, "Opacity"))
		gs_draw_sprite(stingerTex_, 0, (uint32_t)std::lround(dw), (uint32_t)std::lround(dh));
	gs_matrix_pop();
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

/* ---- overlays ---- */

void ProgramMix::OverlayIn(int ch, obs_source_t *scene, OverlayTransition tr, uint32_t frames)
{
	if (ch < 0 || ch >= kOverlayChannels || !scene)
		return;
	Overlay &o = ov_[ch];
	if (scene != o.scene) {
		obs_source_t *old = o.scene;
		o.scene = obs_source_get_ref(scene);
		Activate(o.scene); /* new one first: an input in both keeps running */
		Deactivate(old);
		obs_source_release(old);
	}
	o.tr = tr;
	if (tr == OverlayTransition::Cut || frames <= 1) {
		o.t = 1.0f;
		o.dir = 0;
		return;
	}
	o.step = 1.0f / (float)frames;
	o.dir = 1;
	/* this frame already shows the first step: the overlay starts on the frame it was asked for */
	o.t = std::min(1.0f, o.t + o.step);
	if (o.t >= 1.0f - 1e-4f) {
		o.t = 1.0f;
		o.dir = 0;
	}
}

void ProgramMix::OverlayOut(int ch, OverlayTransition tr, uint32_t frames)
{
	if (ch < 0 || ch >= kOverlayChannels)
		return;
	Overlay &o = ov_[ch];
	if (!o.scene)
		return;
	o.tr = tr;
	if (tr == OverlayTransition::Cut || frames <= 1)
		o.t = 0.0f;
	else {
		o.step = 1.0f / (float)frames;
		o.t = std::max(0.0f, o.t - o.step);
	}
	o.dir = -1;
	if (o.t <= 1e-4f) { /* gone on this frame */
		Deactivate(o.scene);
		obs_source_release(o.scene);
		o.scene = nullptr;
		o.t = 0.0f;
		o.dir = 0;
	}
}

uint32_t ProgramMix::AdvanceOverlays(uint32_t steps)
{
	uint32_t gone = 0;
	for (int ch = 0; ch < kOverlayChannels; ch++) {
		Overlay &o = ov_[ch];
		if (!o.scene || o.dir == 0)
			continue;
		o.t += o.step * (float)o.dir * (float)std::max<uint32_t>(1, steps);
		if (o.dir > 0 && o.t >= 1.0f - 1e-4f) {
			o.t = 1.0f;
			o.dir = 0;
		} else if (o.dir < 0 && o.t <= 1e-4f) {
			Deactivate(o.scene);
			obs_source_release(o.scene);
			o.scene = nullptr;
			o.t = 0.0f;
			o.dir = 0;
			gone |= 1u << ch;
		}
	}
	return gone;
}

bool ProgramMix::OverlayDrawn(int ch) const
{
	return ch >= 0 && ch < kOverlayChannels && ov_[ch].scene && ov_[ch].t > 0.0f;
}

float ProgramMix::OverlayLevel(int ch) const
{
	return ch >= 0 && ch < kOverlayChannels && ov_[ch].scene ? ov_[ch].t : 0.0f;
}

obs_source_t *ProgramMix::OverlayScene(int ch) const
{
	return ch >= 0 && ch < kOverlayChannels ? ov_[ch].scene : nullptr;
}

/* ---- drawing ---- */

bool ProgramMix::EnsureGraphics()
{
	if (!texA_)
		texA_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!texB_)
		texB_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!texO_)
		texO_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!effect_) {
		char *err = nullptr;
		effect_ = gs_effect_create(kFadeEffect, "myobs_fade.effect", &err);
		if (err) {
			blog(LOG_ERROR, "[MyOBS] fade effect: %s", err);
			bfree(err);
		}
	}
	return texA_ && texB_ && texO_ && effect_;
}

void ProgramMix::Render()
{
	RenderBase();
	bool any = false;
	for (const Overlay &o : ov_)
		any = any || (o.scene && o.t > 0.0f);
	if (!any)
		return;
	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi))
		RenderOverlays(ovi.base_width, ovi.base_height);
}

void ProgramMix::RenderOverlays(uint32_t w, uint32_t h)
{
	for (const Overlay &o : ov_) {
		if (!o.scene || o.t <= 0.0f)
			continue;
		if (o.t >= 1.0f || o.tr == OverlayTransition::Cut) {
			obs_source_video_render(o.scene);
			continue;
		}
		if (!EnsureGraphics() || !RenderInto(texO_, o.scene, w, h))
			continue;
		gs_texture_t *tex = gs_texrender_get_texture(texO_);
		if (!tex)
			continue;
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect_, "tex_a"), tex);
		const bool fade = o.tr == OverlayTransition::Fade;
		gs_effect_set_float(gs_effect_get_param_by_name(effect_, "fade_val"), fade ? o.t : 1.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		gs_matrix_push();
		if (!fade) /* slide: comes in from the left edge, goes out the same way */
			gs_matrix_translate3f(-(1.0f - o.t) * (float)w, 0.0f, 0.0f);
		while (gs_effect_loop(effect_, "Opacity"))
			gs_draw_sprite(tex, 0, w, h);
		gs_matrix_pop();
		gs_blend_state_pop();
		gs_enable_framebuffer_srgb(previous);
	}
}

void ProgramMix::RenderBase()
{
	obs_video_info ovi = {};
	if (!b_) {
		if (a_)
			obs_source_video_render(a_);
		if (stinger_ && obs_get_video_info(&ovi))
			RenderStinger(ovi.base_width, ovi.base_height);
		return;
	}
	if (!obs_get_video_info(&ovi))
		return;
	const uint32_t w = ovi.base_width, h = ovi.base_height;
	if (!EnsureGraphics()) {
		obs_source_video_render(t_ < 0.5f ? (a_ ? a_ : b_) : b_);
		return;
	}
	if (kind_ == MixTransition::Merge && RenderMerge(w, h))
		return;
	if (a_)
		RenderInto(texA_, a_, w, h);
	RenderInto(texB_, b_, w, h);
	gs_texture_t *ta = a_ ? gs_texrender_get_texture(texA_) : nullptr;
	gs_texture_t *tb = gs_texrender_get_texture(texB_);
	if (!tb)
		return;
	if (!ta)
		ta = tb;
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect_, "tex_a"), ta);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect_, "tex_b"), tb);
	gs_effect_set_float(gs_effect_get_param_by_name(effect_, "fade_val"), t_);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(effect_, "Fade")) /* also a MERGE without anything in common (like vMix) */
		gs_draw_sprite(ta, 0, w, h);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

} // namespace myobs
