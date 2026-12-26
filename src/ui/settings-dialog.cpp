#include "translation.hpp"
#include "settings-dialog.hpp"
#include "plugin-config.hpp"

#include <QColorDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QVBoxLayout>
#include <QPointer>

SettingsDialog::SettingsDialog(PluginConfig &config, QWidget *parent) : QDialog(parent), config_(config)
{
	setWindowTitle(memo::text("Timestamp Memo - Settings"));
	setMinimumWidth(440);
	setup_ui();
	load_values(config_.values());
}

void SettingsDialog::setup_ui()
{
	auto *main_layout = new QVBoxLayout(this);

	auto *grp_markers = new QGroupBox(memo::text("Marker Configuration (4 Slots)"), this);
	auto *markers_layout = new QVBoxLayout(grp_markers);

	marker_slots_.resize(4);
	for (int i = 0; i < 4; ++i) {
		auto *row_layout = new QHBoxLayout();
		auto *lbl = new QLabel(memo::text("Marker %1:").arg(i + 1), this);

		auto *edit = new QLineEdit(this);
		edit->setPlaceholderText(memo::text("Label for Marker %1").arg(i + 1));

		auto *color_btn = new QPushButton(this);
		color_btn->setFixedWidth(60);
		color_btn->setText(memo::text("Color"));

		connect(color_btn, &QPushButton::clicked, this, [this, i]() { onPickColor(i); });

		row_layout->addWidget(lbl);
		row_layout->addWidget(edit);
		row_layout->addWidget(color_btn);

		markers_layout->addLayout(row_layout);

		marker_slots_[i].label_edit = edit;
		marker_slots_[i].color_btn = color_btn;
	}
	main_layout->addWidget(grp_markers);

	auto *grp_auto = new QGroupBox(memo::text("Auto-Export on Recording Stop"), this);
	auto *auto_layout = new QVBoxLayout(grp_auto);

	chk_auto_json_ = new QCheckBox(memo::text("Automatically save final marker state as JSON (*.json)"), this);
	chk_auto_csv_ = new QCheckBox(memo::text("Export CSV (*.csv) - Spreadsheet / marker list"), this);
	chk_auto_edl_ = new QCheckBox(memo::text("Export CMX 3600 EDL (*.edl) - Timecode Markers"), this);
	chk_auto_srt_ = new QCheckBox(memo::text("Export SubRip Subtitle (*.srt) - Subtitles"), this);
	chk_auto_vtt_ = new QCheckBox(memo::text("Export WebVTT Subtitle (*.vtt) - HTML5 Video"), this);
	chk_auto_youtube_ = new QCheckBox(memo::text("Export YouTube Chapters (*.chapters.txt)"), this);
	chk_auto_markdown_ = new QCheckBox(memo::text("Export Markdown Document (*.md)"), this);
	chk_auto_xml_ = new QCheckBox(memo::text("Export FCP-style XML (*.xml) - NLE compatibility unverified"), this);

	chk_auto_json_->setToolTip(memo::text(
		"When off, edits still update recovery journals. Save JSON explicitly from Unsaved or Export."));
	auto_layout->addWidget(chk_auto_json_);
	auto_layout->addWidget(chk_auto_csv_);
	auto_layout->addWidget(chk_auto_edl_);
	auto_layout->addWidget(chk_auto_srt_);
	auto_layout->addWidget(chk_auto_vtt_);
	auto_layout->addWidget(chk_auto_youtube_);
	auto_layout->addWidget(chk_auto_markdown_);
	auto_layout->addWidget(chk_auto_xml_);
	main_layout->addWidget(grp_auto);

	auto *grp_general = new QGroupBox(memo::text("General Options"), this);
	auto *gen_layout = new QVBoxLayout(grp_general);
	chk_status_bar_ = new QCheckBox(memo::text("Show ordinary status notifications (warnings always shown)"), this);
	gen_layout->addWidget(chk_status_bar_);
	main_layout->addWidget(grp_general);

	auto *btn_layout = new QHBoxLayout();

	auto *btn_reset = new QPushButton(memo::text("Reset to Defaults"), this);
	connect(btn_reset, &QPushButton::clicked, this, &SettingsDialog::onResetDefaultsClicked);
	btn_layout->addWidget(btn_reset);

	btn_layout->addStretch();

	auto *btn_cancel = new QPushButton(memo::text("Cancel"), this);
	connect(btn_cancel, &QPushButton::clicked, this, &SettingsDialog::reject);

	auto *btn_save = new QPushButton(memo::text("Save Settings"), this);
	btn_save->setDefault(true);
	connect(btn_save, &QPushButton::clicked, this, &SettingsDialog::onSaveClicked);

	btn_layout->addWidget(btn_cancel);
	btn_layout->addWidget(btn_save);
	main_layout->addLayout(btn_layout);
}

