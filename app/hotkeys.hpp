/* Hot keys like vMix: a table of bindings «key → function with its parameters».
 *
 * A binding is a key (with Ctrl / Shift / Alt, numeric keypad keys apart: «Num+1») and a command line
 * of the command bus (core/commands.hpp), e.g. «program 3», «overlay 2 toggle», «volume 4 -10 2». Every
 * command of the catalogue can be bound - also the ones other parts of the program add later; the
 * dialog builds its fields from the command's typed parameters (input, duration, bus, channel, screen,
 * device, on/off/toggle...). One function per key.
 *
 * Kept on this computer (QSettings «hotkeys/bindings», JSON); the keys of the versions before 0.10
 * («hotkeys/<id>») become bindings at the first start. Export / import as a .json file. */
#pragma once

#include "i18n.hpp"

#include "appconfig.hpp"
#include "audiowidgets.hpp"
#include "commands.hpp"
#include "devices.hpp"
#include "editkeys.hpp"
#include "osc_ui.hpp"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace hotkeys {

struct Binding {
	QKeySequence key;
	QString line; /* command line: "program 3" */
};

/* input names for the input pickers ("1 · Камера"), set by the main window */
inline std::function<QStringList()> &InputNames()
{
	static std::function<QStringList()> f;
	return f;
}

inline QString KeyText(const QKeySequence &k)
{
	return k.toString(QKeySequence::NativeText);
}

/* ---- storage ---- */

/* the keys of the versions before: id -> command line */
inline QString LegacyLine(const QString &id)
{
	if (id == "cut" || id == "fade" || id == "merge")
		return id;
	if (id == "stinger1")
		return "stinger 1";
	if (id == "stinger2")
		return "stinger 2";
	if (id == "record")
		return "record/toggle";
	if (id == "stream")
		return "stream/toggle";
	if (id == "screensOff")
		return "screens/off";
	if (id.startsWith("screen") && id.size() == 7)
		return "screen/send " + id.mid(6);
	if (id.startsWith("preview"))
		return "preview " + id.mid(7);
	if (id.startsWith("program"))
		return "program " + id.mid(7);
	return {};
}

/* the editing keys of the Preview clip (core/editkeys.hpp: J / K / L, arrows, I / O, Home / End) - added only
 * where neither the key nor the command is taken yet; true if any was added */
inline bool AddEditKeys(std::vector<Binding> &l)
{
	bool added = false;
	for (const myobs::editkeys::Key &e : myobs::editkeys::Defaults()) {
		const QKeySequence k(QString::fromLatin1(e.key), QKeySequence::PortableText);
		const QString line = QString::fromLatin1(e.command);
		const bool used = std::any_of(l.begin(), l.end(), [&](const Binding &b) { return b.key == k || b.line == line; });
		if (!used && !k.isEmpty()) {
			l.push_back({k, line});
			added = true;
		}
	}
	return added;
}

/* 0.12: Space is play / pause of the Preview clip, CUT moves to Ctrl+Space (if that key is free; otherwise CUT
 * keeps no key and Settings → Hotkeys shows it). Only the stored «Space → cut» of before is moved - a Space the
 * user bound to something else stays theirs. true if anything changed. */
inline bool MoveSpaceFromCut(std::vector<Binding> &l)
{
	const QKeySequence space(Qt::Key_Space), ctrlSpace(Qt::CTRL | Qt::Key_Space);
	bool changed = false;
	for (size_t i = 0; i < l.size(); i++)
		if (l[i].key == space && l[i].line == "cut") {
			const bool taken = std::any_of(l.begin(), l.end(), [&](const Binding &b) { return b.key == ctrlSpace; });
			if (taken)
				l.erase(l.begin() + (long)i);
			else
				l[i].key = ctrlSpace;
			changed = true;
			break;
		}
	return changed;
}

inline std::vector<Binding> Defaults()
{
	std::vector<Binding> l;
	for (const appcfg::HotkeyDef &h : appcfg::Hotkeys())
		if (!h.def.isEmpty())
			l.push_back({h.def, LegacyLine(h.id)});
	AddEditKeys(l);
	return l;
}

inline std::vector<Binding> FromJson(const QJsonArray &a)
{
	std::vector<Binding> l;
	for (const QJsonValue &v : a) {
		const QJsonObject o = v.toObject();
		const QKeySequence k(o.value("key").toString(), QKeySequence::PortableText);
		const QString line = o.value("command").toString().trimmed();
		if (!k.isEmpty() && !line.isEmpty())
			l.push_back({k, line});
	}
	return l;
}

inline QJsonArray ToJson(const std::vector<Binding> &l)
{
	QJsonArray a;
	for (const Binding &b : l)
		a.append(QJsonObject{{"key", b.key.toString(QKeySequence::PortableText)}, {"command", b.line}});
	return a;
}

inline void Save(const std::vector<Binding> &l)
{
	QSettings().setValue("hotkeys/bindings", QString::fromUtf8(QJsonDocument(ToJson(l)).toJson(QJsonDocument::Compact)));
}

/* called after a binding was changed outside Settings (a studio's angle button): the main window reloads its keys */
inline std::function<void()> &ChangedHook()
{
	static std::function<void()> f;
	return f;
}

std::vector<Binding> Load();

/* the key of a command line ("" none) */
inline QKeySequence KeyOf(const QString &line)
{
	for (const Binding &b : Load())
		if (b.line == line)
			return b.key;
	return QKeySequence();
}

