/* A live picture of one source for Qt widgets (the «Слои» canvas, the «Цвет» preview and scopes).
 *
 * After the program frame (obs_add_main_rendered_callback, graphics thread) the source is drawn into a
 * small texture every few frames and copied to the CPU one frame later (no stall waiting for the GPU);
 * the picture comes to the window thread as a QImage (premultiplied RGBA). Works the same on a machine
 * without a visible desktop (CI demo), unlike a native display. */
#pragma once

#include <obs.hpp>
#include "colorgrade.hpp" /* SetZonesViewRender */
#include "gputime.hpp"
#include <graphics/graphics.h>
#include <graphics/vec4.h>

#include <QImage>
#include <QMetaObject>
#include <QPointer>
#include <QWidget>

#include <functional>
#include <mutex>

class SourceGrab : public QObject {
public:
	/* every `every` engine frames (default ~15 fps at 30 fps) */
	SourceGrab(QObject *parent, uint32_t w, uint32_t h, int every = 2) : QObject(parent), w_(w), h_(h), every_(every)
	{
		obs_add_main_rendered_callback(Rendered, this);
	}

	~SourceGrab() override
	{
		obs_remove_main_rendered_callback(Rendered, this);
		obs_enter_graphics();
		if (tr_)
			gs_texrender_destroy(tr_);
		if (stage_)
			gs_stagesurface_destroy(stage_);
		obs_leave_graphics();
	}

	/* UI thread; nullptr = nothing */
	/* the «Цвет» panel's picture: «Show zones» paints here (and only here, never on air) */
	bool zonesView = false;

	void SetSource(obs_source_t *source)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		weak_ = OBSGetWeakRef(source);
		staged_ = false;
	}

	void SetSize(uint32_t w, uint32_t h)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		w_ = std::max(16u, w);
		h_ = std::max(16u, h);
	}

	/* every how many engine frames a picture is taken (a big picture: less often) */
	void SetEvery(int every)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		every_ = std::max(1, every);
	}

	/* UI thread: a new picture */
	std::function<void(const QImage &)> onFrame;

	/* the newest picture (UI thread) */
	const QImage &Last() const { return last_; }

private:
	myobs::gpu::Meter meter_{"grab"}; /* «Аналитика»: live pictures of windows (Layers, Colour, Key…) */
	static void Rendered(void *param) { static_cast<SourceGrab *>(param)->Render(); }

	void Render()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (++frame_ % (uint32_t)every_)
			return;
		obs_video_info ovi = {};
		if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height)
			return;
		/* last time's copy is ready now */
		if (staged_ && stage_) {
			uint8_t *data = nullptr;
			uint32_t linesize = 0;
			if (gs_stagesurface_map(stage_, &data, &linesize)) {
				QImage img(data, (int)gs_stagesurface_get_width(stage_), (int)gs_stagesurface_get_height(stage_), (int)linesize,
					   QImage::Format_RGBA8888_Premultiplied);
				QImage copy = img.copy();
				gs_stagesurface_unmap(stage_);
				QPointer<SourceGrab> self(this);
				QMetaObject::invokeMethod(
					this,
					[self, copy]() {
						if (!self)
							return;
						self->last_ = copy;
						if (self->onFrame)
							self->onFrame(copy);
					},
					Qt::QueuedConnection);
			}
			staged_ = false;
		}
		OBSSource source = OBSGetStrongRef(weak_);
		if (!source)
			return;
		if (!tr_)
			tr_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		if (stage_ && (gs_stagesurface_get_width(stage_) != w_ || gs_stagesurface_get_height(stage_) != h_)) {
			gs_stagesurface_destroy(stage_);
			stage_ = nullptr;
		}
		if (!stage_)
			stage_ = gs_stagesurface_create(w_, h_, GS_RGBA);
		gs_texrender_reset(tr_);
		if (stage_ && gs_texrender_begin(tr_, w_, h_)) {
			vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			/* a source of its own size (a single input) or the canvas (a scene) */
			const uint32_t sw = obs_source_get_width(source), sh = obs_source_get_height(source);
			gs_ortho(0.0f, (float)(sw ? sw : ovi.base_width), 0.0f, (float)(sh ? sh : ovi.base_height), -100.0f, 100.0f);
			gs_blend_state_push();
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			myobs::SetZonesViewRender(zonesView);
			meter_.Begin();
			obs_source_video_render(source);
			meter_.End();
			myobs::SetZonesViewRender(false);
			gs_blend_state_pop();
			gs_texrender_end(tr_);
			gs_stage_texture(stage_, gs_texrender_get_texture(tr_));
			staged_ = true;
		}
	}

	std::mutex mutex_;
	OBSWeakSource weak_;
	uint32_t w_, h_;
	int every_;
	uint32_t frame_ = 0;
	bool staged_ = false;
	gs_texrender_t *tr_ = nullptr;
	gs_stagesurf_t *stage_ = nullptr;
	QImage last_;
};
