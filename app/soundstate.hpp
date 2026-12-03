/* MyOBS sound settings of this computer and the per-input sound extras (vMix-like).
 *
 * Headphones (the monitoring device): device, level, source while nothing is soloed (Мастер, a bus or
 * nothing), solo mode AFL / PFL; the CUT ramp of automix. Kept in the settings of the computer
 * (mixer/…, audio/cutRampMs): headphones belong to the operator's desk, not to the show.
 * Input extras (saved with each input, "sound" object): trim, balance, send level per bus, delay
 * (lip-sync, the source's sync offset) and effects - libobs filters of obs-filters (noise gate,
 * compressor, 3-band EQ, limiter) added to the input under fixed names. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "audiobus.hpp"
#include "switcher.hpp"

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
/* «PFL» buttons: PFL (before the fader and «Звук», default) or AFL (after them). A new key: 0.10 kept
 * AFL as the default under "mixer/soloMode" - every computer starts on PFL now. */
inline bool SoloAfl()
{
	return QSettings().value("mixer/listenMode", "pfl").toString() == "afl";
}
inline void SetSoloAfl(bool afl)
{
	QSettings().setValue("mixer/listenMode", afl ? "afl" : "pfl");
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

/* ---- effects (obs-filters) ---- */

struct Effect {
	const char *key;    /* "gate" - the command word and the saved key */
	const char *filter; /* libobs filter id */
	const char *name;   /* English, translatable (context "Sound") */
};
inline const std::vector<Effect> &Effects()
{
	static const std::vector<Effect> list = {
		{"gate", "noise_gate_filter", QT_TRANSLATE_NOOP("Sound", "Noise gate")},
		{"compressor", "compressor_filter", QT_TRANSLATE_NOOP("Sound", "Compressor")},
		{"eq", "basic_eq_filter", QT_TRANSLATE_NOOP("Sound", "3-band EQ")},
		{"limiter", "limiter_filter", QT_TRANSLATE_NOOP("Sound", "Limiter")},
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
inline QString FilterName(const Effect &e)
{
	return QString("MyOBS ") + e.key;
}
/* the input's filter of this effect (a new reference) or null */
inline obs_source_t *EffectFilter(obs_source_t *src, const Effect &e)
{
	/* a clip's effects sit on its effects host (the router passes the clip's own sound through it) */
	obs_source_t *host = myobs::EffectsHost(src);
	return host ? obs_source_get_filter_by_name(host, FilterName(e).toUtf8().constData()) : nullptr;
}
inline bool EffectOn(obs_source_t *src, const Effect &e)
{
	OBSSourceAutoRelease f = EffectFilter(src, e);
	return f && obs_source_enabled(f);
}
/* on: the filter is created when first needed (default settings), then only enabled / disabled */
inline bool SetEffect(obs_source_t *src, const Effect &e, bool on, obs_data_t *settings = nullptr)
{
	if (!src)
		return false;
	OBSSourceAutoRelease f = EffectFilter(src, e);
	if (!f) {
		if (!on && !settings)
			return true;
		f = obs_source_create_private(e.filter, FilterName(e).toUtf8().constData(), settings);
		if (!f)
			return false;
		obs_source_filter_add(myobs::EffectsHost(src), f);
	} else if (settings) {
		obs_source_update(f, settings);
	}
	obs_source_set_enabled(f, on);
	return true;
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
	o["delayMs"] = (double)obs_source_get_sync_offset(src) / 1e6;
	QJsonObject fx;
	for (const Effect &e : Effects()) {
		OBSSourceAutoRelease f = EffectFilter(src, e);
		if (!f)
			continue;
		OBSDataAutoRelease s = obs_source_get_settings(f);
		QJsonObject one;
		one["on"] = obs_source_enabled(f);
		one["settings"] = QJsonDocument::fromJson(QByteArray(obs_data_get_json(s))).object();
		fx[e.key] = one;
	}
	o["effects"] = fx;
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
	obs_source_set_sync_offset(src, (int64_t)(o["delayMs"].toDouble(0.0) * 1e6));
	const QJsonObject fx = o["effects"].toObject();
	for (const Effect &e : Effects()) {
		if (!fx.contains(e.key))
			continue;
		const QJsonObject one = fx[e.key].toObject();
		const QByteArray json = QJsonDocument(one["settings"].toObject()).toJson(QJsonDocument::Compact);
		OBSDataAutoRelease s = obs_data_create_from_json(json.constData());
		SetEffect(src, e, one["on"].toBool(false), s);
	}
}

} // namespace sound