/* bind a key to a command line: the key's and the line's old bindings go; an empty key only unbinds the line */
inline void Bind(const QKeySequence &key, const QString &line)
{
	std::vector<Binding> l = Load();
	l.erase(std::remove_if(l.begin(), l.end(), [&](const Binding &b) { return b.line == line || (!key.isEmpty() && b.key == key); }), l.end());
	if (!key.isEmpty())
		l.push_back({key, line});
	Save(l);
	if (ChangedHook())
		ChangedHook()();
}

inline std::vector<Binding> Load()
{
	QSettings s;
	if (s.contains("hotkeys/bindings")) {
		std::vector<Binding> l = FromJson(QJsonDocument::fromJson(s.value("hotkeys/bindings").toString().toUtf8()).array());
		if (!s.value("hotkeys/screenKeysAdded", false).toBool()) {
			/* 0.10+: Alt+1..4 = Preview to screen 1..4, added once - only where the key and the command are free */
			s.setValue("hotkeys/screenKeysAdded", true);
			bool added = false;
			for (int i = 1; i <= 4; i++) {
				const QKeySequence k(QKeyCombination(Qt::AltModifier, Qt::Key(Qt::Key_0 + i)));
				const QString line = QString("screen/send %1").arg(i);
				const bool used = std::any_of(l.begin(), l.end(), [&](const Binding &b) { return b.key == k || b.line == line; });
				if (!used) {
					l.push_back({k, line});
					added = true;
				}
			}
			if (added)
				Save(l);
		}
		if (!s.value("hotkeys/clipKeysAdded", false).toBool()) { /* 0.11.2+: the Preview clip editing keys, once */
			s.setValue("hotkeys/clipKeysAdded", true);
			if (AddEditKeys(l))
				Save(l);
		}
		if (!s.value("hotkeys/spaceIsClip", false).toBool()) { /* 0.12: Space = clip play / pause, CUT = Ctrl+Space, once */
			s.setValue("hotkeys/spaceIsClip", true);
			const bool moved = MoveSpaceFromCut(l);
			if (AddEditKeys(l) || moved)
				Save(l);
		}
		return l;
	}
	/* first start of this version: the keys set before (or their defaults) become bindings */
	std::vector<Binding> l;
	for (const appcfg::HotkeyDef &h : appcfg::Hotkeys()) {
		const QKeySequence k = appcfg::Hotkey(h.id);
		const QString line = LegacyLine(h.id);
		if (!k.isEmpty() && !line.isEmpty())
			l.push_back({k, line});
	}
	MoveSpaceFromCut(l); /* a «hotkeys/cut» of before 0.10 may still say Space */
	AddEditKeys(l);
	s.setValue("hotkeys/clipKeysAdded", true);
	s.setValue("hotkeys/spaceIsClip", true);
	Save(l);
	return l;
}

/* the key of a command line ("cut"), for the menus; empty if none */
inline QKeySequence KeyFor(const QString &line)
{
	for (const Binding &b : Load())
		if (b.line == line)
			return b.key;
	return {};
}

inline bool ExportFile(const std::vector<Binding> &l, const QString &path)
{
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
		return false;
	f.write(QJsonDocument(QJsonObject{{"myobsHotkeys", 1}, {"bindings", ToJson(l)}}).toJson(QJsonDocument::Indented));
	return true;
}

inline bool ImportFile(const QString &path, std::vector<Binding> &out)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
		return false;
	const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
	if (!o.contains("bindings"))
		return false;
	out = FromJson(o.value("bindings").toArray());
	return true;
}

/* ---- texts ---- */

inline QString CommandName(const myobs::CommandDef &d)
{
	return d.display.empty() ? QString::fromStdString(d.name) : TR("Commands", d.display.c_str());
}

/* «Input to air (CUT) · input 3», «Overlay · channel 2, toggle» */
inline QString Describe(const QString &line, QString *function = nullptr, QString *params = nullptr)
{
	std::string name;
	myobs::CommandArgs args;
	myobs::CommandBus::Parse(line.toStdString(), name, args);
	const myobs::CommandDef *d = myobs::FindCommandDef(name);
	const QString fn = d ? CommandName(*d) : QString::fromStdString(name);
	QStringList parts;
	for (size_t i = 0; i < args.size(); i++) {
		QString v = QString::fromStdString(args[i].text);
		if (d && i < d->params.size()) {
			const myobs::CommandParam &p = d->params[i];
			if (p.type == myobs::CommandParamType::Input && args[i].isNumber && InputNames()) {
				const QStringList names = InputNames()();
				const int n = (int)args[i].number;
				if (n >= 1 && n <= names.size())
					v = names[n - 1];
			}
			if (p.type == myobs::CommandParamType::Ms)
				v = TR("Hotkeys", "%1 ms").arg(v);
			else if (p.type == myobs::CommandParamType::Seconds)
				v = TR("Hotkeys", "over %1 s").arg(v);
			else if (p.type == myobs::CommandParamType::Db)
				v = TR("Hotkeys", "%1 dB").arg(v);
			else if (p.type == myobs::CommandParamType::OnOff)
				v = v == "on" || v == "1" ? TR("Hotkeys", "on") : v == "off" || v == "0" ? TR("Hotkeys", "off") : TR("Hotkeys", "toggle");
			else {
				if (p.type == myobs::CommandParamType::Choice) /* «show» -> «показать», as in the picker's list */
					for (const std::string &ch : p.choices)
						if (QString::fromStdString(ch).compare(v, Qt::CaseInsensitive) == 0) {
							v = TR("Commands", ch.c_str());
							break;
						}
				v = TR("Commands", p.name.c_str()) + " " + v;
			}
		}
		parts << v;
	}
	if (function)
		*function = fn;
	if (params)
		*params = parts.join(", ");
	return parts.isEmpty() ? fn : fn + "  ·  " + parts.join(", ");
}

