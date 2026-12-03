/* Reordering inputs (tile drag, command input/move; included by myobs-tests.cpp after trigger-tests.hpp).
 *
 * The rule (docs/DEV_BRIEF.md «Input order»): an input's NUMBER is its position, like vMix - the tile, the
 * multiview and every number typed in a command line (hot keys, MIDI, OSC: «preview 2») mean the input at
 * that position when the command runs. What was CHOSEN from a list keeps the input itself (triggers,
 * their command values, layers, overlays, screens, a guest's return picture) and follows it; a trigger's
 * command gets the input's number of the moment it runs. So after a move a hot key «preview 2» and a
 * trigger that says «preview <input X>» agree: each resolves its number against the order of that moment.
 *
 * Checked: positions, names, Program / Preview and triggers follow; the input on air is never cut, faded
 * or restarted by a move (every program frame keeps its id and counter order, no switcher event); a move
 * during a FADE ends the fade on the right input; triggers saved after a move load back to the same
 * inputs. */
#pragma once

namespace reorder {

int IdOf(int code) { return code >> 12; }

void Run()
{
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_codes.clear();
	}
	const int unreadableBefore = g_unreadable.load();
	obs_source_t *in[4] = {MakeInput(5), MakeInput(6), MakeInput(7), MakeInput(8)};
	{
		myobs::Switcher sw;
		trig::Log log;
		std::atomic<int> events{0};
		for (int i = 0; i < 4; i++)
			sw.AddInput(in[i], "In " + std::to_string(i + 1));
		trig::Wait([&]() { return sw.Program() == 0; }, 3000);
		sw.SetPreview(2);
		trig::Wait([&]() { return sw.Preview() == 2; }, 3000);
		/* input 4 on air -> «preview <input 2>» (kept as the input itself) */
		sw.SetTriggers(3, {{myobs::TriggerEvent::OnAir, {trig::Cmd("preview", {""}, 0.0, in[1])}}});
		sw.SetCommandHandler([&log](const std::string &l, uint64_t f) { log.Add(l, f); });
		sw.SetEventCallback([&events](const myobs::Switcher::Event &e) {
			using K = myobs::Switcher::Event::Kind;
			if (e.kind == K::Cut || e.kind == K::FadeStart || e.kind == K::FadeEnd)
				events++;
		});
		std::this_thread::sleep_for(std::chrono::milliseconds(300));

		video_scale_info conv = {};
		conv.format = VIDEO_FORMAT_I420;
		conv.width = kW;
		conv.height = kH;
		conv.range = VIDEO_RANGE_PARTIAL;
		conv.colorspace = VIDEO_CS_709;
		obs_add_raw_video_callback(&conv, OnFrame, nullptr);
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		const uint64_t frameBefore = sw.Frame();
		/* the input on air (1) to the end, then back and forth while the program runs */
		Check(sw.MoveInput(0, 3), "reorder: the input on air can be moved");
		Check(sw.InputSource(3) == in[0] && sw.InputSource(0) == in[1] && sw.InputSource(1) == in[2] && sw.InputSource(2) == in[3] &&
			      sw.InputName(3) == "In 1" && sw.InputName(0) == "In 2",
		      "reorder: 1 2 3 4 -> 2 3 4 1 (sources and names move together)");
		Check(sw.Program() == 3 && sw.InputSource(sw.Program()) == in[0], "reorder: Program keeps its input (now number 4)");
		Check(sw.Preview() == 1 && sw.InputSource(sw.Preview()) == in[2], "reorder: Preview keeps its input (now number 2)");
		Check(sw.Triggers(2).size() == 1 && sw.Triggers(3).empty(), "reorder: the triggers move with their input");
		for (int k = 0; k < 12; k++) {
			sw.MoveInput(k % 4, (k * 3 + 1) % 4);
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		Check(!sw.MoveInput(1, 1) && !sw.MoveInput(-1, 2) && !sw.MoveInput(0, 4), "reorder: a bad move is refused");
		Check(sw.InputSource(sw.Program()) == in[0] && sw.InputSource(sw.Preview()) == in[2], "reorder: after 13 moves Program and Preview still hold their inputs");
		Check(events.load() == 0 && sw.PendingRequests() == 0 && !sw.Transitioning(), "reorder: a move never runs a CUT or FADE");
		Check(sw.Frame() > frameBefore + 20, "reorder: the engine keeps running during the moves");
		obs_remove_raw_video_callback(OnFrame, nullptr);
		std::vector<int> codes;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			codes = g_codes;
		}
		int foreign = 0, backwards = 0;
		for (size_t i = 0; i < codes.size(); i++) {
			if (IdOf(codes[i]) != 5)
				foreign++;
			if (i && (codes[i] & 0xFFF) < (codes[i - 1] & 0xFFF) && (codes[i - 1] & 0xFFF) - (codes[i] & 0xFFF) < 0x800)
				backwards++;
		}
		std::printf("  reorder: program frames %zu, other input %d, backwards %d, unreadable %d\n", codes.size(), foreign, backwards,
			    g_unreadable.load() - unreadableBefore);
		Check(codes.size() >= 15 && foreign == 0 && backwards == 0 && g_unreadable.load() == unreadableBefore,
		      "reorder: the input on air plays on uninterrupted (every frame its own, in order, none blended)");

		/* the consistency rule: the trigger's «preview <input 2>» runs with the number the input has NOW */
		const auto pos = [&sw](obs_source_t *s) {
			for (int i = 0; i < sw.InputCount(); i++)
				if (sw.InputSource(i) == s)
					return i;
			return -1;
		};
		sw.MoveInput(pos(in[1]), 0);
		sw.MoveInput(pos(in[3]), 2); /* the trigger's own input */
		const int nowB = pos(in[1]);
		log.Take();
		Check(sw.Take(pos(in[3]), {myobs::Switcher::TakeKind::Cut, 0}), "reorder: the moved trigger input goes to air");
		trig::Wait([&]() {
			std::lock_guard<std::mutex> lock(log.m);
			return !log.fired.empty() && sw.InputSource(sw.Program()) == in[3];
		}, 3000);
		const auto fired = log.Take();
		const std::string want = "preview " + std::to_string(nowB + 1);
		std::printf("  reorder: trigger line «%s», input 2 is now number %d\n", fired.empty() ? "" : fired[0].line.c_str(), nowB + 1);
		Check(!fired.empty() && fired[0].line == want && sw.InputSource(nowB) == in[1],
		      "reorder: a trigger's input value becomes the number the input has after the move (= what a hot key «preview N» means now)");

		/* a move during a FADE: it ends on the input it was going to */
		sw.SetEventCallback(nullptr);
		sw.SetPreview(pos(in[2]));
		trig::Wait([&]() { return sw.InputSource(sw.Preview()) == in[2]; }, 3000);
		sw.Fade(800);
		trig::Wait([&]() { return sw.Transitioning(); }, 3000);
		const bool fading = sw.Transitioning();
		sw.MoveInput(pos(in[2]), 0);
		sw.MoveInput(pos(in[3]), 3);
		trig::Wait([&]() { return !sw.Transitioning(); }, 4000);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		Check(fading && sw.InputSource(sw.Program()) == in[2] && sw.InputSource(sw.Preview()) == in[3],
		      "reorder: a move during a FADE - the fade ends on its input, the old program goes to Preview");

		/* the project file: triggers saved after the move (positions of the new order) load back to the same inputs */
		std::vector<obs_source_t *> order;
		for (int i = 0; i < sw.InputCount(); i++)
			order.push_back(sw.InputSource(i));
		const int self = pos(in[3]);
		const std::string json = myobs::TriggersToJson(sw.Triggers(self), order);
		const std::vector<myobs::Trigger> back = myobs::TriggersFromJson(json, order);
		Check(back.size() == 1 && back[0].actions.size() == 1 && back[0].actions[0].valueInputs.size() == 1 &&
			      back[0].actions[0].valueInputs[0] == in[1],
		      "reorder: triggers saved after a move load back aimed at the same input");
		sw.SetCommandHandler(nullptr);
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

} // namespace reorder
