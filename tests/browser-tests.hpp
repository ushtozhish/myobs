/* Tests of the browser input's «Взаимодействие» (app/browser_ui.hpp, core/interact.hpp).
 * Included by myobs-tests.cpp inside its anonymous namespace (uses Check, ReadSource, kW, kH).
 *
 *   TestInteractMapping - a point of the window -> the page's pixel: 100 % and 150 % Windows scaling,
 *                         letterbox bands, clamping (CPU only).
 *   TestBrowserInteract - a local HTML file in the browser input; synthetic input through libobs as the
 *                         window sends it: a click (mapped from a window point at 150 %) turns the page
 *                         green, the key «ж» (Russian layout: VK_OEM_1 with its text) typed into a field
 *                         blue, a double click cyan, the wheel white - each read back from the picture. */

/* needs (at the top of myobs-tests.cpp): interact.hpp, <filesystem>, <fstream> */

void TestInteractMapping()
{
	using myobs::interact::ToSource;
	int32_t x = -1, y = -1;
	/* 100 %: a 1920 x 1080 page in a 960 x 540 window - half size */
	bool in = ToSource(480, 270, 1.0, 1.0, 960, 540, 1920, 1080, x, y);
	Check(in && x == 960 && y == 540, "interact map 100 %: the window's centre is the page's centre (" + std::to_string(x) + "," + std::to_string(y) + ")");
	/* 150 %: the window is 960 x 540 Qt points = 1440 x 810 physical pixels; the same page */
	in = ToSource(720, 405, 1.5, 1.5, 1440, 810, 1920, 1080, x, y);
	Check(in && x == 1440 && y == 810, "interact map 150 %: 3/4 of the window is 3/4 of the page (" + std::to_string(x) + "," + std::to_string(y) + ")");
	in = ToSource(0, 0, 1.5, 1.5, 1440, 810, 1920, 1080, x, y);
	Check(in && x == 0 && y == 0, "interact map 150 %: the top left corner");
	in = ToSource(959.9, 539.9, 1.5, 1.5, 1440, 810, 1920, 1080, x, y);
	Check(in && x == 1919 && y == 1079, "interact map 150 %: the bottom right pixel");
	/* a square window: bands above and below the 16:9 page */
	in = ToSource(500, 20, 1.5, 1.5, 1500, 1500, 1920, 1080, x, y);
	Check(!in && y == 0, "interact map: a point in the band above the picture is outside (clamped to the edge)");
	in = ToSource(500, 500, 1.5, 1.5, 1500, 1500, 1920, 1080, x, y);
	Check(in && x == 960 && y == 540, "interact map: the square window's centre is the page's centre with bands (" + std::to_string(x) + "," + std::to_string(y) + ")");
	/* the letterbox the display draws with is the one the mapping uses */
	const myobs::interact::Box b = myobs::interact::Letterbox(1500, 1500, 1920, 1080);
	Check(b.x == 0 && b.w == 1500 && b.h == 843 && b.y == 328, "interact letterbox: 1920 x 1080 in 1500 x 1500");
}