/* ---- key capture: click, then press the key (with Ctrl / Shift / Alt; numeric keypad apart) ---- */

class KeyCapture : public QPushButton {
public:
	explicit KeyCapture(QWidget *parent) : QPushButton(parent)
	{
		setCheckable(true);
		setAutoDefault(false);
		setMinimumWidth(220);
		connect(this, &QPushButton::toggled, this, [this](bool on) {
			if (on)
				grabKeyboard();
			else
				releaseKeyboard();
			UpdateText();
		});
		UpdateText();
	}

	void SetKey(const QKeySequence &k)
	{
		key_ = k;
		UpdateText();
		if (onChanged)
			onChanged();
	}
	QKeySequence Key() const { return key_; }
	std::function<void()> onChanged;

protected:
	bool event(QEvent *e) override
	{
		/* while capturing, every key is ours (Tab, Esc and the dialog's Enter too) */
		if (isChecked() && (e->type() == QEvent::ShortcutOverride || e->type() == QEvent::KeyPress)) {
			e->accept();
			if (e->type() == QEvent::KeyPress)
				Capture(static_cast<QKeyEvent *>(e));
			return true;
		}
		return QPushButton::event(e);
	}

private:
	void Capture(QKeyEvent *e)
	{
		const int k = e->key();
		if (k == Qt::Key_Control || k == Qt::Key_Shift || k == Qt::Key_Alt || k == Qt::Key_Meta || k == Qt::Key_AltGr ||
		    k == Qt::Key_unknown || k == 0)
			return; /* wait for the key itself */
		Qt::KeyboardModifiers mods = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier | Qt::KeypadModifier);
		/* Shift+1 arrives as «!»: keep the key on the key cap */
		int key = k;
		if ((mods & Qt::ShiftModifier) && e->nativeVirtualKey() >= '0' && e->nativeVirtualKey() <= 'Z')
			key = (int)e->nativeVirtualKey();
		key_ = QKeySequence(QKeyCombination(mods, Qt::Key(key)));
		setChecked(false);
		UpdateText();
		if (onChanged)
			onChanged();
	}

	void UpdateText()
	{
		setText(isChecked() ? TR("Hotkeys", "Press a key…") : key_.isEmpty() ? TR("Hotkeys", "Click and press a key") : KeyText(key_));
	}

	QKeySequence key_;
};

/* ---- the function picker: category, function, parameters (hot keys and MIDI bindings) ----
 *
 * Categories on the left, the functions of the catalogue on the right (with search), the parameter
 * fields built from the command's typed parameters below. Line() is the command line. With
 * SetValueMode(true) (a fader / knob of a MIDI controller) every numeric parameter can take the
 * control's value instead of a fixed one: ValueParam() says which. */

class FunctionPicker : public QWidget {
public:
	explicit FunctionPicker(QWidget *parent) : QWidget(parent)
	{
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(0, 0, 0, 0);
		auto *split = new QSplitter(Qt::Horizontal, this);
		categories_ = new QListWidget(split);
		categories_->setObjectName("hkCategories");
		categories_->addItem(TR("Hotkeys", "All"));
		categories_->item(0)->setData(Qt::UserRole, QString());
		for (const myobs::CommandCategory &c : myobs::CommandCategories()) {
			bool any = false;
			for (const myobs::CommandDef &d : myobs::CommandCatalog())
				any = any || d.category == c.id;
			if (!any)
				continue;
			auto *it = new QListWidgetItem(TR("Commands", c.title.c_str()), categories_);
			it->setData(Qt::UserRole, QString::fromStdString(c.id));
		}
		categories_->setMinimumWidth(170);
		auto *right = new QWidget(split);
		auto *rv = new QVBoxLayout(right);
		rv->setContentsMargins(0, 0, 0, 0);
		search_ = new QLineEdit(right);
		search_->setPlaceholderText(TR("Hotkeys", "Search a function…"));
		search_->setClearButtonEnabled(true);
		rv->addWidget(search_);
		functions_ = new QListWidget(right);
		functions_->setObjectName("hkFunctions");
		functions_->setWordWrap(true);
		rv->addWidget(functions_, 1);
		split->addWidget(categories_);
		split->addWidget(right);
		split->setStretchFactor(0, 0);
		split->setStretchFactor(1, 1);
		split->setCollapsible(0, false);
		split->setCollapsible(1, false);
		split_ = split;
		root->addWidget(split, 1);

		description_ = new QLabel(this);
		description_->setObjectName("settingsNote");
		description_->setWordWrap(true);
		root->addWidget(description_);
		paramsHost_ = new QWidget(this);
		params_ = new QFormLayout(paramsHost_);
		params_->setRowWrapPolicy(QFormLayout::WrapLongRows);
		root->addWidget(paramsHost_);

		connect(categories_, &QListWidget::currentRowChanged, this, [this]() { FillFunctions(); });
		connect(search_, &QLineEdit::textChanged, this, [this]() { FillFunctions(); });
		connect(functions_, &QListWidget::currentItemChanged, this, [this]() { BuildParams({}); });
		categories_->setCurrentRow(0);
		if (functions_->count() && !functions_->currentItem())
			functions_->setCurrentRow(0);
	}

	std::function<void()> onChanged;

