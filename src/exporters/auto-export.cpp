#include "auto-export.hpp"
#include "exporter-registry.hpp"
#include "plugin-settings.hpp"
#include <QFile>
#include <QFileInfo>
#include <QDir>

namespace {
bool export_one(const RecordingSession &session, const QFileInfo &video, IExporter &exporter)
{
	auto dir = video.dir();
	if (!dir.mkpath("."))
		return false;
	const auto stem = video.completeBaseName();
	const auto ext = QString::fromStdString(exporter.get_file_extension());
	const auto alternate = stem + ".timestamp-memo." + QString::fromStdString(session.session_id());
	for (int attempt = 0; attempt < 1000; ++attempt) {
		const auto base =
			attempt == 0 ? stem : (attempt == 1 ? alternate : alternate + "." + QString::number(attempt));
		const auto path = dir.filePath(base + "." + ext);
		QFile reservation(path);
		if (!reservation.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
			if (QFile::exists(path))
				continue;
			return false;
		}
		reservation.close();
		if (exporter.export_to_file(session, path.toStdString()))
			return true;
		reservation.remove();
		return false;
	}
	return false;
}
} // namespace

bool export_snapshots(const RecordingSession &session, const AutoExportConfig &config,
		      const ExporterRegistry &exporters)
{
	if (session.get_markers().empty())
		return true;
	const QFileInfo video(QString::fromStdString(session.video_path()));
	bool success = true;
	const auto write = [&](bool enabled, const char *id) {
		if (!enabled)
			return;
		const auto exporter = exporters.find_by_id(id);
		if (session.video_path().empty() || !exporter || !export_one(session, video, *exporter))
			success = false;
	};
	write(config.csv, "csv");
	write(config.edl, "edl");
	write(config.srt, "srt");
	write(config.vtt, "vtt");
	write(config.youtube, "youtube");
	write(config.markdown, "markdown");
	write(config.xml, "xml");
	return success;
}
