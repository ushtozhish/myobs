/* The virtual camera on the engine (core/vcam.hpp): the picture the camera module reads from the shared memory
 * (the same Reader the DirectShow / Media Foundation camera uses), the choice of the picture by commands
 * (vcam/start|stop|toggle|source), the placeholder when stopped, the sync test's flashes, and the sound to its
 * device: Мастер minus the call (no echo), the beeps on whole seconds, no device = picture without sound.
 * Included by myobs-tests.cpp (its helpers: MakeSoundInput, Check, kW, kH, LevelMeter). */
#pragma once

#include "vcam.hpp"
#include "devices.hpp"
#include "../plugins/myobs-vcam/common/vcam-shm.hpp"

namespace vcamtest {

/* the input number the test pattern carries in its top strip (bits 12-15 of its code), read at any size */
int PatternId(const std::vector<uint8_t> &nv12, uint32_t w, uint32_t h)
{
	const int y = (int)(h / 18);
	int code = 0;
	for (int b = 0; b < 16; b++) {
		const int x = (2 * b + 1) * (int)w / 32;
		if (nv12[(size_t)y * w + x] > 126)
			code |= 1 << b;
	}
	return (code >> 12) & 0xF;
}

/* reads the camera like an application: the frame it gets now */
struct App {
	myobs_vcam::Reader reader;
	std::vector<uint8_t> buf;
	uint32_t w = kW, h = kH;
	myobs_vcam::Reader::Got Take(uint32_t width = kW, uint32_t height = kH)
	{
		w = width;
		h = height;
		buf.assign(myobs_vcam::Nv12Bytes(w, h), 0);
		return reader.Fill(myobs_vcam::Nv12Out(buf.data(), w, h));
	}
	int Id(uint32_t width = kW, uint32_t height = kH)
	{
		Take(width, height);
		return PatternId(buf, w, h);
	}
	/* waits up to 3 s for the camera to show input `id`; says what it saw instead */
	bool Shows(int id, uint32_t width = kW, uint32_t height = kH)
	{
		int placeholders = 0, lastId = -1;
		for (int i = 0; i < 60; i++) {
			const myobs_vcam::Reader::Got got = Take(width, height);
			if (got == myobs_vcam::Reader::Got::Placeholder) {
				placeholders++;
			} else {
				lastId = PatternId(buf, w, h);
				if (lastId == id)
					return true;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		std::printf("  vcam: waited for input %d, saw input %d (%d placeholder reads of 60)\n", id, lastId, placeholders);
		return false;
	}
};

/* what the camera's sound device got, with the engine time of every tick */
class Capture : public myobs::AudioSink {
public:
	LevelMeter meter;
	void TickTime(uint64_t ts) override { ts_ = ts; }
	void Push(const float *l, const float *, size_t n) override
	{
		meter.Add(l, n);
		std::lock_guard<std::mutex> lock(m_);
		if (!record_ || !ts_)
			return;
		for (size_t i = 0; i < n; i++)
			samples_.push_back({ts_ + i * 1000000000ULL / 48000ULL, l[i]});
	}
	void Record(bool on)
	{
		std::lock_guard<std::mutex> lock(m_);
		record_ = on;
		samples_.clear();
	}
	std::vector<std::pair<uint64_t, float>> Samples()
	{
		std::lock_guard<std::mutex> lock(m_);
		return samples_;
	}

private:
	std::mutex m_;
	bool record_ = false;
	uint64_t ts_ = 0;
	std::vector<std::pair<uint64_t, float>> samples_;
};

void Run()
{
	obs_source_t *host = MakeSoundInput(1, 0.1), *guest = MakeSoundInput(2, 0.2), *music = MakeSoundInput(3, 0.05);
	{
		myobs::Switcher sw;
		sw.AddInput(host, "Studio");
		sw.AddInput(guest, "Guest call");
		sw.AddInput(music, "Music");
		for (int i = 0; i < 3; i++)
			sw.SetAudioAfv(i, false);
		sw.SetPreview(0);
		sw.Cut();
		sw.SetPreview(2);
		std::this_thread::sleep_for(std::chrono::milliseconds(400));

		myobs::VirtualCam cam;
		cam.SetResolver([&sw](myobs::NdiFeed f, int index) -> obs_source_t * {
			switch (f) {
			case myobs::NdiFeed::Preview:
				return sw.InputScene(sw.Preview());
			case myobs::NdiFeed::Clean:
				return sw.CleanProgram();
			case myobs::NdiFeed::Input:
				return sw.InputScene(index);
			default:
				return nullptr;
			}
		});
		myobs::VcamConfig cfg;
		myobs::VcamCommandHooks hooks;
		hooks.start = [&]() { return cam.Start(cam.Running() ? cam.Config() : cfg); };
		hooks.stop = [&]() {
			cam.Stop();
			return true;
		};
		hooks.running = [&]() { return cam.Running(); };
		hooks.source = [&](myobs::NdiFeed f, int i) { return cam.SetSource(f, i); };
		hooks.findInput = [&sw](const std::string &s) {
			const int n = std::atoi(s.c_str());
			if (n >= 1 && n <= sw.InputCount())
				return n - 1;
			for (int i = 0; i < sw.InputCount(); i++)
				if (sw.InputName(i) == s)
					return i;
			return -1;
		};
		myobs::RegisterVcamCommands(hooks);
		myobs::CommandBus &bus = myobs::Commands();

		App app;
		Check(app.Take() == myobs_vcam::Reader::Got::Placeholder, "virtual camera: before the start the camera shows the placeholder");
		Check(bus.RunLine("vcam/start") && cam.Running(), "virtual camera: «vcam/start» starts it");
		if (!cam.Running())
			std::printf("  vcam error: %s\n", cam.Error().c_str());
		Check(app.Shows(1), "virtual camera: shows the program (input 1) at the project size, NV12");
		Check(app.Shows(1, 1280, 720), "virtual camera: an application asking for 1280×720 gets the program scaled");
		Check(bus.RunLine("vcam/source input 2") && app.Shows(2), "virtual camera: «vcam/source input 2» shows input 2");
		Check(bus.RunLine("vcam/source input Music") && app.Shows(3), "virtual camera: an input by its name");
		Check(bus.RunLine("vcam/source preview") && app.Shows(3), "virtual camera: «vcam/source preview» follows Preview");
		sw.SetPreview(1);
		Check(app.Shows(2), "virtual camera: Preview changed - the camera follows it");
		Check(bus.RunLine("vcam/source clean") && app.Shows(1), "virtual camera: the program without overlays");
		Check(bus.RunLine("vcam/source program") && app.Shows(1), "virtual camera: back to the program");
		Check(!bus.RunLine("vcam/source input Nobody") && !bus.RunLine("vcam/source screen 0") && !bus.RunLine("vcam/source sideways"),
		      "virtual camera: an unknown picture is refused (the camera keeps its picture)");
		Check(app.Shows(1), "... and still shows the program");

		/* no placeholder flash while the picture changes: every frame an application takes is a real one */
		{
			std::atomic<bool> stop{false};
			std::atomic<int> placeholders{0}, frames{0};
			std::thread reader([&]() {
				App a2;
				while (!stop) {
					if (a2.Take() == myobs_vcam::Reader::Got::Placeholder)
						placeholders++;
					frames++;
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
				}
			});
			for (int i = 0; i < 6; i++) {
				bus.RunLine(i % 2 ? "vcam/source program" : "vcam/source input 3");
				std::this_thread::sleep_for(std::chrono::milliseconds(150));
			}
			stop = true;
			reader.join();
			std::printf("  vcam: %d frames read while switching, %d placeholders\n", frames.load(), placeholders.load());
			Check(placeholders == 0 && frames > 30, "virtual camera: switching the picture live never shows the placeholder");
		}
		bus.RunLine("vcam/source program");

		/* sync test: white flashes at whole seconds, black otherwise */
		cam.SetSyncTest(true);
		{
			int white = 0, black = 0;
			for (int i = 0; i < 160; i++) {
				app.Take();
				const uint8_t y = app.buf[(size_t)(kH / 2) * kW + kW / 2];
				white += y > 200;
				black += y < 40;
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			std::printf("  vcam sync test: %d white, %d black samples\n", white, black);
			Check(white > 0 && black > white, "virtual camera: «Проверка синхрона» flashes white at whole seconds");
		}
		cam.SetSyncTest(false);

		myobs::VcamStatus st = cam.Status();
		std::printf("  vcam: %ux%u, %.1f fps, %llu frames, %llu lost, applications took %llu, picture lag %.1f ms\n", st.width, st.height,
			    st.fps, (unsigned long long)st.frames, (unsigned long long)st.lost, (unsigned long long)st.appFrames, st.videoLagMs);
		Check(st.running && st.width == kW && st.height == kH && st.fps > 20 && st.frames > 60 && st.appFrames > 0,
		      "virtual camera: status (size, rate, frames, applications reading)");
		Check(st.videoLagMs > 0 && st.videoLagMs < 500, "virtual camera: the picture's lag is measured");

		/* the picture can wait (the sound is late by itself): frames still come, later */
		cam.SetVideoDelayMs(200);
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		Check(app.Shows(1), "virtual camera: with the picture held 200 ms it still shows the program");
		cam.SetVideoDelayMs(0);

		/* sound: Мастер minus the call to the camera's device (a capture here) */
		{
			myobs::VcamSound snd(sw.Audio());
			auto cap = std::make_shared<Capture>();
			snd.SetFactory([cap](const std::string &, double) { return cap; });
			Check(snd.Start("test-cable", 0, {guest}), "virtual camera sound: starts to its device");
			std::this_thread::sleep_for(std::chrono::milliseconds(1500));
			const double minus = cap->meter.Recent();
			snd.SetMinus({});
			std::this_thread::sleep_for(std::chrono::milliseconds(1500));
			const double all = cap->meter.Recent();
			std::printf("  vcam sound: Мастер minus the call %.3f (0.15 expected), whole Мастер %.3f (0.35)\n", minus, all);
			Check(std::fabs(minus - 0.15) < 0.02, "virtual camera sound: the call is not sent back to it (Мастер minus the call: no echo)");
			Check(std::fabs(all - 0.35) < 0.02, "virtual camera sound: without the minus the whole Мастер");
			snd.SetMinus({guest});
			snd.SetBus(1); /* bus A: nothing routed there */
			std::this_thread::sleep_for(std::chrono::milliseconds(1500));
			Check(cap->meter.Recent() < 0.01, "virtual camera sound: another bus (A, empty) - silence");
			snd.SetBus(0);
			/* sync beeps: 1 kHz for 100 ms at every whole second of the engine clock, silence in between */
			snd.SetSyncTest(true);
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			cap->Record(true);
			std::this_thread::sleep_for(std::chrono::milliseconds(2500));
			const auto samples = cap->Samples();
			cap->Record(false);
			snd.SetSyncTest(false);
			double inPeak = 0, outPeak = 0;
			for (const auto &[t, v] : samples) {
				const uint64_t ms = (t % 1000000000ULL) / 1000000ULL;
				if (ms >= 5 && ms < 95)
					inPeak = std::max(inPeak, (double)std::fabs(v));
				else if (ms >= 105 && ms < 995)
					outPeak = std::max(outPeak, (double)std::fabs(v));
			}
			std::printf("  vcam sync beeps: %zu samples, peak in the pulse %.3f, outside %.3f\n", samples.size(), inPeak, outPeak);
			Check(samples.size() > 48000 && inPeak > 0.4 && outPeak < 0.01,
			      "virtual camera sound: «Проверка синхрона» beeps exactly at the flashes' times (engine clock), silence between");
			const double lag = snd.AudioLagMs();
			std::printf("  vcam sound lag (router + device): %.1f ms\n", lag);
			Check(lag > 0 && lag < 1000, "virtual camera sound: its lag is measured (for «Авто»)");
			snd.Stop();
		}
		/* no virtual cable (CI): the camera runs without sound and says so; a missing device never stalls anything */
		{
			const myobs::CableInfo cable = myobs::FindCable();
			std::printf("  VB-CABLE on this machine: %s\n", cable.found ? cable.renderName.c_str() : "none");
			myobs::VcamSound snd(sw.Audio());
			Check(cable.found || !snd.Start(cable.renderId, 0, {}), "virtual camera sound: without VB-CABLE no sound is started");
			Check(snd.Start("{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}", 0, {guest}),
			      "virtual camera sound: a device that is not there is accepted (retried every 2 s)");
			std::this_thread::sleep_for(std::chrono::milliseconds(800));
			std::printf("  vcam sound to a missing device: «%s»\n", snd.Error().c_str());
#ifdef _WIN32
			Check(!snd.Error().empty(), "virtual camera sound: a missing device gives an error to show");
#endif
			Check(app.Shows(1), "virtual camera: the picture goes on without the sound device");
			snd.Stop();
			if (!cable.found)
				Check(myobs::EnsureCableFormat(cable).rfind("failed", 0) == 0, "virtual camera sound: no cable - nothing to set, said");
		}

		Check(bus.RunLine("vcam/stop") && !cam.Running(), "virtual camera: «vcam/stop» stops it");
		Check(app.Take() == myobs_vcam::Reader::Got::Placeholder, "virtual camera: stopped - the placeholder at once, no frozen frame");
		Check(bus.RunLine("vcam/toggle") && cam.Running() && app.Shows(1), "virtual camera: «vcam/toggle» starts it again");
		Check(bus.RunLine("vcam/toggle") && !cam.Running(), "virtual camera: «vcam/toggle» stops it");
	}
	for (obs_source_t *s : {host, guest, music})
		obs_source_release(s);
}

} // namespace vcamtest