	/* the function and its parameter values ("program", {"3"}); valueParam: the control's parameter */
	void Choose(const QString &command, const std::vector<std::string> &values = {}, int valueParam = -1)
	{
		Select(command);
		if (Current() != command) { /* not in the category shown (or hidden by the search): all */
			search_->clear();
			categories_->setCurrentRow(0);
			Select(command);
		}
		valueParam_ = valueParam;
		BuildParams(values);
	}
	/* from a command line ("volume 3 -6") */
	void ChooseLine(const QString &line, int valueParam = -1)
	{
		std::string name;
		myobs::CommandArgs args;
		myobs::CommandBus::Parse(line.toStdString(), name, args);
		std::vector<std::string> values;
		for (const myobs::CommandArg &a : args)
			values.push_back(a.text);
		Choose(QString::fromStdString(name), values, valueParam);
	}
	void ShowCategory(const QString &id)
	{
		for (int i = 0; i < categories_->count(); i++)
			if (categories_->item(i)->data(Qt::UserRole).toString() == id)
				categories_->setCurrentRow(i);
	}

	/* MIDI faders / knobs: numeric parameters may take the control's value */
	void SetValueMode(bool on)
	{
		if (valueMode_ == on)
			return;
		valueMode_ = on;
		BuildParams(Values());
	}
	int ValueParam() const
	{
		for (size_t i = 0; i < fields_.size(); i++)
			if (fields_[i].fromControl && fields_[i].fromControl->isChecked())
				return (int)i;
		return -1;
	}

	/* trigger editors: input parameters also offer «the trigger's own input» (value "@self") */
	void SetSelfInput(const QString &label) { selfLabel_ = label; }
	/* a narrow place (the trigger editor): the categories exactly as wide as their longest name, every other pixel for
	 * the functions (a min..max range left the splitter's slot wider than the list: an empty gap, names cut) */
	void FitCategories()
	{
		categories_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		functions_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); /* long names wrap */
		const int w = categories_->sizeHintForColumn(0) + 2 * categories_->frameWidth() + 12;
		categories_->setMinimumWidth(0);
		categories_->setFixedWidth(w);
		split_->setSizes({w, 100000});
	}
	/* every parameter field reports its edits through onChanged (not only the function) */
	void SetLiveChanges(bool on) { live_ = on; }

	QString Current() const
	{
		QListWidgetItem *it = functions_->currentItem();
		return it ? it->data(Qt::UserRole).toString() : QString();
	}

	QString Line() const
	{
		const QString name = Current();
		if (name.isEmpty())
			return {};
		std::vector<std::string> values = Values();
		/* an optional value left out before a given one: the parameter's suggested value */
		for (size_t i = 0; i < values.size(); i++) {
			bool later = false;
			for (size_t j = i + 1; j < values.size(); j++)
				later = later || !values[j].empty();
			if (values[i].empty() && (later || (int)i == ValueParam()) && fields_[i].param)
				values[i] = fields_[i].param->type == myobs::CommandParamType::OnOff ? "toggle"
					    : !fields_[i].param->choices.empty() ? fields_[i].param->choices[0]
										 : QString::number(fields_[i].param->def, 'g', 6).toStdString();
		}
		return QString::fromStdString(myobs::FormatCommandLine(name.toStdString(), values));
	}

