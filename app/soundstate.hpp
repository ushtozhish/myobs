/* MyOBS sound settings of this computer and the per-input sound extras (vMix-like).
 *
 * Headphones (the monitoring device): device, level, source while nothing is soloed (Мастер, a bus or
 * nothing), solo mode AFL / PFL; the CUT ramp of automix. Kept in the settings of the computer
 * (mixer/…, audio/cutRampMs): headphones belong to the operator's desk, not to the show.
 * Input extras (saved with each input, "sound" object): trim, balance, send level per bus, delay
 * (lip-sync, the source's sync offset) and the processing ("fx": noise gate, parametric EQ,
 * compressor, limiter - core/audiofx.hpp). The buses' processing: mixer/busFx. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "aec.hpp"
#include "audiobus.hpp"
#include "switcher.hpp"
#include "keyer.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QString>

#include <algorithm>
#include <cmath>
#include <vector>

namespace sound {

/* ---- headphones ---- */

inline QString HeadphonesDevice()
{
	return QSettings().value("mixer/pflDevice").toString();
}
inline void SetHeadphonesDevice(const QString &id)
{
	QSettings().setValue("mixer/pflDevice", id);
}
/* bus 0..7 (0 = Мастер) or -1 = nothing */
inline int HeadphonesSource()
{
	return std::clamp(QSettings().value("mixer/hpSource", 0).toInt(), -1, (int)myobs::kMaxBuses - 1);
}
inline void SetHeadphonesSource(int bus)
{
	QSettings().setValue("mixer/hpSource", bus);
}
inline double HeadphonesDb()
{
	return std::clamp(QSettings().value("mixer/hpDb", 0.0).toDouble(), -90.0, 10.0);
}
inline void SetHeadphonesDb(double db)
{
	QSettings().setValue("mixer/hpDb", db);
}
inline bool SoloAfl()
{
	return QSettings().value("mixer/soloMode", "afl").toString() != "pfl";
}
inline void SetSoloAfl(bool afl)
{
	QSettings().setValue("mixer/soloMode", afl ? "afl" : "pfl");
}
inline int CutRampMs()
{
	return std::clamp(QSettings().value("audio/cutRampMs", 40).toInt(), 5, 500);
}
inline void SetCutRampMs(int ms)
{
	QSettings().setValue("audio/cutRampMs", std::clamp(ms, 5, 500));
}

inline float LinFromDb(double db)
{
	return db <= -89.99 ? 0.0f : (float)std::pow(10.0, db / 20.0);
}
inline double DbFromLin(double lin)
{
	return lin <= 0.0 ? -90.0 : std::max(-90.0, 20.0 * std::log10(lin));
}

/* the computer's settings into the engine (the device itself is opened by the caller) */
inline void ApplyEngine(myobs::Switcher *sw)
{
	myobs::AudioBus &a = sw->Audio();
	a.SetPflSink(HeadphonesDevice().toStdString());
	a.SetMonitorBus(HeadphonesSource());
	a.SetHeadphonesLevel(LinFromDb(HeadphonesDb()));
	a.SetSoloMode(SoloAfl() ? myobs::AudioBus::SoloMode::Afl : myobs::AudioBus::SoloMode::Pfl);
	sw->SetCutRampMs((uint32_t)CutRampMs());
}

/* ---- processing of an input or a bus (core/audiofx.hpp): gate, parametric EQ, compressor, limiter ---- */

struct Effect {
	const char *key;  /* "gate" - the command word */
	const char *name; /* English, translatable (context "Sound") */
};
inline const std::vector<Effect> &Effects()
{
	static const std::vector<Effect> list = {
		{"gate", QT_TRANSLATE_NOOP("Sound", "Noise gate")},
		{"eq", QT_TRANSLATE_NOOP("Sound", "Parametric EQ")},
		{"compressor", QT_TRANSLATE_NOOP("Sound", "Compressor")},
		{"limiter", QT_TRANSLATE_NOOP("Sound", "Limiter")},
	};
	return list;
}
inline const Effect *FindEffect(const QString &key)
{
	for (const Effect &e : Effects())
		if (key.compare(QString::fromLatin1(e.key), Qt::CaseInsensitive) == 0)
			return &e;
	return nullptr;
}
inline bool &EffectFlag(myobs::fx::Params &p, const Effect &e)
{
	const QString k = QString::fromLatin1(e.key);
	return k == "gate" ? p.gateOn : k == "eq" ? p.eqOn : k == "compressor" ? p.compOn : p.limOn;
}
inline bool ChainEffectOn(myobs::fx::Chain &c, const Effect &e)
{
	myobs::fx::Params p = c.Get();
	return EffectFlag(p, e);
}
inline void SetChainEffect(myobs::fx::Chain &c, const Effect &e, bool on)
{
	myobs::fx::Params p = c.Get();
	EffectFlag(p, e) = on;
	if (on && QString::fromLatin1(e.key) == "eq" && p.bands == 0) /* the EQ turned on empty: the voice preset */
		myobs::fx::EqPreset("voice", p);
	p.bypass = false;
	c.Set(p);
}
inline bool EffectOn(obs_source_t *src, const Effect &e)
{
	auto c = myobs::fx::FindInputChain(src);
	return c && ChainEffectOn(*c, e);
}
inline bool SetEffect(obs_source_t *src, const Effect &e, bool on)
{
	auto c = myobs::fx::InputChain(src);
	if (!c)
		return false;
	SetChainEffect(*c, e, on);
	return true;
}

