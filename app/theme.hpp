/* One dark look for the whole program and Qt's own button texts in the interface language.
 *
 * Every window that has no style of its own (message boxes, input and colour dialogs, the trigger
 * editor, context menus, scroll bars) takes the dark palette on the Fusion style, so nothing is
 * light in a dark studio. Qt's standard buttons and menus (OK / Cancel / Yes / No, copy / paste)
 * come in Russian or Kazakh even without Qt's translation files. */
#pragma once

#include <QApplication>
#include <QHash>
#include <QPalette>
#include <QStyleFactory>
#include <QTranslator>

namespace theme {

inline void ApplyDark(QApplication &app)
{
	if (QStyle *fusion = QStyleFactory::create("Fusion"))
		QApplication::setStyle(fusion);
	QPalette p;
	const QColor window("#1b1d21"), base("#15171a"), text("#d8dade"), button("#22252a"), dim("#6b7079");
	p.setColor(QPalette::Window, window);
	p.setColor(QPalette::WindowText, text);
	p.setColor(QPalette::Base, base);
	p.setColor(QPalette::AlternateBase, QColor("#1d2024"));
	p.setColor(QPalette::ToolTipBase, QColor("#22252a"));
	p.setColor(QPalette::ToolTipText, QColor("#e4e6ea"));
	p.setColor(QPalette::PlaceholderText, dim);
	p.setColor(QPalette::Text, text);
	p.setColor(QPalette::Button, button);
	p.setColor(QPalette::ButtonText, text);
	p.setColor(QPalette::BrightText, QColor("#ff5a4f"));
	p.setColor(QPalette::Light, QColor("#3a3f47"));
	p.setColor(QPalette::Midlight, QColor("#2c3036"));
	p.setColor(QPalette::Mid, QColor("#2a2e34"));
	p.setColor(QPalette::Dark, QColor("#101114"));
	p.setColor(QPalette::Shadow, QColor("#000000"));
	p.setColor(QPalette::Highlight, QColor("#a8561a"));
	p.setColor(QPalette::HighlightedText, QColor("#ffffff"));
	p.setColor(QPalette::Link, QColor("#5aa9ff"));
	p.setColor(QPalette::LinkVisited, QColor("#8fb8e8"));
	for (QPalette::ColorRole r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
		p.setColor(QPalette::Disabled, r, QColor("#5a5f67"));
	p.setColor(QPalette::Disabled, QPalette::Button, QColor("#1d2024"));
	QApplication::setPalette(p);
	app.setStyleSheet("QToolTip { color: #e4e6ea; background: #22252a; border: 1px solid #3a3f47; padding: 3px; }");
}

/* Qt's own texts (standard buttons, text field menus, the colour dialog, key names) in the interface
 * language - the operator's Russian words, and Kazakh, which Qt does not ship. Asked before Qt's own
 * qtbase_xx.qm (i18n.hpp), whatever the context. */
class QtTexts : public QTranslator {
public:
	explicit QtTexts(QString code) : code_(std::move(code)) {}
	bool isEmpty() const override { return false; }
	QString translate(const char *context, const char *source, const char * = nullptr, int = -1) const override
	{
		if (!context || context[0] != 'Q') /* Qt's classes only; MyOBS's own texts are in its .qm */
			return QString();
		static const QHash<QString, QString> ru = {
			{"OK", "OK"},
			{"&OK", "OK"},
			{"Cancel", "Отмена"},
			{"&Cancel", "Отмена"},
			{"Close", "Закрыть"},
			{"&Close", "Закрыть"},
			{"Yes", "Да"},
			{"&Yes", "Да"},
			{"No", "Нет"},
			{"&No", "Нет"},
			{"Yes to &All", "Да для всех"},
			{"N&o to All", "Нет для всех"},
			{"Apply", "Применить"},
			{"Save", "Сохранить"},
			{"&Save", "Сохранить"},
			{"Save All", "Сохранить все"},
			{"Open", "Открыть"},
			{"&Open", "Открыть"},
			{"Discard", "Не сохранять"},
			{"Don't Save", "Не сохранять"},
			{"Abort", "Прервать"},
			{"Retry", "Повторить"},
			{"Ignore", "Пропустить"},
			{"Help", "Справка"},
			{"Reset", "Сбросить"},
			{"Restore Defaults", "По умолчанию"},
			{"Show Details...", "Подробнее…"},
			{"Hide Details...", "Скрыть подробности"},
			{"&Undo", "Отменить"},
			{"&Redo", "Повторить"},
			{"Cu&t", "Вырезать"},
			{"&Copy", "Копировать"},
			{"&Paste", "Вставить"},
			{"Delete", "Удалить"},
			{"Select All", "Выделить всё"},
			{"&Step up", "Больше"},
			{"Step &down", "Меньше"},
			{"Select Color", "Цвет"},
			{"&Basic colors", "Основные цвета"},
			{"&Custom colors", "Свои цвета"},
			{"Cu&stom colors", "Свои цвета"},
			{"&Add to Custom Colors", "Добавить в свои цвета"},
			{"&Pick Screen Color", "Взять цвет с экрана"},
			{"Hu&e:", "Тон:"},
			{"&Sat:", "Насыщ.:"},
			{"&Val:", "Ярк.:"},
			{"&Red:", "Красный:"},
			{"&Green:", "Зелёный:"},
			{"Bl&ue:", "Синий:"},
			{"A&lpha channel:", "Прозрачность:"},
			{"&HTML:", "HTML:"},
			{"Press shortcut", "Нажмите клавишу"},
			{"Space", "Пробел"},
			{"Return", "Enter"},
		};
		static const QHash<QString, QString> kk = {
			{"OK", "OK"},
			{"&OK", "OK"},
			{"Cancel", "Болдырмау"},
			{"&Cancel", "Болдырмау"},
			{"Close", "Жабу"},
			{"&Close", "Жабу"},
			{"Yes", "Иә"},
			{"&Yes", "Иә"},
			{"No", "Жоқ"},
			{"&No", "Жоқ"},
			{"Yes to &All", "Барлығына иә"},
			{"N&o to All", "Барлығына жоқ"},
			{"Apply", "Қолдану"},
			{"Save", "Сақтау"},
			{"&Save", "Сақтау"},
			{"Save All", "Барлығын сақтау"},
			{"Open", "Ашу"},
			{"&Open", "Ашу"},
			{"Discard", "Сақтамау"},
			{"Don't Save", "Сақтамау"},
			{"Abort", "Тоқтату"},
			{"Retry", "Қайталау"},
			{"Ignore", "Өткізіп жіберу"},
			{"Help", "Анықтама"},
			{"Reset", "Тастау"},
			{"Restore Defaults", "Әдепкі"},
			{"Show Details...", "Толығырақ…"},
			{"Hide Details...", "Толығырақты жасыру"},
			{"&Undo", "Болдырмау"},
			{"&Redo", "Қайталау"},
			{"Cu&t", "Қию"},
			{"&Copy", "Көшіру"},
			{"&Paste", "Қою"},
			{"Delete", "Жою"},
			{"Select All", "Барлығын таңдау"},
			{"&Step up", "Көбірек"},
			{"Step &down", "Азырақ"},
			{"Select Color", "Түс"},
			{"&Basic colors", "Негізгі түстер"},
			{"&Custom colors", "Өз түстерім"},
			{"Cu&stom colors", "Өз түстерім"},
			{"&Add to Custom Colors", "Өз түстеріме қосу"},
			{"&Pick Screen Color", "Экраннан түс алу"},
			{"Hu&e:", "Реңк:"},
			{"&Sat:", "Қанық.:"},
			{"&Val:", "Жарық.:"},
			{"&Red:", "Қызыл:"},
			{"&Green:", "Жасыл:"},
			{"Bl&ue:", "Көк:"},
			{"A&lpha channel:", "Мөлдірлік:"},
			{"&HTML:", "HTML:"},
			{"Press shortcut", "Пернені басыңыз"},
			{"Space", "Бос орын"},
			{"Return", "Enter"},
		};
		const QHash<QString, QString> &t = code_ == "kk" ? kk : ru;
		auto it = t.constFind(QString::fromUtf8(source));
		return it == t.constEnd() ? QString() : it.value();
	}

private:
	QString code_;
};

/* for i18n::Install: Russian and Kazakh get the table, English keeps Qt's own texts */
inline void InstallQtTexts(QCoreApplication &app, const QString &code)
{
	if (code != "ru" && code != "kk")
		return;
	static QtTexts tr(code);
	app.installTranslator(&tr);
}

} // namespace theme