private:
	struct Field {
		const myobs::CommandParam *param = nullptr;
		std::function<std::string()> value;
		QCheckBox *fromControl = nullptr; /* MIDI: the parameter takes the control's value */
	};

	std::vector<std::string> Values() const
	{
		std::vector<std::string> values;
		for (const Field &f : fields_)
			values.push_back(f.value ? f.value() : std::string());
		return values;
	}

	void Changed()
	{
		if (onChanged)
			onChanged();
	}

	void Select(const QString &command)
	{
		for (int i = 0; i < functions_->count(); i++)
			if (functions_->item(i)->data(Qt::UserRole).toString() == command) {
				functions_->setCurrentRow(i);
				return;
			}
	}

	void FillFunctions()
	{
		const QString keep = Current();
		const QString cat = categories_->currentItem() ? categories_->currentItem()->data(Qt::UserRole).toString() : QString();
		const QString q = search_->text().trimmed();
		functions_->blockSignals(true);
		functions_->clear();
		for (const myobs::CommandDef &d : myobs::CommandCatalog()) {
			if (!cat.isEmpty() && QString::fromStdString(d.category) != cat)
				continue;
			const QString name = CommandName(d), title = TR("Commands", d.title.c_str());
			if (!q.isEmpty() && !name.contains(q, Qt::CaseInsensitive) && !title.contains(q, Qt::CaseInsensitive) &&
			    !QString::fromStdString(d.name).contains(q, Qt::CaseInsensitive))
				continue;
			auto *it = new QListWidgetItem(name, functions_);
			it->setData(Qt::UserRole, QString::fromStdString(d.name));
			it->setToolTip(title);
		}
		functions_->blockSignals(false);
		Select(keep);
		if (!functions_->currentItem() && functions_->count())
			functions_->setCurrentRow(0);
		BuildParams({});
	}

	void BuildParams(const std::vector<std::string> &values)
	{
		while (params_->rowCount())
			params_->removeRow(0);
		fields_.clear();
		const myobs::CommandDef *d = myobs::FindCommandDef(Current().toStdString());
		description_->setText(d ? TR("Commands", d->title.c_str()) : QString());
		if (!d) {
			Changed();
			return;
		}
		if (d->name == "osc/send" && d->params.size() == 3) { /* «Send OSC»: device, computer, port, command, value */
			auto *form = new oscui::SendForm(paramsHost_);
			form->SetValues(values);
			for (size_t i = 0; i < 3; i++) {
				Field f;
				f.param = &d->params[i];
				f.value = [form, i]() { return form->Values()[i]; };
				fields_.push_back(f);
			}
			form->onChanged = [this]() {
				if (live_)
					Changed();
			};
			params_->addRow(form);
			valueParam_ = -1;
			Changed();
			return;
		}
		int want = valueParam_;
		if (valueMode_ && want < 0) /* a fader: the first numeric parameter by default */
			for (size_t i = 0; i < d->params.size() && want < 0; i++)
				if (Numeric(d->params[i]))
					want = (int)i;
		for (size_t i = 0; i < d->params.size(); i++) {
			const myobs::CommandParam &p = d->params[i];
			const std::string given = i < values.size() ? values[i] : std::string();
			fields_.push_back(MakeField(p, given, (int)i == want));
		}
		valueParam_ = -1;
		if (d->params.empty())
			params_->addRow(new QLabel(TR("Hotkeys", "No parameters."), paramsHost_));
		if (live_) { /* the edits of the fields themselves */
			for (QComboBox *c : paramsHost_->findChildren<QComboBox *>()) {
				connect(c, &QComboBox::currentIndexChanged, this, [this]() { Changed(); });
				connect(c, &QComboBox::editTextChanged, this, [this]() { Changed(); });
			}
			for (QDoubleSpinBox *sb : paramsHost_->findChildren<QDoubleSpinBox *>())
				connect(sb, &QDoubleSpinBox::valueChanged, this, [this]() { Changed(); });
			for (QCheckBox *cb : paramsHost_->findChildren<QCheckBox *>())
				connect(cb, &QCheckBox::toggled, this, [this]() { Changed(); });
			for (QLineEdit *e : paramsHost_->findChildren<QLineEdit *>())
				if (!qobject_cast<QComboBox *>(e->parent()))
					connect(e, &QLineEdit::textChanged, this, [this]() { Changed(); });
		}
		Changed();
	}

	static bool Numeric(const myobs::CommandParam &p)
	{
		using T = myobs::CommandParamType;
		return p.type == T::Ms || p.type == T::Seconds || p.type == T::Db || p.type == T::Number || p.type == T::Channel ||
		       p.type == T::Screen;
	}

	Field MakeField(const myobs::CommandParam &p, const std::string &given, bool fromControl)
	{
		using T = myobs::CommandParamType;
		Field f;
		f.param = &p;
		const QString label = TR("Commands", p.name.c_str()) + (p.optional ? TR("Hotkeys", " (optional)") : QString()) + ":";
		const QString g = QString::fromStdString(given);
		switch (p.type) {
		case T::Input: {
			auto *c = new QComboBox(paramsHost_);
			c->setEditable(true);
			c->setInsertPolicy(QComboBox::NoInsert);
			if (p.optional)
				c->addItem(TR("Hotkeys", "— (Preview / as set)"), QString());
			if (!selfLabel_.isEmpty())
				c->addItem(selfLabel_, QStringLiteral("@self"));
			const QStringList names = InputNames() ? InputNames()() : QStringList();
			const int count = std::max<int>(9, (int)names.size());
			for (int n = 1; n <= count; n++)
				c->addItem(n <= names.size() ? QString("%1 · %2").arg(n).arg(names[n - 1]) : TR("Hotkeys", "Input %1").arg(n), QString::number(n));
			const int at = g.isEmpty() ? 0 : c->findData(g);
			if (at >= 0)
				c->setCurrentIndex(at);
			else
				c->setEditText(g); /* an input given by name */
			f.value = [c]() {
				const int i = c->currentIndex();
				if (i >= 0 && c->currentText() == c->itemText(i))
					return c->itemData(i).toString().toStdString();
				return c->currentText().trimmed().toStdString();
			};
			params_->addRow(label, c);
			break;
		}
		case T::Bus: {
			auto *c = new QComboBox(paramsHost_);
			for (int b = 0; b < audioui::BusCount(); b++)
				c->addItem(b == 0 ? TR("Hotkeys", "M — Master") : TR("Hotkeys", "Bus %1").arg(audioui::BusLetter(b)), audioui::BusLetter(b));
			const int at = c->findData(g.toUpper());
			c->setCurrentIndex(at >= 0 ? at : 0);
			f.value = [c]() { return c->currentData().toString().toStdString(); };
			params_->addRow(label, c);
			break;
		}
		case T::OnOff: {
			auto *c = new QComboBox(paramsHost_);
			c->addItem(TR("Hotkeys", "toggle (on ↔ off)"), p.optional ? QString() : QString("toggle"));
			c->addItem(TR("Hotkeys", "on"), "on");
			c->addItem(TR("Hotkeys", "off"), "off");
			c->setCurrentIndex(g == "on" || g == "1" ? 1 : g == "off" || g == "0" ? 2 : 0);
			f.value = [c]() { return c->currentData().toString().toStdString(); };
			params_->addRow(label, c);
			break;
		}
		case T::Choice: {
			auto *c = new QComboBox(paramsHost_);
			for (const std::string &ch : p.choices)
				c->addItem(TR("Commands", ch.c_str()), QString::fromStdString(ch));
			const int at = c->findData(g);
			c->setCurrentIndex(at >= 0 ? at : 0);
			f.value = [c]() { return c->currentData().toString().toStdString(); };
			params_->addRow(label, c);
			break;
		}
		case T::Device: {
			auto *c = new QComboBox(paramsHost_);
			c->setEditable(true);
			c->addItem(TR("Hotkeys", "stream and recording"), "stream");
			c->addItem(TR("Hotkeys", "all calls"), "calls");
			for (const myobs::AudioDeviceInfo &dev : myobs::ListOutputDevices())
				c->addItem(QString::fromStdString(dev.name), QString::fromStdString(dev.name));
			const int at = c->findData(g);
			if (at >= 0)
				c->setCurrentIndex(at);
			else if (!g.isEmpty())
				c->setEditText(g);
			f.value = [c]() {
				const int i = c->currentIndex();
				if (i >= 0 && c->currentText() == c->itemText(i))
					return c->itemData(i).toString().toStdString();
				return c->currentText().trimmed().toStdString();
			};
			params_->addRow(label, c);
			break;
		}
		case T::Text: {
			auto *e = new QLineEdit(g, paramsHost_);
			f.value = [e]() { return e->text().trimmed().toStdString(); };
			params_->addRow(label, e);
			break;
		}
		default: { /* numbers: Ms, Seconds, Db, Channel, Screen, Number */
			auto *row = new QWidget(paramsHost_);
			auto *h = new QHBoxLayout(row);
			h->setContentsMargins(0, 0, 0, 0);
			QCheckBox *use = nullptr;
			if (p.optional) {
				use = new QCheckBox(TR("Hotkeys", "set"), row);
				use->setToolTip(TR("Hotkeys", "Off: the value set in the program (next to the button, in the window) is used"));
				h->addWidget(use);
			}
			auto *s = new QDoubleSpinBox(row);
			const bool whole = p.type == T::Ms || p.type == T::Channel || p.type == T::Screen;
			s->setDecimals(whole ? 0 : 1);
			const double lo = p.min != p.max ? p.min : -1e6, hi = p.min != p.max ? p.max : 1e6;
			s->setRange(lo, hi);
			s->setSingleStep(p.type == T::Ms ? 100 : 1);
			s->setSuffix(p.type == T::Ms ? TR("Hotkeys", " ms") : p.type == T::Seconds ? TR("Hotkeys", " s") : p.type == T::Db ? TR("Hotkeys", " dB") : QString());
			bool ok = false;
			const double v = g.toDouble(&ok);
			s->setValue(ok ? v : p.def);
			if (use) {
				use->setChecked(ok);
				s->setEnabled(ok);
				connect(use, &QCheckBox::toggled, s, &QWidget::setEnabled);
			}
			h->addWidget(s, 1);
			if (valueMode_) {
				/* MIDI: this parameter follows the fader / knob (one of them) */
				auto *ctl = new QCheckBox(TR("Midi", "from the control"), row);
				ctl->setObjectName("fromControl");
				ctl->setToolTip(TR("Midi", "The fader or knob of the controller sets this value"));
				ctl->setChecked(fromControl);
				s->setEnabled(!fromControl && (!use || use->isChecked()));
				if (use)
					use->setEnabled(!fromControl);
				connect(ctl, &QCheckBox::toggled, this, [this, ctl, s, use](bool on) {
					if (on)
						for (Field &o : fields_)
							if (o.fromControl && o.fromControl != ctl)
								o.fromControl->setChecked(false);
					s->setEnabled(!on && (!use || use->isChecked()));
					if (use)
						use->setEnabled(!on);
					Changed();
				});
				h->addWidget(ctl);
				f.fromControl = ctl;
			}
			f.value = [s, use, whole, cb = f.fromControl]() {
				if (cb && cb->isChecked())
					return std::string(); /* filled when the control moves */
				if (use && !use->isChecked())
					return std::string();
				return whole ? std::to_string((long long)std::llround(s->value())) : QString::number(s->value(), 'g', 6).toStdString();
			};
			params_->addRow(label, row);
			break;
		}
		}
		return f;
	}

	QSplitter *split_ = nullptr;
	QListWidget *categories_ = nullptr, *functions_ = nullptr;
	QLineEdit *search_ = nullptr;
	QLabel *description_ = nullptr;
	QWidget *paramsHost_ = nullptr;
	QFormLayout *params_ = nullptr;
	std::vector<Field> fields_;
	bool valueMode_ = false;
	int valueParam_ = -1;
	QString selfLabel_;
	bool live_ = false;
};

