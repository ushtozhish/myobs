// MyOBS Zoom Bridge - the real meeting through the Zoom Meeting SDK for Windows.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 MyOBS contributors. See bridges/zoom/LICENSE.
//
// Built only with the SDK (CMake option MYOBS_ZOOM_SDK_DIR = the folder with h/ and lib/ of the
// Windows Meeting SDK the operator downloads from the Zoom Marketplace; written against SDK 6.x/7.x).
// The SDK's files are never part of this repository.
//
//   * SDK in custom UI mode (no Zoom windows), authorised with a JWT made here from the app's
//     Client ID / Secret (jwt.h);
//   * join (JoinParam4WithoutLogin: number, password, display name; userZAK - join / start as the
//     signed-in Zoom user; onBehalfToken - the 2026 rule for meetings outside the app's account) or
//     start as host (StartParam4WithoutLogin with ZAK);
//   * raw media permission: «recording» (IMeetingRecordingController::StartRawRecording, asked from
//     the host with RequestLocalRecordingPrivilege) or «streaming» (raw live stream, asked from the
//     host with RequestRawLiveStreaming); retried every second until the host allows it;
//   * every input slot has its renderer (createRenderer, subscribe(user, RAW_DATA_TYPE_VIDEO), up to
//     1080p); sound: IZoomSDKAudioRawDataDelegate - one way (each participant) and mixed;
//   * participants, raised hands: polled from IMeetingParticipantsController (robust across SDK
//     versions); active speaker: IMeetingAudioCtrlEvent::onUserActiveAudioChange; chat:
//     IMeetingChatCtrlEvent::onChatMsgNotification;
//   * return feed: our camera is an external video source (IZoomSDKVideoSource, I420 from MyOBS),
//     our microphone a virtual mic (IZoomSDKVirtualAudioMicEvent, 16-bit PCM in 10 ms pieces).
// The SDK calls back on this (the main) thread; raw data and the external sources on its own threads.
#include "backend.h"
#include "jwt.h"

#include "zoom_sdk.h"
#include "auth_service_interface.h"
#include "meeting_service_interface.h"
#include "meeting_service_components/meeting_audio_interface.h"
#include "meeting_service_components/meeting_chat_interface.h"
#include "meeting_service_components/meeting_live_stream_interface.h"
#include "meeting_service_components/meeting_participants_ctrl_interface.h"
#include "meeting_service_components/meeting_recording_interface.h"
#include "meeting_service_components/meeting_video_interface.h"
#include "rawdata/rawdata_audio_helper_interface.h"
#include "rawdata/rawdata_renderer_interface.h"
#include "rawdata/rawdata_video_source_helper_interface.h"
#include "rawdata/zoom_rawdata_api.h"
#include "zoom_sdk_raw_data_def.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <vector>