/* the settings of a chain (the gain stays apart: the input's «trimDb», the bus's «gainDb») */
inline QJsonObject FxToJson(const myobs::fx::Params &p)
{
	QJsonObject o;
	o["bypass"] = p.bypass;
	o["gate"] = QJsonObject{{"on", p.gateOn}, {"threshold", p.gateThreshold}, {"attack", p.gateAttack}, {"hold", p.gateHold},
				 {"release", p.gateRelease}, {"range", p.gateRange}};
	QJsonArray bands;
	for (int i = 0; i < p.bands; i++) {
		const myobs::fx::Band &b = p.band[(size_t)i];
		bands.append(QJsonObject{{"on", b.on}, {"type", QString::fromLatin1(myobs::fx::BandTypeKey(b.type))}, {"freq", b.freq},
					 {"gain", b.gain}, {"q", b.q}, {"slope", b.slope}});
	}
	o["eq"] = QJsonObject{{"on", p.eqOn}, {"bands", bands}, {"output", p.eqOutput}};
	o["compressor"] = QJsonObject{{"on", p.compOn}, {"threshold", p.compThreshold}, {"ratio", p.compRatio}, {"attack", p.compAttack},
				       {"release", p.compRelease}, {"knee", p.compKnee}, {"makeup", p.compMakeup}};
	o["limiter"] = QJsonObject{{"on", p.limOn}, {"ceiling", p.limCeiling}, {"release", p.limRelease}, {"lookahead", p.limLookahead}};
	o["channels"] = QJsonObject{{"mode", QString::fromLatin1(myobs::fx::ChannelModeKey(p.channels))}, {"invertL", p.invertL}, {"invertR", p.invertR}};
	o["reverb"] = QJsonObject{{"on", p.revOn},	     {"room", p.revRoom},   {"decay", p.revDecay}, {"preDelay", p.revPreDelay},
				  {"damp", p.revDamp}, {"width", p.revWidth}, {"mix", p.revMix}};
	return o;
}
inline void FxFromJson(const QJsonObject &o, myobs::fx::Params &p)
{
	p.bypass = o["bypass"].toBool(false);
	const QJsonObject g = o["gate"].toObject();
	p.gateOn = g["on"].toBool(false);
	p.gateThreshold = g["threshold"].toDouble(p.gateThreshold);
	p.gateAttack = g["attack"].toDouble(p.gateAttack);
	p.gateHold = g["hold"].toDouble(p.gateHold);
	p.gateRelease = g["release"].toDouble(p.gateRelease);
	p.gateRange = g["range"].toDouble(p.gateRange);
	const QJsonObject e = o["eq"].toObject();
	p.eqOn = e["on"].toBool(false);
	p.eqOutput = e["output"].toDouble(0.0);
	const QJsonArray bands = e["bands"].toArray();
	p.bands = 0;
	for (const QJsonValue &v : bands) {
		if (p.bands >= myobs::fx::kMaxBands)
			break;
		const QJsonObject bo = v.toObject();
		myobs::fx::Band b;
		b.on = bo["on"].toBool(true);
		myobs::fx::BandTypeFromKey(bo["type"].toString("bell").toLatin1().constData(), b.type);
		b.freq = bo["freq"].toDouble(1000.0);
		b.gain = bo["gain"].toDouble(0.0);
		b.q = bo["q"].toDouble(0.707);
		b.slope = bo["slope"].toInt(12);
		p.band[(size_t)p.bands++] = b;
	}
	const QJsonObject c = o["compressor"].toObject();
	p.compOn = c["on"].toBool(false);
	p.compThreshold = c["threshold"].toDouble(p.compThreshold);
	p.compRatio = c["ratio"].toDouble(p.compRatio);
	p.compAttack = c["attack"].toDouble(p.compAttack);
	p.compRelease = c["release"].toDouble(p.compRelease);
	p.compKnee = c["knee"].toDouble(p.compKnee);
	p.compMakeup = c["makeup"].toDouble(p.compMakeup);
	const QJsonObject l = o["limiter"].toObject();
	p.limOn = l["on"].toBool(false);
	p.limCeiling = l["ceiling"].toDouble(p.limCeiling);
	p.limRelease = l["release"].toDouble(p.limRelease);
	p.limLookahead = l["lookahead"].toDouble(p.limLookahead);
	const QJsonObject ch = o["channels"].toObject();
	p.channels = myobs::fx::ChannelMode::Stereo;
	myobs::fx::ChannelModeFromKey(ch["mode"].toString("stereo").toLatin1().constData(), p.channels);
	p.invertL = ch["invertL"].toBool(false);
	p.invertR = ch["invertR"].toBool(false);
	const QJsonObject rv = o["reverb"].toObject();
	p.revOn = rv["on"].toBool(false);
	p.revRoom = rv["room"].toDouble(p.revRoom);
	p.revDecay = rv["decay"].toDouble(p.revDecay);
	p.revPreDelay = rv["preDelay"].toDouble(p.revPreDelay);
	p.revDamp = rv["damp"].toDouble(p.revDamp);
	p.revWidth = rv["width"].toDouble(p.revWidth);
	p.revMix = rv["mix"].toDouble(p.revMix);
	p.Clamp();
}
/* projects from before: the obs-filters effects (on / off and their main settings) */
inline void FxFromLegacy(const QJsonObject &fx, myobs::fx::Params &p)
{
	auto one = [&fx](const char *k) { return fx[k].toObject(); };
	auto set = [](const QJsonObject &o) { return o["settings"].toObject(); };
	if (fx.contains("gate")) {
		const QJsonObject s = set(one("gate"));
		p.gateOn = one("gate")["on"].toBool(false);
		p.gateThreshold = s["close_threshold"].toDouble(p.gateThreshold);
		p.gateAttack = s["attack_time"].toDouble(p.gateAttack);
		p.gateHold = s["hold_time"].toDouble(p.gateHold);
		p.gateRelease = s["release_time"].toDouble(p.gateRelease);
	}
	if (fx.contains("compressor")) {
		const QJsonObject s = set(one("compressor"));
		p.compOn = one("compressor")["on"].toBool(false);
		p.compRatio = s["ratio"].toDouble(p.compRatio);
		p.compThreshold = s["threshold"].toDouble(p.compThreshold);
		p.compAttack = s["attack_time"].toDouble(p.compAttack);
		p.compRelease = s["release_time"].toDouble(p.compRelease);
		p.compMakeup = s["output_gain"].toDouble(p.compMakeup);
	}
	if (fx.contains("eq")) {
		const QJsonObject s = set(one("eq"));
		p.eqOn = one("eq")["on"].toBool(false);
		p.bands = 3;
		p.band[0] = {true, myobs::fx::BandType::LowShelf, 120.0, s["low"].toDouble(0.0), 0.707, 12};
		p.band[1] = {true, myobs::fx::BandType::Bell, 1000.0, s["mid"].toDouble(0.0), 0.7, 12};
		p.band[2] = {true, myobs::fx::BandType::HighShelf, 8000.0, s["high"].toDouble(0.0), 0.707, 12};
	}
	if (fx.contains("limiter")) {
		const QJsonObject s = set(one("limiter"));
		p.limOn = one("limiter")["on"].toBool(false);
		p.limCeiling = s["threshold"].toDouble(p.limCeiling);
		p.limRelease = s["release_time"].toDouble(p.limRelease);
	}
	p.Clamp();
}