/* ---- the «add / edit» dialog: key, category, function, parameters ---- */

class BindingDialog : public QDialog {
public:
	BindingDialog(QWidget *parent, const std::vector<Binding> &all, const Binding *editing)
		: QDialog(parent), all_(all)
	{
		setWindowTitle(editing ? TR("Hotkeys", "Edit hot key") : TR("Hotkeys", "Add hot key"));
		setObjectName("settingsDialog");
		if (parent)
			setStyleSheet(parent->window()->styleSheet());
		if (editing)
			original_ = editing->key;
		auto *root = new QVBoxLayout(this);

		auto *keyRow = new QHBoxLayout();
		auto *keyLabel = new QLabel(TR("Hotkeys", "Key:"), this);
		keyLabel->setStyleSheet("font-weight: bold;");
		keyRow->addWidget(keyLabel);
		capture_ = new KeyCapture(this);
		capture_->setObjectName("keyCapture");
		capture_->onChanged = [this]() { UpdateState(); };
		keyRow->addWidget(capture_);
		auto *clear = new QPushButton(TR("Hotkeys", "No key"), this);
		clear->setAutoDefault(false);
		connect(clear, &QPushButton::clicked, this, [this]() { capture_->SetKey({}); });
		keyRow->addWidget(clear);
		keyRow->addStretch(1);
		root->addLayout(keyRow);
		conflict_ = new QLabel(this);
		conflict_->setObjectName("settingsWarn");
		conflict_->setWordWrap(true);
		root->addWidget(conflict_);

		picker_ = new FunctionPicker(this);
		picker_->onChanged = [this]() { UpdateState(); };
		root->addWidget(picker_, 1);

		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
		ok_ = bb->button(QDialogButtonBox::Ok);
		ok_->setText(TR("Settings", "OK"));
		bb->button(QDialogButtonBox::Cancel)->setText(TR("Settings", "Cancel"));
		for (QAbstractButton *b : bb->buttons())
			if (auto *pb = qobject_cast<QPushButton *>(b))
				pb->setAutoDefault(false);
		connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
		root->addWidget(bb);

		if (editing) {
			capture_->SetKey(editing->key);
			picker_->ChooseLine(editing->line);
		}
		UpdateState();
		resize(820, 620);
	}