namespace myobs_zoom {
namespace {

using namespace ZOOM_SDK_NAMESPACE;

std::string FailText(int code)
{
	switch (code) {
	case MEETING_FAIL_PASSWORD_ERR: return "wrong meeting password";
	case MEETING_FAIL_MEETING_NOT_EXIST: return "no such meeting";
	case MEETING_FAIL_MEETING_NOT_START: return "the meeting has not started";
	case MEETING_FAIL_MEETING_OVER: return "the meeting is over";
	case MEETING_FAIL_MEETING_USER_FULL: return "the meeting is full";
	case MEETING_FAIL_CONFLOCKED: return "the meeting is locked";
	case MEETING_FAIL_CONNECTION_ERR: return "no connection to Zoom";
	case MEETING_FAIL_ENFORCE_LOGIN: return "the meeting needs a signed-in Zoom user (sign in)";
	case MEETING_FAIL_NEED_SIGN_IN_FOR_PRIVATE_MEETING: return "a private meeting: sign in to Zoom";
	case MEETING_FAIL_UNABLE_TO_JOIN_EXTERNAL_MEETING:
		return "a meeting of another account: sign in (ZAK) or use an On-Behalf token, or publish the app";
	case MEETING_FAIL_HOST_DISALLOW_OUTSIDE_USER_JOIN: return "the host does not let outside users join";
	case MEETING_FAIL_AUTHORIZED_USER_NOT_INMEETING: return "the signed-in user (On-Behalf token) is not in the meeting yet";
	case MEETING_FAIL_USER_LEVEL_TOKEN_NOT_HAVE_HOST_ZAK_OBF: return "this meeting needs a ZAK or an On-Behalf token (2026 rules)";
	case MEETING_FAIL_ON_BEHALF_TOKEN_INVALID: return "the On-Behalf token is not valid";
	case MEETING_FAIL_ON_BEHALF_TOKEN_NOT_MATCH_MEETING: return "the On-Behalf token is for another meeting";
	case MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING: return "the app may not join anonymously: sign in to Zoom";
	case MEETING_FAIL_CANNOT_START_TOKENEXPIRE: return "the sign-in has expired: sign in again";
	default: return "join failed (code " + std::to_string(code) + ")";
	}
}

std::string AuthText(AuthResult r)
{
	switch (r) {
	case AUTHRET_SUCCESS: return "";
	case AUTHRET_KEYORSECRETWRONG: return "wrong Client ID or Client Secret";
	case AUTHRET_ACCOUNTNOTSUPPORT: return "the account does not support the SDK";
	case AUTHRET_ACCOUNTNOTENABLESDK: return "the Meeting SDK is not enabled for this app";
	case AUTHRET_JWTTOKENWRONG: return "the SDK token was refused (check the Client ID / Secret and the computer's clock)";
	default: return "SDK authorisation failed (code " + std::to_string((int)r) + ")";
	}
}

class SdkBackend;

/* one input slot: a renderer of one participant's video */
class SlotRenderer final : public IZoomSDKRendererDelegate {
public:
	SdkBackend *owner = nullptr;
	int slot = -1;
	uint32_t user = 0;
	int resolution = 1080;
	IZoomSDKRenderer *renderer = nullptr;
	bool reportedVideo = false;
	uint32_t lastW = 0, lastH = 0;

