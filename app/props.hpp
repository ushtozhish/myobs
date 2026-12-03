/* Generic properties dialog: built from the engine source's own properties (obs_properties), so
 * every input type (camera, DeckLink, NDI, ...) gets its settings without a dialog of its own.
 * Changes are applied to the source at once; Cancel restores the settings it had on opening. */
#pragma once

#include "i18n.hpp"
#include "dialogfit.hpp"

#include <obs.hpp>

#include <QCheckBox>
#include <functional>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QToolButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

/* «Picture in the frame» of any input with a picture: its setting "myobs_fit" (core/switcher.hpp) */
inline QComboBox *FitCombo(QWidget *parent, obs_data_t *settings)
{
	auto *fit = new QComboBox(parent);
	fit->setObjectName("fitMode");
	fit->addItem(TR("Properties", "Fit — the whole picture, bands where the format differs"), "fit");
	fit->addItem(TR("Properties", "Fill — fills the frame, the edges are cropped"), "fill");
	fit->addItem(TR("Properties", "Stretch — fills the frame out of proportion"), "stretch");
	const int at = fit->findData(QString::fromUtf8(obs_data_get_string(settings, "myobs_fit")));
	fit->setCurrentIndex(at >= 0 ? at : 0);
	return fit;
}

/* a label of a settings row: wraps (never widens the window past the screen) */
inline QLabel *RowLabel(const QString &text, QWidget *parent)
{
	auto *l = new QLabel(text, parent);
	l->setWordWrap(true);
	l->setMaximumWidth(280);
	l->setMinimumWidth(std::min(160, l->sizeHint().width()));
	return l;
}

class PropertiesDialog : public QDialog {
public:
	/* advanced: the source's own settings go into a block «Дополнительно ▸», folded (calls: the plugin's
	 * technical fields); fit: the «Picture in the frame» row of the scene item */
	struct Options {
		bool advanced = false;
		bool fit = true;
		QString note; /* advanced: one short help on top of the block (instead of the plugin's own notes) */
	};
	PropertiesDialog(obs_source_t *source, const QString &title, QWidget *parent)
		: PropertiesDialog(source, title, parent, Options{})
	{
	}
	PropertiesDialog(obs_source_t *source, const QString &title, QWidget *parent, Options options)
		: QDialog(parent), source_(source), options_(options)
	{
		setObjectName("propertiesDialog");
		setWindowTitle(title);
		setMinimumWidth(560);
		original_ = obs_source_get_settings(source_);
		backup_ = obs_data_create();
		obs_data_apply(backup_, original_);

		auto *root = new QVBoxLayout(this);
		root_ = root;
		auto *scroll = new QScrollArea(this);
		scroll->setWidgetResizable(true);
		/* everything wraps to the window width: never a sideways scroll bar */
		scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		scroll->setFrameShape(QFrame::NoFrame);
		host_ = new QWidget(scroll);
		scroll->setWidget(host_);
		root->addWidget(scroll, 1);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
		connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
		root->addWidget(bb);
		Build();
		resize(620, 360);
	}

	/* Cancel: after the settings are restored (the owner re-applies what it keeps elsewhere) */
	std::function<void()> onRejected;

	/* the input's fit in the frame changed (setting "myobs_fit"): the owner applies it to its scene item */
	std::function<void()> onFit;

	/* a block above the settings (e.g. the guest link of a call), refreshed after every change */
	void AddHeader(QWidget *w, std::function<void()> refresh)
	{
		root_->insertWidget(0, w);
		onChanged_ = std::move(refresh);
		if (onChanged_)
			onChanged_();
	}

	~PropertiesDialog() override
	{
		if (props_)
			obs_properties_destroy(props_);
	}

