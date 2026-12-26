#pragma once
#include "translation.hpp"

#include "memo-marker.hpp"
#include "recording-session.hpp"
#include "recording-timeline.hpp"
#include "session-store.hpp"
#include "timecode-helper.hpp"

#include <memory>
#include <string>
#include <vector>
#include <optional>
#include <QObject>
#include <QTimer>
#include "recording-gateway.hpp"
#include "notification.hpp"
#include "marker-edit-history.hpp"
#include "unsaved-documents.hpp"

class PluginConfig;
class ExporterRegistry;

class SessionController : public QObject {
	Q_OBJECT

public:
	SessionController(RecordingGateway &bridge, PluginConfig &config, SessionStore &store,
			  ExporterRegistry &exporters);
	~SessionController() override;
	void notify(const QString &message, int timeout = 3000,
		    NotificationSeverity severity = NotificationSeverity::Info)
	{
		emit notificationRequested(message, timeout, severity);
	}
	void notify(const char *key, int timeout = 3000) { notify(memo::text(key), timeout); }
	void warn(const QString &message, int timeout = 5000)
	{
		notify(message, timeout, NotificationSeverity::Warning);
	}
	void warn(const char *key, int timeout = 5000) { warn(memo::text(key), timeout); }
	QString document_title() const;

	void initialize();
	void shutdown();

	// Session inspection
	const RecordingSession &session() const { return session_; }
	uint64_t document_revision() const { return document_revision_; }
	bool is_recording() const;
	bool is_paused() const;
	uint64_t current_record_ms() const;
	std::string current_video_path() const;

	// User Actions
	bool trigger_quick_marker(int type_index, const std::string &comment = "");
	bool add_memo_marker(const std::string &comment, int type_index = 0);
	bool update_marker_type(uint32_t id, int type_index);
	bool update_marker_data(uint32_t id, const std::string &label, const std::string &color,
				const std::string &comment);
	bool delete_marker(uint32_t id);
	void clear_markers();
	bool undo();
	bool redo();
	bool can_undo() const { return history_.undo_command() != nullptr; }
	bool can_redo() const { return history_.redo_command() != nullptr; }

	// Persistence / File ops
	bool load_from_json(const std::string &path);
	const QString &document_error() const { return document_error_; }
	bool recover_from_cache(const std::string &cache_path);
	const std::vector<UnsavedDocument> &unsaved_documents() const { return unsaved_.entries(); }
	bool has_unsaved_current() const { return document_unsaved_ && !owns_live_segment(); }
	bool can_stamp() const { return is_recording() && !capture_blocked(); }
	bool read_unsaved_document(uint64_t id, RecordingSession &document) const
	{
		return unsaved_.read(id, document);
	}
	bool save_unsaved_document(uint64_t id, const std::string &path);
	bool owns_recovery_path(const std::string &path) const;
	bool save_current_document(const std::string &path);
	bool discard_unsaved_document(uint64_t id);

	// Periodic / Polling
	void check_recording_file_changed();

signals:
	void notificationRequested(const QString &message, int timeout, NotificationSeverity severity);
	void markerAdded(const MemoMarker &marker, int row);
	void markerUpdated(const MemoMarker &marker, int row);
	void markerRemoved(uint32_t id, int row);
	void markersReset(const std::vector<MemoMarker> &markers, const VideoFrameRate &fps);

	void sessionStarted(const QString &videoPath);
	void sessionPaused();
	void sessionResumed();
	void sessionStopped(const QString &jsonPath);
	void videoPathResolved(const QString &newVideoPath);

	void focusMemoInputRequested();
	void unsavedDocumentsChanged();
	void recordTimeChanged(uint64_t milliseconds);
	void editHistoryChanged();

private:
	void onRecordingStarted();
	void onRecordingPaused();
	void onRecordingUnpaused();
	void onRecordingStopped();
	struct SegmentResult {
		std::string json_path;
		bool empty = false;
		bool ok = false;
	};
	SegmentResult finish_segment();
	void onRecordingFileSplit(const QString &path, uint64_t boundary_ns);
	void persist_edits();
	void check_journal();
	void resolve_path(const std::string &path);
	RecordingSnapshot poll_recording_state();
	uint64_t current_frame(uint64_t presentation_ns) const;

	RecordingSession session_;
	uint64_t document_revision_ = 0;
	RecordingTimeline timeline_;
	RecordingGateway &bridge_;
	PluginConfig &config_;
	SessionStore &store_;
	ExporterRegistry &exporters_;
	QTimer poll_timer_;
	std::string history_path_;
	bool recovered_ = false;
	QString document_error_;
	bool apply_marker_update(const MemoMarker &candidate);
	void record_edit(MarkerEditHistory::Command command);
	bool apply_history(bool forward);
	MarkerEditHistory history_;
	enum class DocumentSource { Json, Journal };
	bool open_document(std::string path, DocumentSource source);
	void start_document(const RecordingSnapshot &capture, std::vector<MemoMarker> markers = {});
	bool initialized_ = false;
	bool journal_warning_shown_ = false;
	UnsavedDocuments unsaved_;
	bool document_unsaved_ = false;
	// Waiting retains a previous document. A suspended split already owns
	// the current segment, including any markers moved across its boundary.
	enum class Capture { Enabled, WaitingForDocument, Suspended };
	Capture capture_state_ = Capture::Enabled;
	bool owns_live_segment() const { return is_recording() && capture_state_ != Capture::WaitingForDocument; }
	bool capture_blocked() const { return capture_state_ != Capture::Enabled; }
	RecordingSnapshot pending_capture_;
	bool preserve_current_document(bool split_partition = false);
	void resume_capture();
	void warn_capture_suspended();
};