/* ---- the processing of the buses, kept under mixer/busFx (the project's mixer group) ---- */

inline QJsonObject AecToJson(const myobs::aec::Settings &s);
inline void AecFromJson(const QJsonObject &o, myobs::aec::Settings &s);

inline void SaveBusFx(myobs::AudioBus &a)
{
	QJsonArray all;
	for (int b = 0; b < myobs::kMaxBuses; b++) {
		const myobs::fx::Params p = a.BusFx(b)->Get();
		QJsonObject o = FxToJson(p);
		o["gainDb"] = DbFromLin(p.trim);
		if (auto e = myobs::aec::FindBus(b)) /* echo cancellation of the bus (the return to the guests) */
			o["aec"] = AecToJson(e->Get());
		all.append(o);
	}
	QSettings().setValue("mixer/busFx", QJsonDocument(all).toJson(QJsonDocument::Compact));
}
inline void RestoreBusFx(myobs::AudioBus &a)
{
	const QJsonArray all = QJsonDocument::fromJson(QSettings().value("mixer/busFx").toByteArray()).array();
	for (int b = 0; b < myobs::kMaxBuses; b++) {
		myobs::fx::Params p;
		if (b < all.size()) {
			const QJsonObject o = all[b].toObject();
			FxFromJson(o, p);
			p.trim = LinFromDb(o["gainDb"].toDouble(0.0));
			if (o.contains("aec")) { /* echo cancellation of the bus */
				myobs::aec::Settings s;
				AecFromJson(o["aec"].toObject(), s);
				myobs::aec::ForBus(b)->Set(s);
			}
		}
		a.BusFx(b)->Set(p);
		a.BusFx(b)->SetTrim(p.trim);
	}
}