	Binding Result() const { return {capture_->Key(), picker_->Line()}; }
	/* the key it takes away from another binding (empty: none) */
	bool Replaces(const QKeySequence &k) const { return !k.isEmpty() && k == capture_->Key() && k != original_; }

	/* tests and demo: choose a function and a key without the mouse */
	void Choose(const QString &command, const QKeySequence &key, const std::vector<std::string> &values = {})
	{
		picker_->Choose(command, values);
		capture_->SetKey(key);
	}
	void ShowCategory(const QString &id) { picker_->ShowCategory(id); }
	void StartCapture() { capture_->setChecked(true); }

private:
	void UpdateState()
	{
		if (!capture_ || !picker_ || !ok_)
			return;
		const QKeySequence k = capture_->Key();
		QString clash;
		if (!k.isEmpty() && k != original_)
			for (const Binding &b : all_)
				if (b.key == k)
					clash = Describe(b.line);
		conflict_->setText(clash.isEmpty() ? QString() : TR("Hotkeys", "«%1» is already the key of «%2» — it will be given to this function (one function per key).").arg(KeyText(k), clash));
		conflict_->setVisible(!clash.isEmpty());
		ok_->setEnabled(!k.isEmpty() && !picker_->Current().isEmpty());
	}

	std::vector<Binding> all_;
	QKeySequence original_;
	KeyCapture *capture_ = nullptr;
	QLabel *conflict_ = nullptr;
	FunctionPicker *picker_ = nullptr;
	QPushButton *ok_ = nullptr;
};

/* ---- Settings → Hotkeys: the table ----
 *
 * Keys and MIDI controls in one table (column «Key / MIDI»): the MIDI rows come from Settings → MIDI
 * (midi_ui.hpp), which lends them through the hooks below; editing a MIDI row opens its MIDI dialog. */

struct ExternalRow {
	QString source;  /* «MIDI» */
	QString control; /* «X-TOUCH MINI · ch 11 · CC 1» */
	QString line;    /* the command line */
	QString extra;   /* appended to the parameters («fader», «toggle») */
};

class HotkeysPage : public QWidget {
public:
	/* MIDI bindings (Settings → MIDI): rows, edit / remove / add by their index */
	std::function<std::vector<ExternalRow>()> externalRows;
	std::function<void(int)> onExternalEdit, onExternalRemove;
	std::function<void()> onExternalAdd;
	void RefreshExternal() { Fill(); }