	void reject() override
	{
		/* restore the settings the source had */
		OBSDataAutoRelease cur = obs_source_get_settings(source_);
		obs_data_clear(cur);
		obs_data_apply(cur, backup_);
		obs_source_update(source_, cur);
		if (onFit)
			onFit();
		if (onRejected)
			onRejected();
		QDialog::reject();
	}

private:
	void Build()
	{
		if (props_)
			obs_properties_destroy(props_);
		delete host_->layout();
		for (QObject *c : host_->children())
			if (c->isWidgetType())
				delete c;
		props_ = obs_source_properties(source_);
		notes_.clear();
		auto *form = new QFormLayout(host_);
		form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		form->setRowWrapPolicy(QFormLayout::WrapLongRows);
		form->setContentsMargins(0, 0, 0, 0);
		if (options_.advanced) { /* the source's own fields: folded under «Дополнительно ▸» */
			auto *outer = form;
			auto *toggle = new QToolButton(host_);
			toggle->setObjectName("advancedToggle");
			toggle->setCheckable(true);
			toggle->setChecked(advancedOpen_);
			toggle->setToolButtonStyle(Qt::ToolButtonTextOnly);
			toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
			toggle->setStyleSheet("QToolButton#advancedToggle { border: none; border-top: 1px solid #3a3d42; border-radius: 0; font-weight: bold; padding: 6px 0; text-align: left; }");
			auto text = [toggle](bool open) {
				toggle->setText(QString(QChar(open ? 0x25BE : 0x25B8)) + " " + TR("Properties", "Advanced"));
			};
			text(advancedOpen_);
			outer->addRow(toggle);
			auto *box = new QWidget(host_);
			box->setObjectName("advancedBox");
			form = new QFormLayout(box);
			form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
			form->setRowWrapPolicy(QFormLayout::WrapLongRows);
			form->setContentsMargins(12, 0, 0, 0);
			if (!options_.note.isEmpty()) {
				auto *note = new QLabel(options_.note, box);
				note->setObjectName("advancedNote");
				note->setWordWrap(true);
				form->addRow(note);
			}
			outer->addRow(box);
			box->setVisible(advancedOpen_);
			connect(toggle, &QToolButton::toggled, this, [this, box, text](bool open) {
				advancedOpen_ = open;
				text(open);
				box->setVisible(open);
				dialogfit::Fit(this, true); /* the window grows to show it all */
			});
		}
		if (options_.fit && (obs_source_get_output_flags(source_) & OBS_SOURCE_VIDEO)) { /* every input with a picture */
			QComboBox *fit = FitCombo(host_, original_);
			connect(fit, &QComboBox::currentIndexChanged, this, [this, fit]() {
				obs_data_set_string(original_, "myobs_fit", fit->currentData().toString().toUtf8().constData());
				obs_source_update(source_, original_);
				if (onFit)
					onFit();
			});
			form->addRow(RowLabel(TR("Properties", "Picture in the frame"), host_), fit);
		}
		if (!props_) {
			form->addRow(new QLabel(TR("Properties", "This input has no settings."), host_));
			return;
		}
		for (obs_property_t *p = obs_properties_first(props_); p; obs_property_next(&p))
			AddRow(form, p);
	}

	/* A property changed: apply to the source; rebuild if the property says the list changed. */
	void Changed(obs_property_t *p)
	{
		obs_source_update(source_, original_);
		if (onChanged_)
			onChanged_();
		if (obs_property_modified(p, original_))
			QTimer::singleShot(0, this, [this]() { Build(); });
	}

