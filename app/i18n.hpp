/* Interface language: English (the default of a new install), Russian, Kazakh.
 *
 * Every text the operator reads is written in English in the code and goes through
 * TR("Context", "English text") = QCoreApplication::translate. lupdate knows TR as an alias of
 * translate (app/CMakeLists.txt: -tr-function-alias translate+=TR), so the Qt Linguist files
 * app/translations/myobs_ru.ts and myobs_kk.ts are updated with the update_translations target.
 * Texts of the engine part (core/) and of our plugins are English too, marked with
 * QT_TRANSLATE_NOOP("Core" / "Commands" / "Plugins", ...), and translated here when shown (TrCore).
 *
 * The language is chosen in Settings → Interface and applies after a restart. A computer that already
 * has MyOBS settings from the Russian-only versions (0.9.0 and older) keeps Russian. */
#pragma once

#include <QCoreApplication>
#include <QLibraryInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QStringList>
#include <QTranslator>

#include <string>
#include <vector>

inline QString TR(const char *context, const char *source, const char *disambiguation = nullptr, int n = -1)
{
	return QCoreApplication::translate(context, source, disambiguation, n);
}

namespace i18n {

struct Language {
	const char *code;      /* "en", "ru", "kk" */
	const char *name;      /* in its own language, for the selector */
	const char *obsLocale; /* the engine's locale (texts of OBS modules) */
};

inline const std::vector<Language> &Languages()
{
	static const std::vector<Language> l = {
		{"en", "English", "en-US"},
		{"ru", "Русский", "ru-RU"},
		{"kk", "Қазақша", "kk-KZ"},
	};
	return l;
}

inline bool Known(const QString &code)
{
	for (const Language &l : Languages())
		if (code == QLatin1String(l.code))
			return true;
	return false;
}

/* the language this start runs in */
inline QString &Current()
{
	static QString code = "en";
	return code;
}

inline const char *ObsLocale()
{
	for (const Language &l : Languages())
		if (Current() == QLatin1String(l.code))
			return l.obsLocale;
	return "en-US";
}

/* the saved choice; with none, a settings store left by the Russian-only versions means Russian */
inline QString Saved()
{
	QSettings s;
	QString code = s.value("ui/language").toString();
	if (!Known(code)) {
		code = s.allKeys().isEmpty() ? "en" : "ru";
		s.setValue("ui/language", code);
	}
	return code;
}

inline void Save(const QString &code)
{
	if (Known(code))
		QSettings().setValue("ui/language", code);
}

/* Loads MyOBS's own translation (built into the program from app/translations/*.ts) and Qt's own
 * (qtbase_xx.qm, dialog buttons and key names) when the program ships it. `qtTexts` installs the
 * fallback table of Qt texts (theme.hpp) - installed last, it is asked first. */
template<class QtTexts> inline void Install(QCoreApplication &app, const QString &requested, QtTexts qtTexts)
{
	const QString code = Known(requested) ? requested : Saved();
	Current() = code;
	if (code == "en")
		return;
	const QString exeDir = QCoreApplication::applicationDirPath();
	static QTranslator qt, mine;
	for (const QString &dir : {exeDir + "/translations", QLibraryInfo::path(QLibraryInfo::TranslationsPath)})
		if (qt.load("qtbase_" + code, dir)) {
			app.installTranslator(&qt);
			break;
		}
	if (mine.load(":/i18n/myobs_" + code) || mine.load("myobs_" + code, exeDir + "/translations"))
		app.installTranslator(&mine);
	qtTexts(app, code);
}

/* A text of the engine part or of a plugin (English, maybe built from a template such as
 * "port %1 is used by another program") in the interface language. */
inline QString TrCore(const QString &text, const char *context = "Core");

namespace detail {
/* the templates with %1.. that core/ fills (core/messages.hpp) */
inline const QStringList &Templates();
} // namespace detail

inline QString TrCore(const QString &text, const char *context)
{
	if (text.isEmpty())
		return text;
	const QByteArray utf8 = text.toUtf8();
	const QString direct = QCoreApplication::translate(context, utf8.constData());
	if (direct != text || Current() == "en")
		return direct;
	for (const QString &t : detail::Templates()) {
		QString pattern = QRegularExpression::escape(t);
		pattern.replace(QRegularExpression("%(\\d)"), "(.+?)");
		const QRegularExpressionMatch m = QRegularExpression("^" + pattern + "$").match(text);
		if (!m.hasMatch())
			continue;
		const QByteArray tu = t.toUtf8();
		QString out = QCoreApplication::translate("Core", tu.constData());
		for (int i = 1; i <= m.lastCapturedIndex(); i++)
			out = out.arg(TrCore(m.captured(i), context));
		return out;
	}
	return text;
}

inline QString TrCore(const std::string &text, const char *context = "Core")
{
	return TrCore(QString::fromStdString(text), context);
}

} // namespace i18n

#include "messages.hpp"

inline const QStringList &i18n::detail::Templates()
{
	static const QStringList t = []() {
		QStringList l;
		for (const char *m : myobs::kMessageTemplates)
			l << QString::fromUtf8(m);
		return l;
	}();
	return t;
}
