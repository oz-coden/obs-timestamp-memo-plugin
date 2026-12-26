#include "plugin-runtime.hpp"
#include "translation.hpp"

namespace {
PluginSettings localized_defaults()
{
	PluginSettings settings;
	for (auto &marker : settings.marker_types)
		marker.label = memo::text(marker.label.c_str()).toStdString();
	return settings;
}
} // namespace

PluginRuntime::PluginRuntime(QMainWindow &main)
	: config(bridge.config_path("settings.ini"), localized_defaults()),
	  store(bridge.recovery_cache_directory()),
	  controller(bridge, config, store, exporters),
	  notifier(main, config)
{
	QObject::connect(&controller, &SessionController::notificationRequested, &notifier, &StatusNotifier::notify,
			 Qt::AutoConnection);
	notifier.initialize();
	controller.initialize();
}
void PluginRuntime::shutdown()
{
	controller.shutdown();
	notifier.shutdown();
}
