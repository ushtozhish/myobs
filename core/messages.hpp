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

/* .cube LUT files (colour correction) */
inline constexpr const char *kMsgLutCannotRead = QT_TRANSLATE_NOOP("Core", "cannot open the file %1");
inline constexpr const char *kMsgLutTooLarge = QT_TRANSLATE_NOOP("Core", "the file is too large for a LUT (%1 MB)");
inline constexpr const char *kMsgLutNotText = QT_TRANSLATE_NOOP("Core", "not a text .cube file");
inline constexpr const char *kMsgLutBadLine = QT_TRANSLATE_NOOP("Core", "line %1 is not understood: «%2»");
inline constexpr const char *kMsgLutNotFinite = QT_TRANSLATE_NOOP("Core", "line %1: a value is not a number");
inline constexpr const char *kMsgLutNoSize = QT_TRANSLATE_NOOP("Core", "no LUT_1D_SIZE or LUT_3D_SIZE line: not a .cube LUT");
inline constexpr const char *kMsgLutSize = QT_TRANSLATE_NOOP("Core", "LUT size %1 is not supported (3D: 2..129, 1D: 2..65536)");
inline constexpr const char *kMsgLutCount = QT_TRANSLATE_NOOP("Core", "the LUT must have %1 entries, the file has %2");
inline constexpr const char *kMsgLutDomain = QT_TRANSLATE_NOOP("Core", "DOMAIN_MAX / INPUT_RANGE must be above the minimum");

inline constexpr const char *kMessageTemplates[] = {kMsgPortBusy,	    kMsgAtCharacter,	   kMsgExpectedChar,
						    kMsgOutputError,	    kMsgEncoderUnavailable, kMsgOutputUnavailable,
						    kMsgOutputNotStarted,   kMsgLutCannotRead,	   kMsgLutTooLarge,
						    kMsgLutBadLine,	    kMsgLutNotFinite,	   kMsgLutSize,
						    kMsgLutCount};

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
