#include "plugin-config.hpp"

#include <QSettings>
#include <QDir>
#include <QColor>
#include <QFileInfo>

namespace {
constexpr int schema_version = 2;
PluginSettings read_settings(QSettings &settings, PluginSettings value)
{
	settings.beginGroup("Markers");
	for (int i = 0; i < 4; ++i) {
		QString prefix = QString("marker_%1_").arg(i + 1);
		QString label =
			settings.value(prefix + "label", QString::fromStdString(value.marker_types[i].label)).toString();
		QString color =
			settings.value(prefix + "color", QString::fromStdString(value.marker_types[i].color)).toString();
		value.marker_types[i].label = label.toStdString();
		if (QColor(color).isValid())
			value.marker_types[i].color = QColor(color).name().toStdString();
	}
	settings.endGroup();

	settings.beginGroup("AutoExport");
	value.auto_export.json = settings.value("json", value.auto_export.json).toBool();
	value.auto_export.csv = settings.value("csv", value.auto_export.csv).toBool();
	value.auto_export.edl = settings.value("edl", value.auto_export.edl).toBool();
	value.auto_export.srt = settings.value("srt", value.auto_export.srt).toBool();
	value.auto_export.vtt = settings.value("vtt", value.auto_export.vtt).toBool();
	value.auto_export.youtube = settings.value("youtube", value.auto_export.youtube).toBool();
	value.auto_export.markdown = settings.value("markdown", value.auto_export.markdown).toBool();
	value.auto_export.xml = settings.value("xml", value.auto_export.xml).toBool();
	settings.endGroup();

	settings.beginGroup("General");
	value.show_status_bar_notification =
		settings.value("show_status_bar_notification", value.show_status_bar_notification).toBool();
	settings.endGroup();
	return value;
}
} // namespace

bool PluginConfig::load()
{
	if (file_path_.empty())
		return false;
	const auto path = QString::fromStdString(file_path_);
	auto candidate = defaults_;
	if (QFileInfo::exists(path)) {
		QSettings settings(path, QSettings::IniFormat);
		if (settings.value("SchemaVersion").toInt() != schema_version)
			return false;
		candidate = read_settings(settings, defaults_);
		if (settings.status() != QSettings::NoError)
			return false;
	}
	values_ = std::move(candidate);
	emit configChanged();
	return true;
}

bool PluginConfig::save(const PluginSettings &value)
{
	QFileInfo file(QString::fromStdString(file_path_));
	if (file_path_.empty() || !file.dir().mkpath("."))
		return false;
	QSettings settings(file.filePath(), QSettings::IniFormat);
	settings.setAtomicSyncRequired(true);
	settings.setValue("SchemaVersion", schema_version);

	settings.beginGroup("Markers");
	for (int i = 0; i < 4; ++i) {
		QString prefix = QString("marker_%1_").arg(i + 1);
		// Keep unmodified labels in the current OBS language on the next launch.
		if (value.marker_types[i].label == defaults_.marker_types[i].label)
			settings.remove(prefix + "label");
		else
			settings.setValue(prefix + "label", QString::fromStdString(value.marker_types[i].label));
		settings.setValue(prefix + "color", QString::fromStdString(value.marker_types[i].color));
	}
	settings.endGroup();

	settings.beginGroup("AutoExport");
	settings.setValue("json", value.auto_export.json);
	settings.setValue("csv", value.auto_export.csv);
	settings.setValue("edl", value.auto_export.edl);
	settings.setValue("srt", value.auto_export.srt);
	settings.setValue("vtt", value.auto_export.vtt);
	settings.setValue("youtube", value.auto_export.youtube);
	settings.setValue("markdown", value.auto_export.markdown);
	settings.setValue("xml", value.auto_export.xml);
	settings.endGroup();

	settings.beginGroup("General");
	settings.setValue("show_status_bar_notification", value.show_status_bar_notification);
	settings.endGroup();

	settings.sync();
	if (settings.status() != QSettings::NoError)
		return false;
	values_ = value;
	emit configChanged();
	return true;
}
