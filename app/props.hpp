/* Generic properties dialog: built from the engine source's own properties (obs_properties), so
 * every input type (camera, DeckLink, NDI, ...) gets its settings without a dialog of its own.
 * Changes are applied to the source at once; Cancel restores the settings it had on opening. */
#pragma once

#include "i18n.hpp"
#include "dialogfit.hpp"

#include <obs.hpp>

#include "hwadapter.hpp"
#include "osc.hpp" /* LocalIPv4: this computer's address for the sender */

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QIcon>
#include <QPixmap>
#include <QClipboard>
#include <QEvent>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QSettings>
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

#include <cmath>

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

/* «Decode video on» for windows of their own (the clip's): Auto (the card that draws), the processor, every card */
inline QComboBox *DecodeOnCombo(QWidget *parent, obs_data_t *settings)
{
	auto *c = new QComboBox(parent);
	c->setObjectName("decodeOn");
	const std::string drawing = myobs::hw::AdapterName(myobs::hw::RenderAdapter());
	c->addItem(TR("Plugins", "Auto — the graphics card that draws the program") + (drawing.empty() ? QString() : " (" + QString::fromStdString(drawing) + ")"),
		   myobs::hw::kAuto);
	c->addItem(TR("Plugins", "Processor (CPU)"), myobs::hw::kCpu);
	for (const myobs::hw::Adapter &a : myobs::hw::Adapters())
		c->addItem(QString::fromStdString(a.name), a.index);
	c->setCurrentIndex(std::max(0, c->findData(myobs::hw::Choice(settings))));
	c->setToolTip(TR("Plugins", "Hardware decoding (D3D11VA) on the chosen graphics card: less load on the processor. Another card than the one that draws the program copies every frame through memory."));
	return c;
}

/* A label that wraps at a fixed width and asks for the height of all its lines (QFormLayout gave a
 * wrapped label only the field's height: «Картинка в / кадре», «Stream ID / (streamid)» were cut).
 * DEV_BRIEF «Labels»: a label never cuts its text - it wraps and its row grows. */
class WrapLabel : public QLabel {
public:
	WrapLabel(const QString &text, int width, QWidget *parent) : QLabel(text, parent)
	{
		setWordWrap(true);
		setFixedWidth(std::max(16, width));
		setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
		setAlignment(Qt::AlignLeft | Qt::AlignTop);
	}
	QSize sizeHint() const override { return {width(), heightForWidth(width())}; }
	QSize minimumSizeHint() const override { return sizeHint(); }

protected:
	void changeEvent(QEvent *e) override
	{
		QLabel::changeEvent(e);
		if (e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange)
			updateGeometry(); /* another scale: the height is asked again */
	}
};

/* a label of a settings row: its natural width up to ~24 characters, longer texts wrap onto more lines
 * (never widens the window past the screen, never cut) */
inline QLabel *RowLabel(const QString &text, QWidget *parent)
{
	QFontMetrics fm(parent ? parent->font() : QApplication::font());
	int natural = 0;
	for (const QString &line : text.split('\n'))
		natural = std::max(natural, fm.horizontalAdvance(line));
	const int cap = fm.averageCharWidth() * 24;
	return new WrapLabel(text, std::min(natural + 4, cap), parent);
}

/* every wrapped label of a window shows all of its text (demo check at 100 / 125 / 150 %): its height is at
 * least what its text needs at its width */