	void onRendererBeDestroyed() override { renderer = nullptr; }
	void onRawDataFrameReceived(YUVRawDataI420 *data) override;
	void onRawDataStatusChanged(RawDataStatus status) override;
	void onShareCursorDataReceived(ZoomSDKShareCursorData) override {}
};

class SdkBackend final : public Backend,
			 public IAuthServiceEvent,
			 public IMeetingServiceEvent,
			 public IMeetingAudioCtrlEvent,
			 public IMeetingChatCtrlEvent,
			 public IZoomSDKAudioRawDataDelegate,
			 public IZoomSDKVideoSource,
			 public IZoomSDKVirtualAudioMicEvent {
public:
	std::string Name() const override { return "sdk"; }
	std::string Version() const override { return version_; }

	bool Start(Host *host, std::string &error) override
	{
		host_ = host;
		InitParam p;
		p.strWebDomain = L"https://zoom.us";
		p.strSupportUrl = L"https://github.com/ushtozhish/myobs";
		p.emLanguageID = LANGUAGE_English;
		p.enableLogByDefault = true;
		p.uiLogFileSize = 5;
		p.enableGenerateDump = true;
		p.obConfigOpts.optionalFeatures = ENABLE_CUSTOMIZED_UI_FLAG; /* no Zoom windows */
		p.rawdataOpts.videoRawdataMemoryMode = ZoomSDKRawDataMemoryModeHeap;
		p.rawdataOpts.shareRawdataMemoryMode = ZoomSDKRawDataMemoryModeHeap;
		p.rawdataOpts.audioRawdataMemoryMode = ZoomSDKRawDataMemoryModeHeap;
		const SDKError e = InitSDK(p);
		if (e != SDKERR_SUCCESS) {
			error = "InitSDK failed (" + std::to_string((int)e) + ")";
			return false;
		}
		inited_ = true;
		version_ = Utf8(GetSDKVersion());
		if (CreateAuthService(&auth_) != SDKERR_SUCCESS || !auth_ || CreateMeetingService(&meeting_) != SDKERR_SUCCESS || !meeting_) {
			error = "the SDK services did not start";
			return false;
		}
		auth_->SetEvent(this);
		meeting_->SetEvent(this);
		if (IMeetingAudioController *a = meeting_->GetMeetingAudioController())
			a->SetEvent(this);
		if (IMeetingChatController *c = meeting_->GetMeetingChatController())
			c->SetEvent(this);
		host_->Log("Zoom Meeting SDK " + version_);
		return true;
	}

	void Auth(const std::string &clientId, const std::string &clientSecret) override
	{
		if (clientId.empty() || clientSecret.empty()) {
			host_->Send(Msg("auth").Set("ok", false).Set("error", "no Client ID / Client Secret"));
			return;
		}
		authed_ = false;
		authPending_ = true;
		jwt_ = Wide(MakeSdkJwt(clientId, clientSecret));
		AuthContext ctx;
		ctx.jwt_token = jwt_.c_str();
		const SDKError e = auth_->SDKAuth(ctx);
		if (e != SDKERR_SUCCESS) {
			authPending_ = false;
			host_->Send(Msg("auth").Set("ok", false).Set("error", "SDKAuth failed (" + std::to_string((int)e) + ")"));
		} else {
			Status("auth");
		}
	}

	void Join(const JoinRequest &r) override
	{
		join_ = r;
		joinPending_ = true;
		if (!authed_) {
			if (!authPending_)
				Status("failed", "the SDK is not authorised: enter the Client ID / Client Secret", 0);
			return; /* joins when the authorisation answers */
		}
		DoJoin();
	}

	void Leave() override
	{
		joinPending_ = false;
		if (meeting_ && inMeeting_)
			meeting_->Leave(LEAVE_MEETING);
		DropMedia();
	}

	void Subscribe(int slot, uint32_t user, int resolution) override
	{
		SlotRenderer &s = slots_[slot];
		s.owner = this;
		s.slot = slot;
		if (s.user == user && s.resolution == resolution && (s.renderer || !user))
			return;
		s.user = user;
		s.resolution = resolution;
		ApplySlot(s);
	}

	void Unsubscribe(int slot) override
	{
		auto it = slots_.find(slot);
		if (it == slots_.end())
			return;
		DropRenderer(it->second);
		slots_.erase(it);
	}

	void SetReturn(bool video, bool audio) override
	{
		wantVideo_ = video;
		wantAudio_ = audio;
		ApplyReturn();
	}

	void ReturnVideo(const FrameCopy &f) override
	{
		std::lock_guard<std::mutex> lock(sendMutex_);
		if (!videoSender_ || !videoSending_ || f.format != kI420 || !wantVideo_)
			return;
		videoSender_->sendVideoFrame(reinterpret_cast<char *>(const_cast<uint8_t *>(f.data.data())), (int)f.width, (int)f.height,
					     (int)f.data.size(), 0);
	}

	void ReturnAudio(const AudioCopy &a) override
	{
		std::lock_guard<std::mutex> lock(sendMutex_);
		if (!micSender_ || !micSending_ || !wantAudio_ || !a.sampleRate)
			return;
		/* 16-bit stereo, sent in 10 ms pieces */
		const uint32_t ch = a.channels;
		for (uint32_t i = 0; i < a.frames; i++) {
			const float l = a.data[i], r = ch > 1 ? a.data[(size_t)a.frames + i] : l;
			pcm_.push_back((int16_t)std::clamp(l * 32767.0f, -32768.0f, 32767.0f));
			pcm_.push_back((int16_t)std::clamp(r * 32767.0f, -32768.0f, 32767.0f));
		}
		const size_t piece = (size_t)a.sampleRate / 100 * 2;
		size_t done = 0;
		while (pcm_.size() - done >= piece) {
			micSender_->send(reinterpret_cast<char *>(pcm_.data() + done), (unsigned)(piece * sizeof(int16_t)), (int)a.sampleRate,
					 ZoomSDKAudioChannel_Stereo);
			done += piece;
		}
		pcm_.erase(pcm_.begin(), pcm_.begin() + (std::ptrdiff_t)done);
	}

	void SendChat(const std::string &text) override
	{
		IMeetingChatController *c = meeting_ ? meeting_->GetMeetingChatController() : nullptr;
		IChatMsgInfoBuilder *b = c ? c->GetChatMessageBuilder() : nullptr;
		if (!b)
			return;
		const std::wstring w = Wide(text);
		IChatMsgInfo *info = b->SetContent(w.c_str())->SetReceiver(0)->SetMessageType(SDKChatMessageType_To_All)->Build();
		if (info)
			c->SendChatMsgTo(info);
	}

	void Tick() override
	{
		if (!inMeeting_)
			return;
		const auto now = std::chrono::steady_clock::now();
		if (now >= nextPoll_) {
			nextPoll_ = now + std::chrono::milliseconds(300);
			PollParticipants();
		}
		if (raw_ != "ok" && now >= nextRaw_) {
			nextRaw_ = now + std::chrono::seconds(1);
			TryRaw();
		}
	}

	void Stop() override
	{
		DropMedia();
		if (meeting_) {
			if (inMeeting_)
				meeting_->Leave(LEAVE_MEETING);
			DestroyMeetingService(meeting_);
			meeting_ = nullptr;
		}
		if (auth_) {
			DestroyAuthService(auth_);
			auth_ = nullptr;
		}
		if (inited_)
			CleanUPSDK();
		inited_ = false;
	}

	/* ---- IAuthServiceEvent ---- */
	void onAuthenticationReturn(AuthResult ret) override
	{
		authPending_ = false;
		authed_ = ret == AUTHRET_SUCCESS;
		host_->Send(Msg("auth").Set("ok", authed_).Set("error", AuthText(ret)).Set("code", (int)ret));
		if (authed_ && joinPending_)
			DoJoin();
		else if (!authed_)
			Status("failed", AuthText(ret), (int)ret);
		else
			Status("idle");
	}
	void onLoginReturnWithReason(LOGINSTATUS, IAccountInfo *, LoginFailReason) override {}
	void onLogout() override {}
	void onZoomIdentityExpired() override { host_->Log("Zoom identity expired"); }
	void onZoomAuthIdentityExpired() override
	{
		host_->Log("the SDK token expired");
		authed_ = false;
	}
#if defined(WIN32)
	void onNotificationServiceStatus(SDKNotificationServiceStatus, SDKNotificationServiceError) override {}
#endif

	/* ---- IMeetingServiceEvent ---- */
	void onMeetingStatusChanged(MeetingStatus status, int result) override
	{
		switch (status) {
		case MEETING_STATUS_CONNECTING:
		case MEETING_STATUS_RECONNECTING: Status("joining"); break;
		case MEETING_STATUS_WAITINGFORHOST: Status("waiting_host"); break;
		case MEETING_STATUS_IN_WAITING_ROOM: Status("waiting_room"); break;
		case MEETING_STATUS_INMEETING: OnInMeeting(); break;
		case MEETING_STATUS_FAILED:
			inMeeting_ = false;
			DropMedia();
			Status("failed", FailText(result), result);
			break;
		case MEETING_STATUS_ENDED:
			inMeeting_ = false;
			DropMedia();
			Status("ended", result ? "the meeting ended (" + std::to_string(result) + ")" : "", result);
			break;
		case MEETING_STATUS_IDLE:
		case MEETING_STATUS_DISCONNECTING:
			if (inMeeting_ || status == MEETING_STATUS_IDLE) {
				inMeeting_ = false;
				DropMedia();
				Status("idle");
			}
			break;
		default: break;
		}
	}
	void onMeetingStatisticsWarningNotification(StatisticsWarningType) override {}
	void onMeetingParameterNotification(const MeetingParameter *) override {}
	void onSuspendParticipantsActivities() override {}
	void onAICompanionActiveChangeNotice(bool) override {}
	void onMeetingTopicChanged(const zchar_t *) override {}
	void onMeetingFullToWatchLiveStream(const zchar_t *) override {}
	void onUserNetworkStatusChanged(MeetingComponentType, ConnectionQuality, unsigned int, bool) override {}
#if defined(WIN32)
	void onAppSignalPanelUpdated(IMeetingAppSignalHandler *) override {}
#endif

	/* ---- IMeetingAudioCtrlEvent ---- */
	void onUserAudioStatusChange(IList<IUserAudioStatus *> *, const zchar_t *) override {}
	void onUserActiveAudioChange(IList<unsigned int> *list) override
	{
		if (!list)
			return;
		for (int i = 0; i < list->GetCount(); i++) {
			const uint32_t u = list->GetItem(i);
			if (u != selfId_) {
				if (u != speaker_) {
					speaker_ = u;
					host_->Send(Msg("speaker").Set("user", u));
				}
				return;
			}
		}
	}
	void onHostRequestStartAudio(IRequestStartAudioHandler *) override {}
	void onJoin3rdPartyTelephonyAudio(const zchar_t *) override {}
	void onMuteOnEntryStatusChange(bool) override {}

	/* ---- IMeetingChatCtrlEvent ---- */
	void onChatMsgNotification(IChatMsgInfo *msg, const zchar_t *content) override
	{
		if (!msg)
			return;
		const zchar_t *text = msg->GetContent() ? msg->GetContent() : content;
		host_->Send(Msg("chat").Set("user", (unsigned)msg->GetSenderUserId()).Set("name", Utf8(msg->GetSenderDisplayName()))
				    .Set("text", Utf8(text)).Set("time", (long long)msg->GetTimeStamp()));
	}
	void onChatStatusChangedNotification(ChatStatus *) override {}
	void onChatMsgDeleteNotification(const zchar_t *, SDKChatMessageDeleteType) override {}
	void onChatMessageEditNotification(IChatMsgInfo *) override {}
	void onShareMeetingChatStatusChanged(bool) override {}
	void onFileSendStart(ISDKFileSender *) override {}
	void onFileReceived(ISDKFileReceiver *) override {}
	void onFileTransferProgress(SDKFileTransferInfo *) override {}

	/* ---- IZoomSDKAudioRawDataDelegate (SDK thread) ---- */
	void onMixedAudioRawDataReceived(AudioRawData *data) override { Sound(0, data); }
	void onOneWayAudioRawDataReceived(AudioRawData *data, uint32_t user) override { Sound(user, data); }
	void onShareAudioRawDataReceived(AudioRawData *, uint32_t) override {}
	void onOneWayInterpreterAudioRawDataReceived(AudioRawData *, const zchar_t *) override {}

	/* ---- IZoomSDKVideoSource: our camera in the meeting ---- */
	void onInitialize(IZoomSDKVideoSender *sender, IList<VideoSourceCapability> *, VideoSourceCapability &suggest) override
	{
		{
			std::lock_guard<std::mutex> lock(sendMutex_);
			videoSender_ = sender;
		}
		Format(suggest);
	}
	void onPropertyChange(IList<VideoSourceCapability> *, VideoSourceCapability suggest) override { Format(suggest); }
	void onStartSend() override { videoSending_ = true; }
	void onStopSend() override { videoSending_ = false; }
	void onUninitialized() override
	{
		std::lock_guard<std::mutex> lock(sendMutex_);
		videoSender_ = nullptr;
		videoSending_ = false;
	}

	/* ---- IZoomSDKVirtualAudioMicEvent: our microphone ---- */
	void onMicInitialize(IZoomSDKAudioRawDataSender *sender) override
	{
		std::lock_guard<std::mutex> lock(sendMutex_);
		micSender_ = sender;
	}
	void onMicStartSend() override { micSending_ = true; }
	void onMicStopSend() override { micSending_ = false; }
	void onMicUninitialized() override
	{
		std::lock_guard<std::mutex> lock(sendMutex_);
		micSender_ = nullptr;
		micSending_ = false;
	}

	void Frame(SlotRenderer &s, YUVRawDataI420 *d)
	{
		const uint32_t w = d->GetStreamWidth(), h = d->GetStreamHeight();
		if (!w || !h)
			return;
		host_->Video(s.slot, reinterpret_cast<const uint8_t *>(d->GetYBuffer()), reinterpret_cast<const uint8_t *>(d->GetUBuffer()),
			     reinterpret_cast<const uint8_t *>(d->GetVBuffer()), w, (w + 1) / 2, (w + 1) / 2, w, h, NowNs(), 0, s.user,
			     !d->IsLimitedI420());
		if (!s.reportedVideo || s.lastW != w || s.lastH != h) {
			s.reportedVideo = true;
			s.lastW = w;
			s.lastH = h;
			host_->SlotState(s.slot, s.user, "ok", w, h);
		}
	}

	void VideoState(SlotRenderer &s, bool on)
	{
		s.reportedVideo = false;
		host_->SlotState(s.slot, s.user, on ? "ok" : "no_video");
	}

private:
	void Status(const std::string &state, const std::string &error = "", int code = 0)
	{
		Msg m("status");
		m.Set("state", state).Set("error", error).Set("code", code).Set("meeting", join_.meeting).Set("host", join_.host);
		m.Set("raw", raw_).Set("raw_note", rawNote_);
		host_->Send(m);
	}

	void DoJoin()
	{
		joinPending_ = false;
		raw_ = "none";
		rawNote_.clear();
		/* our camera and microphone are MyOBS's return feed: set before joining */
		if (IZoomSDKVideoSourceHelper *v = GetRawdataVideoSourceHelper())
			v->setExternalVideoSource(this, FrameDataFormat_I420_LIMITED);
		if (IZoomSDKAudioRawDataHelper *a = GetAudioRawdataHelper())
			a->setExternalAudioSource(this);
		uint64_t number = 0;
		try {
			number = join_.meeting.empty() ? 0 : std::stoull(join_.meeting);
		} catch (...) {
			Status("failed", "the meeting number is not a number", 0);
			return;
		}
		name_ = Wide(join_.name.empty() ? "MyOBS" : join_.name);
		password_ = Wide(join_.password);
		zak_ = Wide(join_.zak);
		obf_ = Wide(join_.obf);
		vanity_.clear();
		SDKError e;
		if (join_.host) {
			StartParam sp;
			sp.userType = SDK_UT_WITHOUT_LOGIN;
			StartParam4WithoutLogin &p = sp.param.withoutloginStart;
			p.userZAK = zak_.c_str();
			p.userName = name_.c_str();
			p.zoomuserType = ZoomUserType_APIUSER;
			p.meetingNumber = number;
			p.isAudioOff = false;
			p.isVideoOff = false;
			p.isMyVoiceInMix = false; /* our own return sound is not in the mixed sound we receive */
			p.isAudioRawDataStereo = false;
			p.eAudioRawdataSamplingRate = AudioRawdataSamplingRate_48K;
			p.eVideoRawdataColorspace = VideoRawdataColorspace_BT709_L;
			e = meeting_->Start(sp);
		} else {
			JoinParam jp;
			jp.userType = SDK_UT_WITHOUT_LOGIN;
			JoinParam4WithoutLogin &p = jp.param.withoutloginuserJoin;
			p.meetingNumber = number;
			p.userName = name_.c_str();
			p.psw = password_.empty() ? nullptr : password_.c_str();
			p.userZAK = zak_.empty() ? nullptr : zak_.c_str();
			p.onBehalfToken = obf_.empty() ? nullptr : obf_.c_str();
			p.isAudioOff = false;
			p.isVideoOff = false;
			p.isMyVoiceInMix = false;
			p.isAudioRawDataStereo = false;
			p.eAudioRawdataSamplingRate = AudioRawdataSamplingRate_48K;
			p.eVideoRawdataColorspace = VideoRawdataColorspace_BT709_L;
			e = meeting_->Join(jp);
		}
		if (e != SDKERR_SUCCESS)
			Status("failed", (join_.host ? "Start failed (" : "Join failed (") + std::to_string((int)e) + ")", (int)e);
		else
			Status("joining");
	}

	void OnInMeeting()
	{
		inMeeting_ = true;
		IMeetingParticipantsController *pc = meeting_->GetMeetingParticipantsController();
		IUserInfo *me = pc ? pc->GetMySelfUser() : nullptr;
		selfId_ = me ? me->GetUserID() : 0;
		if (IMeetingAudioController *a = meeting_->GetMeetingAudioController())
			a->JoinVoip(); /* computer audio: needed for raw sound and our microphone */
		known_.clear();
		speaker_ = 0;
		TryRaw();
		ApplyReturn();
		Status("in_meeting");
		PollParticipants();
	}

	/* the permission to take raw pictures and sound */
	void TryRaw()
	{
		if (!inMeeting_ || raw_ == "ok")
			return;
		const std::string before = raw_ + rawNote_;
		if (join_.capture == "streaming") {
			IMeetingLiveStreamController *ls = meeting_->GetMeetingLiveStreamController();
			if (!ls) {
				raw_ = "denied";
				rawNote_ = "no live stream controller";
			} else if (ls->CanStartRawLiveStream() == SDKERR_SUCCESS) {
				if (ls->StartRawLiveStreaming(L"https://github.com/ushtozhish/myobs", L"MyOBS") == SDKERR_SUCCESS)
					RawGranted();
			} else if (raw_ != "requesting") {
				const SDKError e = ls->RequestRawLiveStreaming(L"https://github.com/ushtozhish/myobs", L"MyOBS");
				raw_ = e == SDKERR_SUCCESS ? "requesting" : "denied";
				rawNote_ = e == SDKERR_SUCCESS ? "asked the host to allow raw live streaming"
							   : "live streaming is not allowed in this meeting (" + std::to_string((int)e) + ")";
			}
		} else {
			IMeetingRecordingController *rc = meeting_->GetMeetingRecordingController();
			if (!rc) {
				raw_ = "denied";
				rawNote_ = "no recording controller";
			} else if (rc->CanStartRawRecording() == SDKERR_SUCCESS) {
				if (rc->StartRawRecording() == SDKERR_SUCCESS)
					RawGranted();
			} else if (raw_ != "requesting") {
				const SDKError e = rc->RequestLocalRecordingPrivilege();
				raw_ = e == SDKERR_SUCCESS ? "requesting" : "denied";
				rawNote_ = e == SDKERR_SUCCESS ? "asked the host to allow recording"
							   : "recording is not allowed in this meeting (" + std::to_string((int)e) + ")";
			}
		}
		if (raw_ + rawNote_ != before)
			Status("in_meeting");
	}

	void RawGranted()
	{
		raw_ = "ok";
		rawNote_.clear();
		if (IZoomSDKAudioRawDataHelper *a = GetAudioRawdataHelper()) {
			const SDKError e = a->subscribe(this);
			if (e != SDKERR_SUCCESS)
				host_->Log("audio raw data subscribe failed: " + std::to_string((int)e));
		}
		for (auto &[slot, s] : slots_)
			ApplySlot(s);
		Status("in_meeting");
	}

	void ApplySlot(SlotRenderer &s)
	{
		DropRenderer(s);
		if (!s.user) {
			host_->SlotState(s.slot, 0, "waiting");
			return;
		}
		if (!inMeeting_ || raw_ != "ok")
			return; /* when the permission comes */
		if (createRenderer(&s.renderer, &s) != SDKERR_SUCCESS || !s.renderer) {
			host_->SlotState(s.slot, s.user, "error");
			return;
		}
		s.renderer->setRawDataResolution(s.resolution <= 360 ? ZoomSDKResolution_360P
						 : s.resolution <= 720 ? ZoomSDKResolution_720P
									: ZoomSDKResolution_1080P);
		const SDKError e = s.renderer->subscribe(s.user, RAW_DATA_TYPE_VIDEO);
		if (e != SDKERR_SUCCESS) {
			host_->Log("slot " + std::to_string(s.slot) + ": subscribe failed (" + std::to_string((int)e) + ")");
			host_->SlotState(s.slot, s.user, "no_video");
		}
	}

	void DropRenderer(SlotRenderer &s)
	{
		if (s.renderer) {
			s.renderer->unSubscribe();
			destroyRenderer(s.renderer);
			s.renderer = nullptr;
		}
		s.reportedVideo = false;
	}

	void DropMedia()
	{
		for (auto &[slot, s] : slots_)
			DropRenderer(s);
		if (raw_ == "ok")
			if (IZoomSDKAudioRawDataHelper *a = GetAudioRawdataHelper())
				a->unSubscribe();
		raw_ = "none";
		for (auto &[id, p] : known_)
			host_->Send(Msg("left").Set("user", id).Set("name", p.name));
		known_.clear();
	}

	void ApplyReturn()
	{
		if (!inMeeting_ || !meeting_)
			return;
		if (IMeetingVideoController *v = meeting_->GetMeetingVideoController())
			wantVideo_ ? v->UnmuteVideo() : v->MuteVideo();
		if (IMeetingAudioController *a = meeting_->GetMeetingAudioController())
			wantAudio_ ? a->UnMuteAudio(selfId_) : a->MuteAudio(selfId_, true);
	}

	void Format(const VideoSourceCapability &c)
	{
		if (c.width && c.height)
			host_->Send(Msg("return_format").Set("width", c.width).Set("height", c.height).Set("fps", c.frame ? c.frame : 30u));
	}

	void Sound(uint32_t user, AudioRawData *data)
	{
		if (!data || !data->GetBuffer() || !data->GetSampleRate())
			return;
		const uint32_t ch = std::max(1u, data->GetChannelNum());
		const uint32_t frames = data->GetBufferLen() / 2 / ch;
		const auto *pcm = reinterpret_cast<const int16_t *>(data->GetBuffer());
		thread_local std::vector<float> f;
		f.resize((size_t)frames * ch);
		for (size_t i = 0; i < f.size(); i++)
			f[i] = pcm[i] / 32768.0f;
		host_->Audio(user, f.data(), frames, std::min(ch, kAudioMaxChannels), data->GetSampleRate(), NowNs());
	}

	struct Known {
		std::string name;
		bool video = false, muted = false, hand = false, host = false, talking = false;
		int order = 0;
	};

	void PollParticipants()
	{
		IMeetingParticipantsController *pc = meeting_ ? meeting_->GetMeetingParticipantsController() : nullptr;
		IList<unsigned int> *list = pc ? pc->GetParticipantsList() : nullptr;
		if (!list)
			return;
		std::set<uint32_t> now;
		for (int i = 0; i < list->GetCount(); i++) {
			const uint32_t id = list->GetItem(i);
			IUserInfo *u = pc->GetUserByUserID(id);
			if (!u || u->IsInWaitingRoom())
				continue;
			now.insert(id);
			Known k;
			k.name = Utf8(u->GetUserName());
			k.video = u->IsVideoOn();
			k.muted = u->IsAudioMuted();
			k.hand = u->IsRaiseHand();
			k.host = u->IsHost();
			k.talking = u->IsTalking();
			auto it = known_.find(id);
			const bool fresh = it == known_.end();
			k.order = fresh ? ++order_ : it->second.order;
			if (!fresh && it->second.hand != k.hand)
				host_->Send(Msg("hand").Set("user", id).Set("raised", k.hand));
			if (fresh || it->second.name != k.name || it->second.video != k.video || it->second.muted != k.muted ||
			    it->second.hand != k.hand || it->second.host != k.host || it->second.talking != k.talking) {
				Msg m("participant");
				m.Set("user", id).Set("name", k.name).Set("video", k.video).Set("muted", k.muted).Set("talking", k.talking);
				m.Set("hand", k.hand).Set("host", k.host).Set("self", id == selfId_).Set("order", k.order);
				host_->Send(m);
				if (fresh && k.hand)
					host_->Send(Msg("hand").Set("user", id).Set("raised", true));
			}
			known_[id] = k;
		}
		for (auto it = known_.begin(); it != known_.end();) {
			if (!now.count(it->first)) {
				host_->Send(Msg("left").Set("user", it->first).Set("name", it->second.name));
				it = known_.erase(it);
			} else {
				++it;
			}
		}
	}

	Host *host_ = nullptr;
	bool inited_ = false;
	std::string version_;
	IAuthService *auth_ = nullptr;
	IMeetingService *meeting_ = nullptr;
	std::wstring jwt_, name_, password_, zak_, obf_, vanity_;
	bool authed_ = false, authPending_ = false, joinPending_ = false;
	bool inMeeting_ = false;
	JoinRequest join_;
	std::string raw_ = "none", rawNote_;
	uint32_t selfId_ = 0, speaker_ = 0;
	std::map<int, SlotRenderer> slots_;
	std::map<uint32_t, Known> known_;
	int order_ = 0;
	std::chrono::steady_clock::time_point nextPoll_, nextRaw_;
	std::atomic<bool> wantVideo_{false}, wantAudio_{false};
	std::mutex sendMutex_;
	IZoomSDKVideoSender *videoSender_ = nullptr;
	std::atomic<bool> videoSending_{false};
	IZoomSDKAudioRawDataSender *micSender_ = nullptr;
	std::atomic<bool> micSending_{false};
	std::vector<int16_t> pcm_;
};

void SlotRenderer::onRawDataFrameReceived(YUVRawDataI420 *data)
{
	if (owner && data)
		owner->Frame(*this, data);
}

void SlotRenderer::onRawDataStatusChanged(RawDataStatus status)
{
	if (owner)
		owner->VideoState(*this, status == RawData_On);
}

} // namespace

std::unique_ptr<Backend> MakeSdkBackend()
{
	return std::make_unique<SdkBackend>();
}

} // namespace myobs_zoom
