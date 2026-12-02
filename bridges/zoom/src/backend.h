// MyOBS Zoom Bridge - what a meeting backend does: the real one (Zoom Meeting SDK, sdk_backend.cpp)
// or the mock (mock_backend.cpp: a synthetic meeting for tests and demos, no Zoom needed).
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 MyOBS contributors. See bridges/zoom/LICENSE.
//
// Threads: Start, Auth, Join, Leave, Subscribe, Unsubscribe, SetReturn, SendChat, Tick, Mock and
// Stop run on the bridge's main thread, which also pumps the Windows messages the SDK needs.
// ReturnVideo / ReturnAudio run on the return thread. The Host methods may be called from any thread.
#pragma once

#include "myobs_zoom_ipc.h"

#include <cstdint>
#include <memory>
#include <string>

namespace myobs_zoom {

struct JoinRequest {
	std::string meeting;  // meeting number (digits)
	std::string password;
	std::string name;     // display name in the meeting
	std::string zak;      // ZAK of the signed-in Zoom user (join as that user, or host)
	std::string obf;      // On-Behalf token (join meetings outside the app's account, 2026 rules)
	bool host = false;    // start the meeting as its host (needs zak)
	std::string capture = "recording"; // how the raw media permission is asked: recording | streaming
	int sampleRate = 48000;
};

class Host {
public:
	virtual ~Host() = default;
	virtual void Send(const Msg &m) = 0;
	virtual void Log(const std::string &text) = 0;
	/* a picture of the participant shown in `slot` (I420) */
	virtual void Video(int slot, const uint8_t *y, const uint8_t *u, const uint8_t *v, uint32_t strideY, uint32_t strideU,
			   uint32_t strideV, uint32_t width, uint32_t height, uint64_t timestampNs, uint32_t code, uint32_t user,
			   bool fullRange) = 0;
	/* the slot shows nothing (participant left, video off): MyOBS shows black */
	virtual void SlotState(int slot, uint32_t user, const char *state, uint32_t width = 0, uint32_t height = 0) = 0;
	/* sound of one participant (user != 0) or the meeting mix (user == 0), interleaved float */
	virtual void Audio(uint32_t user, const float *interleaved, uint32_t frames, uint32_t channels, uint32_t sampleRate,
			   uint64_t timestampNs) = 0;
};

class Backend {
public:
	virtual ~Backend() = default;
	virtual std::string Name() const = 0;    // "mock" | "sdk"
	virtual std::string Version() const = 0; // SDK version
	virtual bool Start(Host *host, std::string &error) = 0;
	virtual void Auth(const std::string &clientId, const std::string &clientSecret) = 0;
	virtual void Join(const JoinRequest &r) = 0;
	virtual void Leave() = 0;
	/* video of `user` into `slot` at most at `resolution` lines (360 / 720 / 1080); user 0 = none */
	virtual void Subscribe(int slot, uint32_t user, int resolution) = 0;
	virtual void Unsubscribe(int slot) = 0;
	/* the return feed: our camera / microphone in the meeting are MyOBS's picture / sound */
	virtual void SetReturn(bool video, bool audio) = 0;
	virtual void ReturnVideo(const FrameCopy &frame) = 0;
	virtual void ReturnAudio(const AudioCopy &chunk) = 0;
	virtual void SendChat(const std::string &text) = 0;
	virtual void Tick() = 0; // ~every 20 ms
	virtual void Mock(const Msg &m) { (void)m; }
	virtual void Stop() = 0;
};

std::unique_ptr<Backend> MakeMockBackend();
#ifdef MYOBS_ZOOM_WITH_SDK
std::unique_ptr<Backend> MakeSdkBackend();
#endif

} // namespace myobs_zoom
