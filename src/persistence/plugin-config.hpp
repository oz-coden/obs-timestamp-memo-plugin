#pragma once
#include "plugin-settings.hpp"
#include <QObject>
#include <string>
#include <utility>

class PluginConfig : public QObject {
	Q_OBJECT
public:
	explicit PluginConfig(std::string path, PluginSettings defaults = {})
		: file_path_(std::move(path)),
		  defaults_(std::move(defaults)),
		  values_(defaults_)
	{
	}
	bool load();
	bool save(const PluginSettings &candidate);
	const PluginSettings &values() const { return values_; }
	const PluginSettings &defaults() const { return defaults_; }
signals:
	void configChanged();

private:
	const std::string file_path_;
	const PluginSettings defaults_;
	PluginSettings values_;
};
