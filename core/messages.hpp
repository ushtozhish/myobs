/* Texts of the engine part that the operator reads (errors, states, encoder presets, commands).
 *
 * They are English; the program translates them when it shows them (app/i18n.hpp, TrCore) with the
 * Qt Linguist files in app/translations. QT_TRANSLATE_NOOP marks them for lupdate and does nothing
 * else here (core does not use Qt). Messages with a value inside are templates from this list, filled
 * with Fill(); the program finds the template again by its shape and translates the parts. */
#pragma once

#include <string>

#ifndef QT_TRANSLATE_NOOP
#define QT_TRANSLATE_NOOP(scope, x) x
#endif

namespace myobs {

inline constexpr const char *kMsgPortBusy = QT_TRANSLATE_NOOP("Core", "port %1 is used by another program");
inline constexpr const char *kMsgAtCharacter = QT_TRANSLATE_NOOP("Core", "%1 (character %2)");
inline constexpr const char *kMsgExpectedChar = QT_TRANSLATE_NOOP("Core", "expected the character %1");
inline constexpr const char *kMsgOutputError = QT_TRANSLATE_NOOP("Core", "output error (%1)");
inline constexpr const char *kMsgEncoderUnavailable = QT_TRANSLATE_NOOP("Core", "video encoder %1 is unavailable");
inline constexpr const char *kMsgOutputUnavailable = QT_TRANSLATE_NOOP("Core", "output %1 is unavailable");
inline constexpr const char *kMsgOutputNotStarted = QT_TRANSLATE_NOOP("Core", "the output did not start: %1");

inline constexpr const char *kMessageTemplates[] = {kMsgPortBusy,	    kMsgAtCharacter,	   kMsgExpectedChar,
						    kMsgOutputError,	    kMsgEncoderUnavailable, kMsgOutputUnavailable,
						    kMsgOutputNotStarted};

/* "%1".."%9" of a template replaced by the values */
inline std::string Fill(const char *tmpl, const std::string &a1, const std::string &a2 = std::string())
{
	std::string out;
	for (const char *p = tmpl; *p; p++) {
		if (p[0] == '%' && (p[1] == '1' || p[1] == '2')) {
			out += p[1] == '1' ? a1 : a2;
			p++;
		} else {
			out += *p;
		}
	}
	return out;
}

} // namespace myobs
