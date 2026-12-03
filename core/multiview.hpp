// MyOBS multiview: one picture with Preview and Program big on top and every input as a tile below,
// with names and tally borders (red = on air, orange = in Preview). It is a private source
// («myobs_multiview») that a screen output or a window shows like any other source.
//
// Priority of the program («Приоритет эфира»): the multiview is composed on the engine graphics
// thread only when something shows it (a display draws the source) and after the program frame of
// that tick has been rendered (displays are drawn after the outputs). It is composed at most once
// per engine frame; above 30 fps every second frame, and when the engine's render time goes over
// 70% of the frame budget only every fourth frame - the last composed picture is shown meanwhile.
// Input tiles can come from ready thumbnails (SetTileDrawer) so the inputs are not drawn twice.
//
// Names are pictures made by the UI (SetLabel, premultiplied BGRA): the engine needs no fonts.
// Layout: the canvas has the project format (16:9 or 9:16); Preview left and Program right fill the
// top half, the tiles (also of the project format) fill the bottom half, as many columns as needed.
// Inputs without a picture (microphones) get no tile.
#pragma once

#include <obs.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace myobs {

class Switcher;

class Multiview {
public:
	static constexpr int kProgram = -1;
	static constexpr int kPreview = -2;

	struct Rect {
		int x = 0, y = 0, w = 0, h = 0;
	};
	struct Layout {
		uint32_t width = 0, height = 0;
		Rect preview, program;
		std::vector<Rect> tiles; // one per input with a picture, in input order
	};
	/* canvas w x h, n inputs */
	static Layout MakeLayout(uint32_t w, uint32_t h, int n);
	/* the canvas for the project format: the base size, the long side at most 1920 */
	static void CanvasSize(uint32_t baseW, uint32_t baseH, uint32_t &w, uint32_t &h);

	/* ---- interaction (the «Мультивью» window, a multiview screen with a mouse) ----
	 * A slot under a point: kPreview, kProgram, an input index (>= 0), kScreenSlot - k (screen tile k)
	 * or kNone (between cells, outside the picture). */
	static constexpr int kNone = -1000;
	/* a point of the canvas (x, y in canvas pixels) -> slot; shown: the input of each input tile, extras: screen tiles after them */
	static int HitTest(const Layout &l, const std::vector<int> &shown, int extras, double x, double y);
	/* a point of a view that shows the multiview letterboxed at the base format (SourceDisplay): lx, ly in Qt's
	 * logical units, rx, ry physical pixels per logical one, the view cx x cy physical pixels -> canvas point.
	 * False in the bands around the picture. */
	static bool ViewToCanvas(double lx, double ly, double rx, double ry, uint32_t cx, uint32_t cy, uint32_t baseW, uint32_t baseH,
				 double &x, double &y);
	/* the command a click on a slot runs: left = «program N» (to air with the default transition), right =
	 * «preview N»; empty for Preview / Program / screen tiles / nothing */
	static std::string ClickCommand(int slot, bool right);
	/* the inputs that have a tile now, in tile order (inputs with a picture) */
	std::vector<int> ShownInputs() const;
	/* the slot under a view point with the inputs of now (see ViewToCanvas) */
	int SlotAt(double lx, double ly, double rx, double ry, uint32_t cx, uint32_t cy) const;
	/* the tile under the mouse gets a light frame (an input index; kNone = none) */
	void SetHover(int slot) { hover_ = slot; }
	int Hover() const { return hover_.load(); }

	explicit Multiview(Switcher *sw);
	~Multiview();
	Multiview(const Multiview &) = delete;
	Multiview &operator=(const Multiview &) = delete;

	obs_source_t *Source() const { return source_; } // not referenced; lives as long as this object

	/* UI thread: the name picture of a slot (kProgram, kPreview or an input index), premultiplied
	 * BGRA, w x h. An empty picture removes the name. */
	void SetLabel(int slot, uint32_t w, uint32_t h, std::vector<uint8_t> bgra);
	void ClearLabels();

	/* Graphics thread: draws an input scene from a ready thumbnail with the canvas ortho set
	 * (base width x height). Returns false when there is none: the scene is drawn itself. */
	void SetTileDrawer(std::function<bool(obs_source_t *, uint32_t, uint32_t)> drawer);

	/* Screen outputs (screenfeeds.hpp ScreenBuses) as extra tiles after the inputs, with a blue frame and
	 * the name of label slot kScreenSlot - k. Sources are referenced while set; empty = none. */
	static constexpr int kScreenSlot = -100;
	void SetExtraTiles(std::vector<obs_source_t *> sources);

	/* something showed the multiview within the last second */
	bool InUse() const;

	struct Stats {
		uint64_t composed = 0;  // pictures composed
		uint64_t skipped = 0;   // engine frames left to the program (low priority)
		double composeMs = 0.0; // last composition, CPU time on the graphics thread
		uint32_t width = 0, height = 0;
	};
	Stats GetStats() const;

	/* called by the source (graphics thread) */
	void Render();

	struct Link; // the source's handle on this object (outlives it while a display holds the source)

private:
	void Compose(uint32_t cw, uint32_t ch);
	void DrawLabel(int slot, const Rect &r, bool big, double fixedScale = 0.0);
	void UploadLabels();

	Link *link_ = nullptr;
	Switcher *sw_;
	obs_source_t *source_ = nullptr;
	std::function<bool(obs_source_t *, uint32_t, uint32_t)> drawer_;
	mutable std::mutex drawerMutex_;
	std::vector<obs_source_t *> extra_; // referenced; under drawerMutex_

	struct Label {
		uint32_t w = 0, h = 0;
		std::vector<uint8_t> data;
		gs_texture_t *tex = nullptr;
		bool dirty = false;
	};
	std::mutex labelMutex_;
	std::map<int, Label> labels_;
	std::vector<gs_texture_t *> trash_;

	gs_texrender_t *canvas_ = nullptr;
	bool ready_ = false;
	uint64_t lastFrameTime_ = 0;
	uint64_t frameNo_ = 0;
	std::atomic<uint64_t> lastUse_{0};
	std::atomic<int> hover_{kNone};
	mutable std::mutex statsMutex_;
	Stats stats_;
};

} // namespace myobs