	explicit HotkeysPage(QWidget *parent) : QWidget(parent), list_(Load())
	{
		auto *v = new QVBoxLayout(this);
		auto *note = new QLabel(TR("Hotkeys", "Any function of the program can have a key: «Add», choose the category and the function, its parameters, press the key. The keys work while the main window (or the multiview) is active and the cursor is not in a text field. Keys of the numeric keypad are separate keys («Num+1»).") + "\n" +
					    TR("Hotkeys", "The controls of MIDI controllers are in the same table («MIDI»): «Add MIDI…», or Settings → MIDI (devices, MIDI Learn, presets)."), this);
		note->setWordWrap(true);
		note->setObjectName("settingsNote");
		v->addWidget(note);
		table_ = new QTableWidget(0, 4, this);
		table_->setObjectName("hkTable");
		table_->setHorizontalHeaderLabels({TR("Hotkeys", "Key / MIDI"), TR("Hotkeys", "Key"), TR("Hotkeys", "Function"), TR("Hotkeys", "Parameters")});
		table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
		table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
		table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
		table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
		table_->verticalHeader()->hide();
		table_->setSelectionBehavior(QAbstractItemView::SelectRows);
		table_->setSelectionMode(QAbstractItemView::SingleSelection);
		table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
		/* one line per binding (the whole text in the tooltip) */
		table_->setWordWrap(false);
		table_->setTextElideMode(Qt::ElideMiddle);
		table_->verticalHeader()->setDefaultSectionSize(table_->fontMetrics().height() + 10);
		table_->setMinimumHeight(260);
		connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) { Edit(row); });
		v->addWidget(table_, 1);

		/* buttons wrap onto a second line in a narrow window */
		auto *row1 = new QHBoxLayout();
		auto *row2 = new QHBoxLayout();
		auto button = [this](const QString &text, QHBoxLayout *row) {
			auto *b = new QPushButton(text, this);
			b->setAutoDefault(false);
			row->addWidget(b);
			return b;
		};
		connect(button(TR("Hotkeys", "Add…"), row1), &QPushButton::clicked, this, [this]() { Add(); });
		connect(button(TR("Hotkeys", "Add MIDI…"), row1), &QPushButton::clicked, this, [this]() {
			if (onExternalAdd)
				onExternalAdd();
		});
		connect(button(TR("Hotkeys", "Edit…"), row1), &QPushButton::clicked, this, [this]() { Edit(table_->currentRow()); });
		connect(button(TR("Hotkeys", "Remove"), row1), &QPushButton::clicked, this, [this]() {
			const int r = table_->currentRow();
			if (r >= 0 && r < (int)list_.size()) {
				list_.erase(list_.begin() + r);
				Fill();
			} else if (r >= (int)list_.size() && onExternalRemove) {
				onExternalRemove(r - (int)list_.size());
			}
		});
		row1->addStretch(1);
		connect(button(TR("Hotkeys", "Export…"), row2), &QPushButton::clicked, this, [this]() {
			const QString path = QFileDialog::getSaveFileName(this, TR("Hotkeys", "Export hot keys"), "myobs-hotkeys.json", TR("Hotkeys", "Hot keys (*.json)"));
			if (!path.isEmpty() && !ExportFile(list_, path))
				QMessageBox::warning(this, TR("Hotkeys", "Hot keys"), TR("Hotkeys", "The file could not be written."));
		});
		connect(button(TR("Hotkeys", "Import…"), row2), &QPushButton::clicked, this, [this]() {
			const QString path = QFileDialog::getOpenFileName(this, TR("Hotkeys", "Import hot keys"), QString(), TR("Hotkeys", "Hot keys (*.json)"));
			std::vector<Binding> l;
			if (path.isEmpty())
				return;
			if (!ImportFile(path, l)) {
				QMessageBox::warning(this, TR("Hotkeys", "Hot keys"), TR("Hotkeys", "This is not a MyOBS hot keys file."));
				return;
			}
			list_ = l;
			Fill();
		});
		connect(button(TR("Hotkeys", "Restore the default keys"), row2), &QPushButton::clicked, this, [this]() {
			list_ = Defaults();
			Fill();
		});
		row2->addStretch(1);
		v->addLayout(row1);
		v->addLayout(row2);
		Fill();
	}

	const std::vector<Binding> &Bindings() const { return list_; }
	void Store() const { Save(list_); }

	/* demo: the add dialog open with a function and a key chosen */
	BindingDialog *DemoDialog(const QString &command, const QKeySequence &key, const QString &category,
				  const std::vector<std::string> &values = {})
	{
		auto *d = new BindingDialog(this, list_, nullptr);
		d->setAttribute(Qt::WA_DeleteOnClose);
		d->ShowCategory(category);
		d->Choose(command, key, values);
		return d;
	}

private:
	void Fill()
	{
		/* in key order: letters, digits, F keys, keypad - as on the keyboard */
		std::stable_sort(list_.begin(), list_.end(), [](const Binding &a, const Binding &b) {
			return a.key.toString(QKeySequence::PortableText) < b.key.toString(QKeySequence::PortableText);
		});
		const std::vector<ExternalRow> ext = externalRows ? externalRows() : std::vector<ExternalRow>();
		table_->setRowCount((int)(list_.size() + ext.size()));
		auto put = [this](int r, const QString &source, const QString &key, const QString &line, const QString &extra) {
			QString fn, params;
			Describe(line, &fn, &params);
			if (!extra.isEmpty())
				params = params.isEmpty() ? extra : params + "  ·  " + extra;
			auto *src = new QTableWidgetItem(source);
			auto *k = new QTableWidgetItem(key);
			k->setToolTip(key + "\n" + line);
			auto *f = new QTableWidgetItem(fn);
			f->setToolTip(line);
			table_->setItem(r, 0, src);
			table_->setItem(r, 1, k);
			table_->setItem(r, 2, f);
			auto *pi = new QTableWidgetItem(params);
			pi->setToolTip(params);
			table_->setItem(r, 3, pi);
		};
		for (int r = 0; r < (int)list_.size(); r++)
			put(r, TR("Hotkeys", "Key"), KeyText(list_[r].key), list_[r].line, QString());
		for (size_t i = 0; i < ext.size(); i++)
			put((int)(list_.size() + i), ext[i].source, ext[i].control, ext[i].line, ext[i].extra);
	}

	void Apply(const Binding &b, const QKeySequence &replacing)
	{
		/* one function per key: a binding that had this key loses it */
		list_.erase(std::remove_if(list_.begin(), list_.end(), [&](const Binding &x) { return x.key == b.key || (!replacing.isEmpty() && x.key == replacing); }),
			    list_.end());
		list_.push_back(b);
		Fill();
		for (int r = 0; r < (int)list_.size(); r++)
			if (list_[r].key == b.key)
				table_->selectRow(r);
	}

	void Add()
	{
		BindingDialog d(this, list_, nullptr);
		if (d.exec() == QDialog::Accepted)
			Apply(d.Result(), {});
	}

	void Edit(int row)
	{
		if (row >= (int)list_.size() && onExternalEdit) {
			onExternalEdit(row - (int)list_.size());
			return;
		}
		if (row < 0 || row >= (int)list_.size())
			return;
		const Binding old = list_[row];
		BindingDialog d(this, list_, &old);
		if (d.exec() == QDialog::Accepted)
			Apply(d.Result(), old.key);
	}

	std::vector<Binding> list_;
	QTableWidget *table_ = nullptr;
};

} // namespace hotkeys