	void AddRow(QFormLayout *form, obs_property_t *p)
	{
		if (!obs_property_visible(p))
			return;
		const char *name = obs_property_name(p);
		const QString label = i18n::TrCore(QString::fromUtf8(obs_property_description(p)), "Plugins");
		QWidget *w = nullptr;
		switch (obs_property_get_type(p)) {
		case OBS_PROPERTY_BOOL: {
			auto *c = new QCheckBox(label, host_);
			c->setChecked(obs_data_get_bool(original_, name));
			if (const QString tip = i18n::TrCore(QString::fromUtf8(obs_property_long_description(p)), "Plugins"); !tip.isEmpty())
				c->setToolTip(tip);
			connect(c, &QCheckBox::toggled, this, [this, p, name](bool v) {
				obs_data_set_bool(original_, name, v);
				Changed(p);
			});
			form->addRow("", c);
			c->setEnabled(obs_property_enabled(p));
			return;
		}
		case OBS_PROPERTY_INT: {
			auto *s = new QSpinBox(host_);
			s->setRange(obs_property_int_min(p), obs_property_int_max(p));
			s->setSingleStep(std::max(1, obs_property_int_step(p)));
			s->setSuffix(QString::fromUtf8(obs_property_int_suffix(p)));
			s->setValue((int)obs_data_get_int(original_, name));
			connect(s, &QSpinBox::valueChanged, this, [this, p, name](int v) {
				obs_data_set_int(original_, name, v);
				Changed(p);
			});
			w = s;
			break;
		}
		case OBS_PROPERTY_FLOAT: {
			auto *s = new QDoubleSpinBox(host_);
			s->setRange(obs_property_float_min(p), obs_property_float_max(p));
			s->setSingleStep(obs_property_float_step(p));
			s->setDecimals(3);
			s->setSuffix(QString::fromUtf8(obs_property_float_suffix(p)));
			s->setValue(obs_data_get_double(original_, name));
			connect(s, &QDoubleSpinBox::valueChanged, this, [this, p, name](double v) {
				obs_data_set_double(original_, name, v);
				Changed(p);
			});
			w = s;
			break;
		}
		case OBS_PROPERTY_TEXT: {
			if (obs_property_text_type(p) == OBS_TEXT_INFO) {
				if (options_.advanced && !options_.note.isEmpty())
					return; /* the block has its own short help */
				/* the text is the value, or (a note) the description itself */
				QString text = QString::fromUtf8(obs_data_get_string(original_, name));
				const bool note = text.isEmpty();
				if (note)
					text = label;
				if (notes_.contains(text)) /* the same help twice (plugins repeat it per mode): once */
					return;
				notes_.insert(text);
				auto *l = new QLabel(text, host_);
				l->setWordWrap(true);
				if (note)
					form->addRow(l);
				else
					form->addRow(RowLabel(label, host_), l);
				return;
			}
			auto *e = new QLineEdit(QString::fromUtf8(obs_data_get_string(original_, name)), host_);
			if (obs_property_text_type(p) == OBS_TEXT_PASSWORD)
				e->setEchoMode(QLineEdit::Password);
			connect(e, &QLineEdit::editingFinished, this, [this, p, name, e]() {
				obs_data_set_string(original_, name, e->text().toUtf8().constData());
				Changed(p);
			});
			w = e;
			break;
		}
		case OBS_PROPERTY_PATH: {
			auto *row = new QWidget(host_);
			auto *h = new QHBoxLayout(row);
			h->setContentsMargins(0, 0, 0, 0);
			auto *e = new QLineEdit(QString::fromUtf8(obs_data_get_string(original_, name)), row);
			auto *b = new QPushButton(TR("Properties", "Browse…"), row);
			h->addWidget(e, 1);
			h->addWidget(b);
			const bool dir = obs_property_path_type(p) == OBS_PATH_DIRECTORY;
			const QString filter = i18n::TrCore(QString::fromUtf8(obs_property_path_filter(p)), "Plugins");
			auto apply = [this, p, name, e]() {
				obs_data_set_string(original_, name, e->text().toUtf8().constData());
				Changed(p);
			};
			connect(e, &QLineEdit::editingFinished, this, apply);
			connect(b, &QPushButton::clicked, this, [this, e, dir, filter, apply]() {
				const QString path = dir ? QFileDialog::getExistingDirectory(this, TR("Properties", "Folder"), e->text())
							 : QFileDialog::getOpenFileName(this, TR("Properties", "File"), e->text(), filter);
				if (!path.isEmpty()) {
					e->setText(path);
					apply();
				}
			});
			w = row;
			break;
		}
		case OBS_PROPERTY_LIST: {
			auto *c = new QComboBox(host_);
			const obs_combo_format fmt = obs_property_list_format(p);
			const size_t n = obs_property_list_item_count(p);
			int current = -1;
			for (size_t i = 0; i < n; i++) {
				const QString text = i18n::TrCore(QString::fromUtf8(obs_property_list_item_name(p, i)), "Plugins");
				if (fmt == OBS_COMBO_FORMAT_INT) {
					const long long v = obs_property_list_item_int(p, i);
					c->addItem(text, QVariant::fromValue(v));
					if (v == obs_data_get_int(original_, name))
						current = (int)i;
				} else if (fmt == OBS_COMBO_FORMAT_FLOAT) {
					const double v = obs_property_list_item_float(p, i);
					c->addItem(text, v);
					if (v == obs_data_get_double(original_, name))
						current = (int)i;
				} else {
					const QString v = QString::fromUtf8(obs_property_list_item_string(p, i));
					c->addItem(text, v);
					if (v == QString::fromUtf8(obs_data_get_string(original_, name)))
						current = (int)i;
				}
				if (obs_property_list_item_disabled(p, i))
					c->setItemData((int)i, 0, Qt::UserRole - 1);
			}
			if (current < 0 && fmt == OBS_COMBO_FORMAT_STRING && *obs_data_get_string(original_, name)) {
				/* the saved choice is not offered now (device or NDI source offline): keep it visible */
				const QString v = QString::fromUtf8(obs_data_get_string(original_, name));
				c->addItem(v + TR("Properties", "  (offline)"), v);
				current = c->count() - 1;
			}
			c->setCurrentIndex(current);
			connect(c, &QComboBox::currentIndexChanged, this, [this, p, name, c, fmt](int) {
				const QVariant v = c->currentData();
				if (fmt == OBS_COMBO_FORMAT_INT)
					obs_data_set_int(original_, name, v.toLongLong());
				else if (fmt == OBS_COMBO_FORMAT_FLOAT)
					obs_data_set_double(original_, name, v.toDouble());
				else
					obs_data_set_string(original_, name, v.toString().toUtf8().constData());
				Changed(p);
			});
			w = c;
			break;
		}
		case OBS_PROPERTY_BUTTON: {
			auto *b = new QPushButton(label, host_);
			connect(b, &QPushButton::clicked, this, [this, p]() {
				if (obs_property_button_clicked(p, source_))
					QTimer::singleShot(0, this, [this]() { Build(); });
			});
			form->addRow("", b);
			b->setEnabled(obs_property_enabled(p));
			return;
		}
		case OBS_PROPERTY_GROUP: {
			auto *title = new QLabel("<b>" + label.toHtmlEscaped() + "</b>", host_);
			title->setWordWrap(true);
			form->addRow(title);
			obs_properties_t *group = obs_property_group_content(p);
			for (obs_property_t *q = obs_properties_first(group); q; obs_property_next(&q))
				AddRow(form, q);
			return;
		}
		default:
			return; /* colours, fonts, editable lists: added when an input needs them */
		}
		w->setEnabled(obs_property_enabled(p));
		const QString tip = i18n::TrCore(QString::fromUtf8(obs_property_long_description(p)), "Plugins");
		if (!tip.isEmpty())
			w->setToolTip(tip);
		form->addRow(RowLabel(label, host_), w);
	}

	obs_source_t *source_;
	OBSDataAutoRelease original_;
	OBSDataAutoRelease backup_;
	obs_properties_t *props_ = nullptr;
	QVBoxLayout *root_ = nullptr;
	std::function<void()> onChanged_;
	QWidget *host_ = nullptr;
	Options options_;
	bool advancedOpen_ = false;
	QSet<QString> notes_;
};
