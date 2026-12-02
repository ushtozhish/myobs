/* MIDI ports of Windows for the MIDI control (core/midi.hpp): the winmm MIDI API (midiIn* / midiOut*).
 *
 * Why winmm: it is in every Windows 10 / 11, needs nothing installed, and every USB class-compliant
 * controller and every vendor driver appears there. On Windows 11 with Windows MIDI Services the same
 * winmm ports are served by the new MIDI service (several programs may then open one port); the
 * Windows MIDI Services SDK itself needs a runtime installed separately and gives nothing more for
 * MIDI 1.0 controllers. Hot plug: the manager looks at the port list every second (a port that comes
 * back is opened again); several devices at once; two devices of the same name: the second is «… #2».
 *
 * The input callback runs on a thread of the MIDI driver: it only hands the bytes to the sink. */
#pragma once

#include "midi.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif

namespace midiwin {

#ifdef _WIN32

class WinMidi : public myobs::midi::DeviceLayer {
public:
	~WinMidi() override
	{
		std::vector<std::string> ins, outs;
		for (auto &[n, i] : ins_)
			ins.push_back(n);
		for (auto &[n, o] : outs_)
			outs.push_back(n);
		for (const std::string &n : ins)
			CloseInput(n);
		for (const std::string &n : outs)
			CloseOutput(n);
	}

	std::vector<std::string> Inputs() override { return Names(true); }
	std::vector<std::string> Outputs() override { return Names(false); }

	bool OpenInput(const std::string &name) override
	{
		if (ins_.count(name))
			return true;
		const int id = IdOf(name, true);
		if (id < 0)
			return false;
		auto in = std::make_unique<In>();
		in->name = name;
		in->self = this;
		HMIDIIN h = nullptr;
		if (midiInOpen(&h, (UINT)id, (DWORD_PTR)&InProc, (DWORD_PTR)in.get(), CALLBACK_FUNCTION) != MMSYSERR_NOERROR)
			return false; /* busy: another program has it (without the MIDI service) */
		in->h = h;
		if (midiInStart(h) != MMSYSERR_NOERROR) {
			midiInClose(h);
			return false;
		}
		ins_[name] = std::move(in);
		return true;
	}

	void CloseInput(const std::string &name) override
	{
		auto it = ins_.find(name);
		if (it == ins_.end())
			return;
		HMIDIIN h = it->second->h;
		midiInStop(h);
		midiInReset(h);
		midiInClose(h); /* no callback after this returns */
		ins_.erase(it);
	}

	bool OpenOutput(const std::string &name) override
	{
		if (outs_.count(name))
			return true;
		const int id = IdOf(name, false);
		if (id < 0)
			return false;
		HMIDIOUT h = nullptr;
		if (midiOutOpen(&h, (UINT)id, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
			return false;
		outs_[name] = h;
		return true;
	}

	void CloseOutput(const std::string &name) override
	{
		auto it = outs_.find(name);
		if (it == outs_.end())
			return;
		midiOutReset(it->second);
		midiOutClose(it->second);
		outs_.erase(it);
	}

	bool Send(const std::string &output, const std::vector<uint8_t> &bytes) override
	{
		auto it = outs_.find(output);
		if (it == outs_.end() || bytes.empty() || bytes.size() > 3)
			return false;
		DWORD packed = bytes[0];
		if (bytes.size() > 1)
			packed |= (DWORD)bytes[1] << 8;
		if (bytes.size() > 2)
			packed |= (DWORD)bytes[2] << 16;
		return midiOutShortMsg(it->second, packed) == MMSYSERR_NOERROR;
	}

private:
	struct In {
		HMIDIIN h = nullptr;
		std::string name;
		WinMidi *self = nullptr;
	};

	static std::string Utf8(const wchar_t *w)
	{
		const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
		if (n <= 1)
			return {};
		std::string s((size_t)n - 1, '\0');
		WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
		return s;
	}

	/* names in the order of the port ids; a repeated name gets « #2», « #3» */
	static std::vector<std::string> Names(bool input)
	{
		std::vector<std::string> l;
		std::map<std::string, int> seen;
		const UINT n = input ? midiInGetNumDevs() : midiOutGetNumDevs();
		for (UINT i = 0; i < n; i++) {
			std::string name;
			if (input) {
				MIDIINCAPSW caps = {};
				if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
					name = Utf8(caps.szPname);
			} else {
				MIDIOUTCAPSW caps = {};
				if (midiOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
					name = Utf8(caps.szPname);
			}
			if (name.empty())
				name = (input ? "MIDI In " : "MIDI Out ") + std::to_string(i + 1);
			const int k = ++seen[name];
			l.push_back(k > 1 ? name + " #" + std::to_string(k) : name);
		}
		return l;
	}

	static int IdOf(const std::string &name, bool input)
	{
		const std::vector<std::string> l = Names(input);
		for (size_t i = 0; i < l.size(); i++)
			if (l[i] == name)
				return (int)i;
		return -1;
	}

	static void CALLBACK InProc(HMIDIIN, UINT msg, DWORD_PTR instance, DWORD_PTR p1, DWORD_PTR)
	{
		if (msg != MIM_DATA)
			return; /* open / close / SysEx (no buffers given) */
		const In *in = reinterpret_cast<const In *>(instance);
		const uint8_t bytes[3] = {(uint8_t)(p1 & 0xFF), (uint8_t)((p1 >> 8) & 0xFF), (uint8_t)((p1 >> 16) & 0xFF)};
		const int len = myobs::midi::ShortLength(bytes[0]);
		if (len <= 0 || bytes[0] >= 0xF8)
			return; /* clock and other real-time bytes: ignored here already */
		if (in && in->self && in->self->sink_)
			in->self->sink_(in->name, bytes, (size_t)len);
	}

	std::map<std::string, std::unique_ptr<In>> ins_;
	std::map<std::string, HMIDIOUT> outs_;
};

#else

/* other systems (local syntax checks): no ports */
class WinMidi : public myobs::midi::DeviceLayer {
public:
	std::vector<std::string> Inputs() override { return {}; }
	std::vector<std::string> Outputs() override { return {}; }
	bool OpenInput(const std::string &) override { return false; }
	void CloseInput(const std::string &) override {}
	bool OpenOutput(const std::string &) override { return false; }
	void CloseOutput(const std::string &) override {}
	bool Send(const std::string &, const std::vector<uint8_t> &) override { return false; }
};

#endif

} // namespace midiwin
