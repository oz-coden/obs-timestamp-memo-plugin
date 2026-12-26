#pragma once
class RecordingSession;
class ExporterRegistry;
struct AutoExportConfig;

// JSON is the editable document. Other formats are independent snapshots.
bool export_snapshots(const RecordingSession &session, const AutoExportConfig &config,
		      const ExporterRegistry &exporters);
