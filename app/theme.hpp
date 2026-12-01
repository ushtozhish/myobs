/* One dark look for the whole program and Russian texts of Qt's own buttons.
 *
 * Every window that has no style of its own (message boxes, input and colour dialogs, the trigger
 * editor, context menus, scroll bars) takes the dark palette on the Fusion style, so nothing is
 * light in a dark studio. Qt's standard buttons and menus (OK / Cancel / Yes / No, copy / paste)
 * come in Russian without shipping Qt's translation files. */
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

/* Qt's own texts in Russian (standard buttons, text field menus, the colour dialog) */
class RussianQt : public QTranslator {
public:
	bool isEmpty() const override { return false; }
	QString translate(const char *, const char *source, const char * = nullptr, int = -1) const override
	{
		static const QHash<QString, QString> t = {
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
		auto it = t.constFind(QString::fromUtf8(source));
		return it == t.constEnd() ? QString() : it.value();
	}
};

inline void InstallRussian(QApplication &app)
{
	static RussianQt tr;
	app.installTranslator(&tr);
}

} // namespace theme
