/* Switching buttons act when the mouse button goes down (as a hardware switcher's key), not when it
 * comes up again inside the button: a click that ends a little off the button, or a quick second
 * click, is never lost. They take no keyboard focus, so Space / Enter stay the switcher's hot keys. */
#pragma once

#include <QAbstractButton>

#include <functional>
#include <utility>

namespace pressbtn {

inline void OnPress(QAbstractButton *b, std::function<void()> action)
{
	b->setFocusPolicy(Qt::NoFocus);
	b->setAutoRepeat(false);
	QObject::connect(b, &QAbstractButton::pressed, b, [action = std::move(action)]() { action(); });
}

} // namespace pressbtn