void TestBrowserInteract()
{
	if (!obs_source_get_display_name("browser_source"))
		return; /* TestBrowser reports it */
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path dir = fs::temp_directory_path(ec) / "myobs-interact-test";
	fs::create_directories(dir, ec);
	const fs::path file = dir / "interact.html";
	{
		std::ofstream f(file, std::ios::binary | std::ios::trunc);
		f << "<!DOCTYPE html><html><head><meta charset='utf-8'><style>html,body{margin:0;height:100%;overflow:hidden;"
		     "background:rgb(255,0,0)}</style></head><body>"
		     "<input id=t style='position:absolute;left:0;top:0;width:60px;height:24px;opacity:0.01'>"
		     "<script>"
		     "function bg(c){document.body.style.background=c;document.documentElement.style.background=c;}"
		     "document.addEventListener('click',function(e){"
		     "  bg(e.clientX>=innerWidth/2?'rgb(0,255,0)':'rgb(255,255,0)');document.getElementById('t').focus();});"
		     "document.getElementById('t').addEventListener('input',function(){"
		     "  bg(this.value==='\xD0\xB6'?'rgb(0,0,255)':'rgb(255,0,255)');});"
		     "document.addEventListener('dblclick',function(){bg('rgb(0,255,255)');});"
		     "document.addEventListener('wheel',function(){bg('rgb(255,255,255)');});"
		     "</script></body></html>";
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_bool(s, "is_local_file", true);
	obs_data_set_string(s, "local_file", file.generic_string().c_str());
	obs_data_set_int(s, "width", kW);
	obs_data_set_int(s, "height", kH);
	obs_data_set_bool(s, "fps_custom", true);
	obs_data_set_int(s, "fps", 30);
	obs_source_t *b = obs_source_create_private("browser_source", "interact", s);
	obs_data_release(s);
	{
		myobs::Switcher sw;
		sw.AddInput(b, "Web");
		/* the centre pixel becomes (r, g, b) within `seconds` */
		auto waitColor = [b](int r, int g, int bl, double seconds, const char *what) {
			uint32_t stride = 0;
			const uint8_t *c = nullptr;
			std::vector<uint8_t> px;
			for (int i = 0; i < (int)(seconds * 10); i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				px = ReadSource(b, kW, kH, stride);
				if (px.empty())
					continue;
				c = &px[(size_t)(kH / 2) * stride + (kW / 2) * 4];
				if (std::abs(c[0] - r) < 50 && std::abs(c[1] - g) < 50 && std::abs(c[2] - bl) < 50)
					return true;
			}
			if (c)
				std::printf("  interact %s: centre pixel %u %u %u\n", what, c[0], c[1], c[2]);
			return false;
		};
		const bool loaded = waitColor(255, 0, 0, 30, "page");
		Check(loaded, "interact: the local HTML page is shown (red)");
		if (loaded) {
			std::this_thread::sleep_for(std::chrono::milliseconds(500)); /* its script is running */
			/* a click where the window shows 3/4 of the page's width: a 480 x 270 point window at 150 % */
			obs_mouse_event m = {};
			const bool inside = myobs::interact::ToSource(360, 135, 1.5, 1.5, 720, 405, kW, kH, m.x, m.y);
			Check(inside && m.x == (int32_t)(kW * 3 / 4) && m.y == (int32_t)(kH / 2),
			      "interact: the window point maps to the page pixel " + std::to_string(m.x) + "," + std::to_string(m.y));
			obs_source_send_focus(b, true);
			obs_source_send_mouse_move(b, &m, false);
			m.modifiers = myobs::interact::kMouseLeft;
			obs_source_send_mouse_click(b, &m, MOUSE_LEFT, false, 1);
			m.modifiers = 0;
			obs_source_send_mouse_click(b, &m, MOUSE_LEFT, true, 1);
			Check(waitColor(0, 255, 0, 5, "click"), "interact: a synthetic click reaches the page, in its right half (green)");

			/* «ж» on a Russian layout: the key ; (VK_OEM_1, scan code 0x27) with its text */
			char text[] = "\xD0\xB6";
			char none[] = "";
			obs_key_event k = {};
			k.native_vkey = 0xBA;
			k.native_scancode = 0x27;
			k.text = text;
			obs_source_send_key_click(b, &k, false);
			k.text = none;
			obs_source_send_key_click(b, &k, true);
			Check(waitColor(0, 0, 255, 5, "key"), "interact: the Cyrillic key «ж» is typed into the page's field (blue)");

			m.modifiers = myobs::interact::kMouseLeft;
			obs_source_send_mouse_click(b, &m, MOUSE_LEFT, false, 1);
			m.modifiers = 0;
			obs_source_send_mouse_click(b, &m, MOUSE_LEFT, true, 1);
			m.modifiers = myobs::interact::kMouseLeft;
			obs_source_send_mouse_click(b, &m, MOUSE_LEFT, false, 2);
			m.modifiers = 0;
			obs_source_send_mouse_click(b, &m, MOUSE_LEFT, true, 2);
			Check(waitColor(0, 255, 255, 5, "double click"), "interact: a double click reaches the page (cyan)");

			obs_source_send_mouse_wheel(b, &m, 0, -120);
			Check(waitColor(255, 255, 255, 5, "wheel"), "interact: the mouse wheel reaches the page (white)");
			obs_source_send_focus(b, false);
		}
	}
	obs_source_release(b);
	fs::remove_all(dir, ec);
}

/* The engine's obs-browser patch (engine/patches/0002): the wheel scrolls a long page (the real wheel, and the
 * window's script when the page did not scroll by itself), back / forward through the page's history and its
 * address - as app/browser_ui.hpp calls them. */
bool BrowserProc(obs_source_t *b, const char *name, calldata_t *cd)
{
	return proc_handler_call(obs_source_get_proc_handler(b), name, cd);
}
bool BrowserScript(obs_source_t *b, const std::string &code)
{
	calldata_t cd = {};
	calldata_set_string(&cd, "code", code.c_str());
	const bool ok = BrowserProc(b, "myobs_js", &cd);
	calldata_free(&cd);
	return ok;
}

void TestBrowserScrollHistory()
{
	if (!obs_source_get_display_name("browser_source"))
		return;
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path dir = fs::temp_directory_path(ec) / "myobs-scroll-test";
	fs::create_directories(dir, ec);
	const fs::path file = dir / "scroll.html";
	{
		std::ofstream f(file, std::ios::binary | std::ios::trunc);
		/* a long page; a fixed layer shows the state: red at the top, green scrolled, blue «#b», yellow back */
		f << "<!DOCTYPE html><html><head><meta charset='utf-8'><style>html,body{margin:0}"
		     "#s{position:fixed;left:0;top:0;width:100%;height:100%;background:rgb(255,0,0)}"
		     "#l{height:6000px}</style></head><body><div id=l></div><a id=s href='#b'></a><script>"
		     "var s=document.getElementById('s');var nav=0;"
		     "function show(){if(location.hash==='#b')s.style.background='rgb(0,0,255)';"
		     "else if(nav)s.style.background='rgb(255,255,0)';"
		     "else s.style.background=scrollY>0?'rgb(0,255,0)':'rgb(255,0,0)';}"
		     "addEventListener('scroll',show);addEventListener('hashchange',function(){nav=1;show();});"
		     "</script></body></html>";
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_bool(s, "is_local_file", true);
	obs_data_set_string(s, "local_file", file.generic_string().c_str());
	obs_data_set_int(s, "width", kW);
	obs_data_set_int(s, "height", kH);
	obs_data_set_bool(s, "fps_custom", true);
	obs_data_set_int(s, "fps", 30);
	obs_source_t *b = obs_source_create_private("browser_source", "scroll", s);
	obs_data_release(s);
	{
		myobs::Switcher sw;
		sw.AddInput(b, "Web");
		auto waitColor = [b](int r, int g, int bl, double seconds, const char *what) {
			uint32_t stride = 0;
			const uint8_t *c = nullptr;
			std::vector<uint8_t> px;
			for (int i = 0; i < (int)(seconds * 10); i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				px = ReadSource(b, kW, kH, stride);
				if (px.empty())
					continue;
				c = &px[(size_t)(kH / 2) * stride + (kW / 2) * 4];
				if (std::abs(c[0] - r) < 50 && std::abs(c[1] - g) < 50 && std::abs(c[2] - bl) < 50)
					return true;
			}
			if (c)
				std::printf("  browser %s: centre pixel %u %u %u\n", what, c[0], c[1], c[2]);
			return false;
		};
		const bool loaded = waitColor(255, 0, 0, 30, "page");
		Check(loaded, "browser scroll: the long page is shown (red)");
		calldata_t probe = {};
		const bool patched = BrowserProc(b, "myobs_nav_state", &probe);
		calldata_free(&probe);
		Check(patched, "browser: the engine's obs-browser has the MyOBS procs (history, address, script)");
		if (loaded && patched) {
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			obs_mouse_event m = {};
			m.x = (int32_t)(kW / 2);
			m.y = (int32_t)(kH / 2);
			obs_source_send_focus(b, true);
			obs_source_send_mouse_move(b, &m, false);
			/* the real wheel alone: does off-screen CEF scroll by itself? (reported, not judged) */
			obs_source_send_mouse_wheel(b, &m, 0, -120);
			const bool native = waitColor(0, 255, 0, 3, "native wheel");
			std::printf("  browser: the real wheel alone %s the page\n", native ? "scrolls" : "does NOT scroll");
			BrowserScript(b, "scrollTo(0,0);");
			Check(waitColor(255, 0, 0, 3, "back to the top"), "browser scroll: the script scrolls the page back to the top");
			/* as the window does it: the watcher, then the real wheel */
			const std::string assist =
				"(function(x,y,dx,dy){var d=document;var t=d.elementFromPoint(x,y);"
				"function box(e){for(;e&&e!==d.body&&e!==d.documentElement;e=e.parentElement){var s=getComputedStyle(e);"
				"if(/(auto|scroll|overlay)/.test(s.overflowY+' '+s.overflowX)&&(e.scrollHeight>e.clientHeight+1||e.scrollWidth>e.clientWidth+1))return e;}"
				"return d.scrollingElement||d.documentElement;}"
				"var b=box(t);var l=b.scrollLeft,tp=b.scrollTop,ev=null;function h(e){ev=e;}"
				"window.addEventListener('wheel',h,{capture:true,passive:true});"
				"setTimeout(function(){window.removeEventListener('wheel',h,{capture:true});"
				"if(ev&&ev.defaultPrevented)return;if(b.scrollLeft!==l||b.scrollTop!==tp)return;"
				"b.scrollBy({left:dx,top:dy,behavior:'smooth'});},160);})(" +
				std::to_string(m.x) + "," + std::to_string(m.y) + ",0,100);";
			BrowserScript(b, assist);
			obs_source_send_mouse_wheel(b, &m, 0, -120);
			Check(waitColor(0, 255, 0, 4, "wheel"), "browser scroll: the wheel scrolls the long page (green)");

			/* history: «#b» is a new entry made by a click (Chromium's Back skips entries a script added
			 * without the user's click - as in Chrome itself); then back */
			obs_source_send_mouse_click(b, &m, MOUSE_LEFT, false, 1);
			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			obs_source_send_mouse_click(b, &m, MOUSE_LEFT, true, 1);
			Check(waitColor(0, 0, 255, 4, "hash"), "browser history: a new page entry (blue)");
			bool canBack = false;
			std::string url;
			for (int i = 0; i < 20 && !canBack; i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(150));
				calldata_t cd = {};
				BrowserProc(b, "myobs_nav_state", &cd);
				canBack = calldata_bool(&cd, "can_back");
				const char *u = calldata_string(&cd, "url");
				url = u ? u : "";
				calldata_free(&cd);
			}
			std::printf("  browser: address %s\n", url.c_str());
			Check(canBack && url.find("#b") != std::string::npos, "browser history: «back» is possible and the address is the page's (" + url + ")");
			calldata_t cd = {};
			calldata_set_string(&cd, "action", "back");
			BrowserProc(b, "myobs_nav", &cd);
			calldata_free(&cd);
			Check(waitColor(255, 255, 0, 4, "back"), "browser history: «Назад» returns to the previous entry (yellow)");
			obs_source_send_focus(b, false);
		}
	}
	obs_source_release(b);
	fs::remove_all(dir, ec);
}