inline QStringList CutLabels(QWidget *top)
{
	QStringList out;
	for (QLabel *l : top->findChildren<QLabel *>()) {
		if (!l->isVisibleTo(top) || l->text().isEmpty() || l->width() <= 0)
			continue;
		if (l->wordWrap()) {
			const int need = l->heightForWidth(l->width());
			if (need > l->height() + 1)
				out << QString("«%1» %2×%3 needs %4 px").arg(l->text().left(40)).arg(l->width()).arg(l->height()).arg(need);
		}
	}
	return out;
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
		if (auto *a = host_->findChild<QLabel *>("senderAddress")) /* port, latency, passphrase typed: the address follows */
			a->setText(SenderAddress(true));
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
				QString text = i18n::TrCore(QString::fromUtf8(obs_property_list_item_name(p, i)), "Plugins");
				if (fmt == OBS_COMBO_FORMAT_INT && QString::fromUtf8(name) == myobs::hw::kSetting &&
				    obs_property_list_item_int(p, i) == myobs::hw::kAuto) { /* «Auto (NVIDIA …)»: which card that is */
					const std::string card = myobs::hw::AdapterName(myobs::hw::RenderAdapter());
					if (!card.empty())
						text += " (" + QString::fromStdString(card) + ")";
				}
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
		case OBS_PROPERTY_COLOR:
		case OBS_PROPERTY_COLOR_ALPHA: { /* a swatch with its value; a click opens the colour window (opacity too) */
			const bool alpha = obs_property_get_type(p) == OBS_PROPERTY_COLOR_ALPHA;
			auto *b = new QPushButton(host_);
			b->setObjectName("colorSwatch");
			auto show = [b, alpha](uint32_t abgr) {
				const QColor c((int)(abgr & 0xFF), (int)((abgr >> 8) & 0xFF), (int)((abgr >> 16) & 0xFF));
				const int a = alpha ? (int)((abgr >> 24) & 0xFF) : 255;
				b->setText(alpha ? QString("%1 · %2 %").arg(c.name().toUpper()).arg((int)std::lround(a * 100.0 / 255.0)) : c.name().toUpper());
				QPixmap px(14, 14);
				px.fill(c);
				b->setIcon(QIcon(px));
			};
			show((uint32_t)obs_data_get_int(original_, name));
			connect(b, &QPushButton::clicked, this, [this, p, name, b, alpha, show, label]() {
				const uint32_t abgr = (uint32_t)obs_data_get_int(original_, name);
				const QColor was((int)(abgr & 0xFF), (int)((abgr >> 8) & 0xFF), (int)((abgr >> 16) & 0xFF), alpha ? (int)((abgr >> 24) & 0xFF) : 255);
				const QColor c = QColorDialog::getColor(was, this, label, alpha ? QColorDialog::ShowAlphaChannel : QColorDialog::ColorDialogOptions());
				if (!c.isValid())
					return;
				const uint32_t v = ((uint32_t)(alpha ? c.alpha() : 255) << 24) | ((uint32_t)c.blue() << 16) | ((uint32_t)c.green() << 8) | (uint32_t)c.red();
				obs_data_set_int(original_, name, (long long)v);
				show(v);
				Changed(p);
			});
			w = b;
			break;
		}
		default:
			return; /* fonts, editable lists: added when an input needs them */
		}
		w->setEnabled(obs_property_enabled(p));
		const QString tip = i18n::TrCore(QString::fromUtf8(obs_property_long_description(p)), "Plugins");
		if (!tip.isEmpty())
			w->setToolTip(tip);
		form->addRow(RowLabel(label, host_), w);
		AddHints(form, QString::fromUtf8(name), w);
	}

	/* a grey line under a field: «Пример: …» */
	QLabel *Example(const QString &text)
	{
		auto *l = new QLabel(text, host_);
		l->setObjectName("fieldExample");
		l->setWordWrap(true);
		l->setTextInteractionFlags(Qt::TextSelectableByMouse);
		l->setStyleSheet("color: #8a8f97;");
		return l;
	}

	QString Str(const char *key) const { return QString::fromUtf8(obs_data_get_string(original_, key)); }

	/* the address the other side types in (SRT input): listener - the sender calls this computer; caller - the
	 * sender waits. shown: the passphrase hidden */
	QString SenderAddress(bool shown) const
	{
		const bool listener = Str("mode") != "caller";
		const int port = (int)obs_data_get_int(original_, "port");
		const int latency = (int)obs_data_get_int(original_, "latency");
		QString url;
		if (listener) {
			QString ip = Str("host").trimmed();
			if (ip.isEmpty()) {
				const std::vector<std::string> ips = myobs::LocalIPv4();
				ip = ips.empty() ? QString("127.0.0.1") : QString::fromStdString(ips.front());
			}
			url = QString("srt://%1:%2?mode=caller&latency=%3").arg(ip).arg(port).arg(latency);
		} else {
			url = QString("srt://:%1?mode=listener&latency=%2").arg(port).arg(latency);
		}
		const QString pass = Str("passphrase");
		if (!pass.isEmpty())
			url += "&passphrase=" + (shown ? QString(pass.size(), QChar(0x2022)) : pass);
		if (!Str("streamid").isEmpty())
			url += "&streamid=" + Str("streamid");
		return url;
	}

	/* hints of fields: grey examples (placeholder and «Пример:» with the whole address), «decode on» */
	void AddHints(QFormLayout *form, const QString &name, QWidget *w)
	{
		if (name == myobs::hw::kSetting) {
			auto *c = qobject_cast<QComboBox *>(w);
			QLabel *note = Example(TR("Properties", "Another graphics card than the one that draws the program: every frame is copied through memory (a little more load)."));
			note->setObjectName("decodeCrossNote");
			form->addRow("", note);
			auto update = [c, note]() {
				note->setVisible(c && myobs::hw::CrossesCards(c->currentData().toInt()));
			};
			update();
			if (c)
				connect(c, &QComboBox::currentIndexChanged, note, update);
			return;
		}
		if (QString::fromUtf8(obs_source_get_unversioned_id(source_)) != "myobs_net")
			return;
		const bool listener = Str("mode") != "caller";
		auto *edit = qobject_cast<QLineEdit *>(w);
		auto example = [&](const QString &placeholder, const QString &text) {
			if (edit && !placeholder.isEmpty())
				edit->setPlaceholderText(placeholder);
			form->addRow("", Example(TR("Properties", "Example: ") + text));
		};
		if (name == "host") {
			if (listener)
				example(TR("Properties", "empty — all network cards"),
					TR("Properties", "empty; or 192.168.1.10 — only this network card"));
			else
				example("192.168.1.50", TR("Properties", "192.168.1.50 or srt.example.com (without srt:// and the port)"));
		} else if (name == "port") {
			example("", TR("Properties", "9000 — the sender uses the same port"));
		} else if (name == "latency") {
			example("", TR("Properties", "200 (one building: 80–120, internet: 500–1000); the same on both sides"));
		} else if (name == "passphrase") {
			example(TR("Properties", "for example: MyShowSecret2026"),
				TR("Properties", "MyShowSecret2026 — the sender adds &passphrase=MyShowSecret2026"));
		} else if (name == "streamid") {
			example(TR("Properties", "usually empty"), TR("Properties", "live/cam1 — the sender adds &streamid=live/cam1"));
			/* the whole address for the other side, with every sign, and how to type it there */
			auto *box = new QWidget(host_);
			auto *v = new QVBoxLayout(box);
			v->setContentsMargins(0, 4, 0, 0);
			auto *title = new QLabel(listener ? TR("Properties", "<b>Address for the sender</b> (it calls this computer):")
							  : TR("Properties", "<b>The sender waits</b> (listener) — its settings:"),
						 box);
			title->setWordWrap(true);
			v->addWidget(title);
			auto *addr = new QLabel(SenderAddress(true), box);
			addr->setObjectName("senderAddress");
			addr->setWordWrap(true);
			addr->setTextInteractionFlags(Qt::TextSelectableByMouse);
			addr->setStyleSheet("font-family: Consolas, monospace;");
			v->addWidget(addr);
			auto *copy = new QPushButton(TR("Properties", "Copy the address for the sender"), box);
			copy->setObjectName("copySenderAddress");
			copy->setAutoDefault(false);
			copy->setToolTip(TR("Properties", "With this computer's IP, the port, the latency, the passphrase and the stream id"));
			auto *row = new QHBoxLayout();
			row->addWidget(copy);
			row->addStretch(1);
			v->addLayout(row);
			connect(copy, &QPushButton::clicked, this, [this, copy]() {
				QGuiApplication::clipboard()->setText(SenderAddress(false));
				copy->setText(TR("Properties", "Copied ✓"));
				QTimer::singleShot(1500, copy, [copy]() { copy->setText(TR("Properties", "Copy the address for the sender")); });
			});
			v->addWidget(Example(listener ? TR("Properties", "vMix: Output → SRT, Type Caller, Hostname = this computer's IP, Port, Latency (ms), Passphrase. Larix: Connections → New, URL srt://IP:9000, Mode Caller. OBS: Settings → Stream → Custom, Server srt://IP:9000?mode=caller&latency=200000 (OBS counts latency in microseconds).")
						      : TR("Properties", "vMix: Output → SRT, Type Listener, Port. OBS: Server srt://:9000?mode=listener&latency=200000. MyOBS calls the address and port above.")));
			v->addWidget(Example(TR("Properties", "To this same computer: SRT output of MyOBS (Settings → NDI / SRT outputs) — Caller, address 127.0.0.1, port 9000; this input — Listener, port 9000.")));
			form->addRow(box);
		} else if (name == "url") {
			example("srt://192.168.1.50:9000?mode=caller&latency=200",
				TR("Properties", "srt://192.168.1.50:9000?mode=caller&latency=200 · srt://:9000?mode=listener · srt://192.168.1.50:9000?mode=caller&latency=200&passphrase=MyShowSecret2026&streamid=live/cam1 · rtmp://server/app/key · rtsp://192.168.1.60:554/stream1"));
		}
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