void SettingsDialog::load_values(const PluginSettings &cfg)
{
	for (size_t i = 0; i < cfg.marker_types.size(); ++i) {
		marker_slots_[i].label_edit->setText(QString::fromStdString(cfg.marker_types[i].label));
		marker_slots_[i].current_color = QString::fromStdString(cfg.marker_types[i].color);
		marker_slots_[i].color_btn->setStyleSheet(
			QString("background-color: %1; color: %2; font-weight: bold; border-radius: 3px;")
				.arg(marker_slots_[i].current_color)
				.arg(QColor(marker_slots_[i].current_color).lightness() > 130 ? "#000000" : "#ffffff"));
	}

	chk_auto_json_->setChecked(cfg.auto_export.json);
	chk_auto_csv_->setChecked(cfg.auto_export.csv);
	chk_auto_edl_->setChecked(cfg.auto_export.edl);
	chk_auto_srt_->setChecked(cfg.auto_export.srt);
	chk_auto_vtt_->setChecked(cfg.auto_export.vtt);
	chk_auto_youtube_->setChecked(cfg.auto_export.youtube);
	chk_auto_markdown_->setChecked(cfg.auto_export.markdown);
	chk_auto_xml_->setChecked(cfg.auto_export.xml);

	chk_status_bar_->setChecked(cfg.show_status_bar_notification);
}

void SettingsDialog::onResetDefaultsClicked()
{
	QPointer<SettingsDialog> guard(this);
	auto res = QMessageBox::question(this, memo::text("Reset Settings"),
					 memo::text("Reset all settings to default values?"),
					 QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
	if (!guard || res != QMessageBox::Yes)
		return;

	load_values(config_.defaults());
}

void SettingsDialog::onPickColor(int index)
{
	QPointer<SettingsDialog> guard(this);
	if (index < 0 || index >= static_cast<int>(marker_slots_.size()))
		return;

	QColor initial(marker_slots_[index].current_color);
	QColor color = QColorDialog::getColor(initial, this, memo::text("Select Color for Marker %1").arg(index + 1));
	if (guard && color.isValid()) {
		marker_slots_[index].current_color = color.name();
		marker_slots_[index].color_btn->setStyleSheet(
			QString("background-color: %1; color: %2; font-weight: bold; border-radius: 3px;")
				.arg(color.name())
				.arg(color.lightness() > 130 ? "#000000" : "#ffffff"));
	}
}

void SettingsDialog::onSaveClicked()
{
	auto cfg = config_.values();

	for (int i = 0; i < 4 && i < static_cast<int>(marker_slots_.size()); ++i) {
		QString label = marker_slots_[i].label_edit->text().trimmed();
		if (label.isEmpty()) {
			label = QString::fromStdString(config_.defaults().marker_types[i].label);
		}
		cfg.marker_types[i].label = label.toStdString();
		cfg.marker_types[i].color = marker_slots_[i].current_color.toStdString();
	}

	cfg.auto_export.json = chk_auto_json_->isChecked();
	cfg.auto_export.csv = chk_auto_csv_->isChecked();
	cfg.auto_export.edl = chk_auto_edl_->isChecked();
	cfg.auto_export.srt = chk_auto_srt_->isChecked();
	cfg.auto_export.vtt = chk_auto_vtt_->isChecked();
	cfg.auto_export.youtube = chk_auto_youtube_->isChecked();
	cfg.auto_export.markdown = chk_auto_markdown_->isChecked();
	cfg.auto_export.xml = chk_auto_xml_->isChecked();

	cfg.show_status_bar_notification = chk_status_bar_->isChecked();

	if (!config_.save(cfg)) {
		QMessageBox::warning(this, memo::text("Settings Error"),
				     memo::text("Could not save settings. Your previous settings remain active."));
		return;
	}

	accept();
}
