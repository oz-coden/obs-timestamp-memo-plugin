#include "translation.hpp"
#include <obs-module.h>
#include <QByteArray>

QString memo::text(const char *source)
{
	// OBS decodes escapes in values but keeps them in lookup keys.
	QByteArray key(source);
	key.replace("\n", "\\n");
	key.replace("\r", "\\r");
	key.replace("\t", "\\t");
	key.replace("\"", "\\\"");
	const auto *translated = obs_module_text(key.constData());
	return QString::fromUtf8(translated && key != translated ? translated : source);
}