/* ---- echo cancellation of an input (aec.hpp) ---- */

inline QJsonObject AecToJson(const myobs::aec::Settings &s)
{
	return QJsonObject{{"on", s.on}, {"reference", QString::fromStdString(s.ref)},
			   {"strength", QString::fromLatin1(myobs::aec::StrengthKey(s.strength))}, {"referenceDelayMs", s.refDelayMs}};
}
inline void AecFromJson(const QJsonObject &o, myobs::aec::Settings &s)
{
	s.on = o["on"].toBool(false);
	s.ref = o["reference"].toString(QString::fromLatin1(myobs::aec::kCallsRef)).toStdString();
	myobs::aec::StrengthFromKey(o["strength"].toString("normal").toLatin1().constData(), s.strength);
	s.refDelayMs = o["referenceDelayMs"].toDouble(0.0);
	s.Clamp();
}

/* ---- per-input extras: to / from the saved input ---- */

inline QJsonObject InputToJson(myobs::AudioBus &a, obs_source_t *src)
{
	QJsonObject o;
	o["trimDb"] = DbFromLin(a.Trim(src));
	o["balance"] = (double)a.Balance(src);
	QJsonArray sends;
	for (int b = 0; b < myobs::kMaxBuses; b++)
		sends.append(DbFromLin(a.SendLevel(src, b)));
	o["sendsDb"] = sends;
	o["delayMs"] = (double)myobs::InputSoundDelayNs(src) / 1e6; /* the operator's delay, not the AI key's */
	if (auto c = myobs::fx::FindInputChain(src))
		o["fx"] = FxToJson(c->Get());
	if (auto e = myobs::aec::FindInput(src)) { /* echo cancellation (aec.hpp), when set */
		const myobs::aec::Settings s = e->Get();
		if (s.on || s.ref != myobs::aec::kCallsRef || s.strength != myobs::aec::Strength::Normal || s.refDelayMs != 0.0)
			o["aec"] = AecToJson(s);
	}
	return o;
}

inline void InputFromJson(myobs::AudioBus &a, obs_source_t *src, const QJsonObject &o)
{
	if (o.isEmpty() || !src)
		return;
	a.SetTrim(src, LinFromDb(o["trimDb"].toDouble(0.0)));
	a.SetBalance(src, (float)o["balance"].toDouble(0.0));
	const QJsonArray sends = o["sendsDb"].toArray();
	for (int b = 0; b < myobs::kMaxBuses && b < sends.size(); b++)
		a.SetSendLevel(src, b, LinFromDb(sends[b].toDouble(0.0)));
	myobs::SetInputSoundDelayNs(src, (int64_t)(o["delayMs"].toDouble(0.0) * 1e6));
	if (o.contains("fx") || o.contains("effects")) {
		auto c = myobs::fx::InputChain(src);
		myobs::fx::Params p = c->Get();
		if (o.contains("fx"))
			FxFromJson(o["fx"].toObject(), p);
		else
			FxFromLegacy(o["effects"].toObject(), p);
		c->Set(p); /* the gain was set just above */
	}
	if (o.contains("aec")) {
		myobs::fx::InputChain(src); /* its registry forgets the canceller when the input goes away */
		auto e = myobs::aec::ForInput(src);
		myobs::aec::Settings s = e->Get();
		AecFromJson(o["aec"].toObject(), s);
		e->Set(s);
	}
}

} // namespace sound
