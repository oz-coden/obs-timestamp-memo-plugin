#include "translation.hpp"
#include "session-controller.hpp"
#include "exporter-registry.hpp"
#include "plugin-config.hpp"
#include <QDateTime>
#include <QUuid>

#include "auto-export.hpp"
#include <QFileInfo>
#include <QCoreApplication>
#include <QEvent>
#include <utility>

bool SessionController::preserve_current_document(bool split_partition)
{
	if (!document_unsaved_)
		return true;
	if (!unsaved_.retain(session_, split_partition)) {
		warn_capture_suspended();
		return false;
	}
	document_unsaved_ = false;
	emit unsavedDocumentsChanged();
	return true;
}

void SessionController::warn_capture_suspended()
{
	warn("Unsaved document limit reached. OBS recording continues, but marker capture is suspended. "
	     "Use Unsaved to save a document and resume capture.",
	     10000);
}

bool SessionController::owns_recovery_path(const std::string &path) const
{
	return SessionStore::same_file(path, store_.cache_path()) || unsaved_.find_by_path(path);
}

bool SessionController::save_unsaved_document(uint64_t id, const std::string &path)
{
	RecordingSession document;
	if (path.empty() || owns_recovery_path(path) || !read_unsaved_document(id, document) ||
	    !exporters_.export_by_id("json", document, path))
		return false;
	unsaved_.acknowledge_saved(id, path);
	resume_capture();
	emit unsavedDocumentsChanged();
	return true;
}

bool SessionController::save_current_document(const std::string &path)
{
	if (path.empty() || owns_recovery_path(path) || owns_live_segment() ||
	    !exporters_.export_by_id("json", session_, path))
		return false;
	store_.acknowledge_saved(path);
	document_unsaved_ = false;
	resume_capture();
	emit unsavedDocumentsChanged();
	return true;
}

void SessionController::resume_capture()
{
	if (!capture_blocked() || !timeline_.active())
		return;
	if (capture_state_ == Capture::Suspended) {
		// A delayed split already created this segment with carried markers.
		// Resume in place so subsequent stamps share its journal and identity.
		if (unsaved_.over_limit())
			return;
		capture_state_ = Capture::Enabled;
	} else {
		start_document(pending_capture_);
		if (capture_blocked())
			return;
		emit markersReset(session_.get_markers(), session_.frame_rate());
		emit videoPathResolved(QString::fromStdString(session_.video_path()));
	}
	notify("Marker capture resumed. Earlier unsaved documents remain available in Unsaved.", 5000);
	check_journal();
}

SessionController::SessionController(RecordingGateway &bridge, PluginConfig &config, SessionStore &store,
				     ExporterRegistry &exporters)
	: bridge_(bridge),
	  config_(config),
	  store_(store),
	  exporters_(exporters),
	  unsaved_(store)
{
	poll_timer_.setInterval(250);
	connect(&poll_timer_, &QTimer::timeout, this, &SessionController::check_recording_file_changed);
}

SessionController::~SessionController()
{
	shutdown();
}

void SessionController::initialize()
{
	if (initialized_)
		return;

	auto &bridge = bridge_;
	if (!config_.load())
		warn("Warning: Settings could not be loaded. Current defaults remain active.", 5000);
	unsaved_.discover();
	emit unsavedDocumentsChanged();

	connect(&bridge, &RecordingGateway::recordingStarted, this, &SessionController::onRecordingStarted);
	connect(&bridge, &RecordingGateway::recordingPaused, this, &SessionController::onRecordingPaused);
	connect(&bridge, &RecordingGateway::recordingUnpaused, this, &SessionController::onRecordingUnpaused);
	connect(&bridge, &RecordingGateway::recordingStopped, this, &SessionController::onRecordingStopped);
	connect(&bridge, &RecordingGateway::recordingFileChanged, this, &SessionController::onRecordingFileSplit);
	connect(&bridge, &RecordingGateway::focusMemoRequested, this, &SessionController::focusMemoInputRequested);
	connect(&bridge, &RecordingGateway::integrationWarning, this,
		[this](const QString &message) { warn(message); });

	connect(&bridge, &RecordingGateway::quickMarkerRequested, this,
		[this](int index) { trigger_quick_marker(index); });

	initialized_ = true;
	bridge.initialize();
	poll_timer_.start();

	if (bridge.snapshot().recording) {
		onRecordingStarted();
	}
}

void SessionController::shutdown()
{
	if (!initialized_)
		return;

	auto &bridge = bridge_;
	bridge.drain_pending_events();
	// Resolve a late recording path while the output is still attached.
	onRecordingStopped();
	initialized_ = false;
	poll_timer_.stop();
	disconnect(&bridge, nullptr, this, nullptr);
	bridge.shutdown();
	QCoreApplication::removePostedEvents(this, QEvent::MetaCall);
	preserve_current_document();
	if (!unsaved_.persist())
		warn("Warning: Unsaved markers remain only in memory. All recovery storage failed. "
		     "Save them before closing OBS.",
		     10000);
}

bool SessionController::is_recording() const
{
	return timeline_.active();
}

bool SessionController::is_paused() const
{
	return timeline_.paused();
}

uint64_t SessionController::current_record_ms() const
{
	return TimecodeHelper::frame_index_to_ms(current_frame(bridge_.snapshot().presentation_ns),
						 session_.frame_rate());
}

uint64_t SessionController::current_frame(uint64_t presentation_ns) const
{
	return TimecodeHelper::ns_to_frame_index(timeline_.relative_ns(presentation_ns), session_.frame_rate());
}

std::string SessionController::current_video_path() const
{
	return session_.video_path();
}

bool SessionController::trigger_quick_marker(int type_index, const std::string &comment)
{
	if (!initialized_ || !timeline_.active()) {
		warn("Not recording! Cannot stamp marker.", 2000);
		return false;
	}
	if (capture_blocked()) {
		warn("Marker capture is suspended. Save an unsaved document first.", 5000);
		return false;
	}

	const auto capture = poll_recording_state();
	if (!timeline_.active() || capture_blocked())
		return false;
	if (!capture.clock_ready) {
		warn("Recording time is not calibrated yet. Try stamping again after the first video packet.", 5000);
		return false;
	}

	const auto result = editor_.stamp(current_frame(capture.presentation_ns), type_index, comment, is_paused(),
					  QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString(),
					  config_.values().marker_types);
	if (result.status == MarkerEditor::Status::IdExhausted) {
		warn("Marker ID range exhausted. Save this document before starting a new one.", 5000);
		return false;
	}
	if (result.changes.empty())
		return false;
	const auto row = result.changes.front().row;
	const auto marker = session_.get_markers()[row];
	store_.record_stamp(session_);
	document_unsaved_ = true;
	const auto revision = ++document_revision_;
	publish_history(result.status);

	const auto msg = memo::text("[%1] %2%3 Recorded")
				 .arg(QString::fromStdString(marker.label),
				      QString::fromStdString(marker.active_timecode(session_.frame_rate())),
				      marker.is_paused ? memo::text(" (Paused)") : QString());
	notify(msg, 3000);
	check_journal();
	if (revision == document_revision_)
		emit markerAdded(marker, static_cast<int>(row));
	else
		emit markersReset(session_.get_markers(), session_.frame_rate());
	return true;
}

bool SessionController::add_memo_marker(const std::string &comment, int type_index)
{
	return trigger_quick_marker(type_index, comment);
}

bool SessionController::update_marker_type(uint32_t id, int type)
{
	return finish_edit(editor_.update_type(id, type, config_.values().marker_types));
}

bool SessionController::update_marker_data(uint32_t id, const std::string &label, const std::string &color,
					   const std::string &comment)
{
	return finish_edit(editor_.update_data(id, label, color, comment));
}

bool SessionController::delete_marker(uint32_t id)
{
	return finish_edit(editor_.remove(id));
}

void SessionController::clear_markers()
{
	finish_edit(editor_.clear());
}

bool SessionController::undo()
{
	return finish_edit(editor_.undo(), true);
}

bool SessionController::redo()
{
	return finish_edit(editor_.redo(), true);
}

void SessionController::publish_history(MarkerEditor::Status status)
{
	if (status == MarkerEditor::Status::HistoryLimit)
		warn("This edit exceeds the Undo history limit. Earlier Undo history was cleared.");
	emit editHistoryChanged();
}

bool SessionController::finish_edit(const MarkerEditor::Result &result, bool replay)
{
	if (result.status == MarkerEditor::Status::HistoryConflict)
		warn("The edit could not be restored. The current document was retained.");
	if (result.changes.empty())
		return false;

	using Operation = MarkerEditor::Operation;
	const auto &markers = session_.get_markers();
	if (timeline_.active()) {
		for (const auto &change : result.changes) {
			switch (change.operation) {
			case Operation::Insert:
				store_.record_add(markers[change.row], change.row);
				break;
			case Operation::Update:
				store_.record_update(markers[change.row]);
				break;
			case Operation::Remove:
				store_.record_delete(change.id);
				break;
			case Operation::Clear:
				store_.record_clear();
				break;
			}
		}
	}
	const auto revision = ++document_revision_;
	persist_edits();
	// Saving can emit synchronous notifications. Never address a row from
	// this edit if a notification triggered a different document revision.
	const auto &change = result.changes.front();
	if (document_revision_ != revision || replay || change.operation == Operation::Clear)
		emit markersReset(markers, session_.frame_rate());
	else if (change.operation == Operation::Update)
		emit markerUpdated(markers[change.row], static_cast<int>(change.row));
	else if (change.operation == Operation::Remove)
		emit markerRemoved(change.id, static_cast<int>(change.row));
	publish_history(result.status);
	return true;
}

bool SessionController::load_from_json(const std::string &path)
{
	return open_document(path, DocumentSource::Json);
}

bool SessionController::recover_from_cache(const std::string &path)
{
	return open_document(path, DocumentSource::Journal);
}

bool SessionController::open_document(std::string path, DocumentSource source)
{
	document_error_.clear();
	if (is_recording() || store_.journaling())
		return false;
	SessionStore reader;
	RecordingSession document;
	const bool recovery = source == DocumentSource::Journal;
	// Read a retained journal through its original path, even if the user
	// picked a symlink. A stale journal must never replace newer edits.
	const auto *owner = unsaved_.find_by_path(path);
	const bool current = SessionStore::same_file(path, store_.cache_path());
	if (current && recovery && document_unsaved_ && store_.journal_healthy() &&
	    QFileInfo::exists(QString::fromStdString(store_.cache_path())))
		return true;
	if (current || (owner && (!recovery || owner->memory || owner->recovery_path != owner->journal_path))) {
		document_error_ = memo::text(
			"This recovery file is in use. Save the document as JSON from Unsaved before reopening it.");
		return false;
	}
	const auto retained_id = owner ? owner->id : 0;
	const bool loaded = recovery ? reader.recover(owner ? owner->journal_path : path, document)
				     : reader.load(path, document);
	if (!loaded || !preserve_current_document() || !store_.adopt_read(std::move(reader))) {
		document_error_ = reader.last_error();
		return false;
	}
	if (retained_id)
		unsaved_.release(retained_id);
	session_ = std::move(document);
	editor_.reset_history();
	++document_revision_;
	history_path_ = std::move(path);
	recovered_ = recovery;
	document_unsaved_ = recovery && !session_.get_markers().empty();
	emit unsavedDocumentsChanged();
	emit editHistoryChanged();
	emit markersReset(session_.get_markers(), session_.frame_rate());
	return true;
}

void SessionController::persist_edits()
{
	document_unsaved_ = true;
	if (timeline_.active()) {
		check_journal();
	} else if (session_.get_markers().empty() && history_path_.empty() && store_.source_path().empty()) {
		// No persisted document to update. A subsequent Undo can create it.
		document_unsaved_ = false;
		if (!store_.discard_cache())
			warn("Could not remove the empty recording journal.");
	} else if (config_.values().auto_export.json) {
		document_unsaved_ = !store_.save_edits(session_);
		if (document_unsaved_)
			warn("Warning: Failed to save edited markers. Use Unsaved to save JSON elsewhere.", 5000);
	} else if (!store_.save_recovery_snapshot(session_)) {
		warn("Could not save recovery data for edited markers. Use Unsaved to save JSON elsewhere.");
	}
	emit unsavedDocumentsChanged();
}

void SessionController::check_journal()
{
	if (!capture_blocked() && !session_.get_markers().empty() && !store_.journal_healthy() &&
	    !journal_warning_shown_) {
		journal_warning_shown_ = true;
		warn("Warning: Recovery cache could not be written. Export JSON to preserve markers.", 5000);
	}
}

void SessionController::resolve_path(const std::string &path)
{
	if (!owns_live_segment() || !session_.video_path().empty() || path.empty())
		return;
	session_.set_video_path(path);
	++document_revision_;
	if (store_.journaling()) {
		store_.record_video_path(path);
		check_journal();
	}
	emit videoPathResolved(QString::fromStdString(path));
}

void SessionController::check_recording_file_changed()
{
	if (is_recording())
		poll_recording_state();
}
RecordingSnapshot SessionController::poll_recording_state()
{
	bridge_.drain_pending_events();
	const auto capture = bridge_.snapshot();
	if (!is_recording())
		return capture;
	resolve_path(capture.path);
	if (!capture_blocked())
		session_.set_initial_video_format(capture.fps, capture.width, capture.height);
	emit recordTimeChanged(
		TimecodeHelper::frame_index_to_ms(current_frame(capture.presentation_ns), session_.frame_rate()));
	return capture;
}

void SessionController::onRecordingStarted()
{
	if (!initialized_ || timeline_.active())
		return;
	const auto capture = bridge_.snapshot();
	timeline_.start();
	start_document(capture);
	if (capture.paused)
		timeline_.pause();
	journal_warning_shown_ = false;

	emit markersReset(session_.get_markers(), session_.frame_rate());
	emit sessionStarted(QString::fromStdString(capture.path));
	if (!capture_blocked())
		notify("Recording started", 2000);
	check_journal();
}

void SessionController::onRecordingPaused()
{
	if (!timeline_.pause())
		return;
	emit sessionPaused();
	notify("Recording paused", 2000);
}

void SessionController::onRecordingUnpaused()
{
	if (!timeline_.resume())
		return;
	emit sessionResumed();
	notify("Recording resumed", 2000);
}

SessionController::SegmentResult SessionController::finish_segment()
{
	if (capture_state_ == Capture::WaitingForDocument)
		return {{}, true, true};

	const auto options = config_.values().auto_export;
	SegmentResult result;
	result.empty = session_.get_markers().empty();
	result.ok = store_.finish(session_, options.json, &result.json_path);
	if (result.empty) {
		document_unsaved_ = false;
		return result;
	}
	document_unsaved_ = !(result.ok && options.json);
	if (!export_snapshots(session_, options, exporters_))
		result.ok = false;
	return result;
}

void SessionController::onRecordingStopped()
{
	if (!initialized_ || !timeline_.active())
		return;
	if (session_.video_path().empty())
		resolve_path(bridge_.snapshot().path);
	const auto result = finish_segment();
	timeline_.stop();
	capture_state_ = Capture::Enabled;
	emit sessionStopped(QString::fromStdString(result.json_path));
	emit unsavedDocumentsChanged();
	if (!result.ok) {
		warn("Recording stopped. Warning: Some marker files could not be saved. Check the OBS log.", 5000);
	} else if (result.empty) {
		notify("Recording stopped. No markers to save.");
	} else {
		notify(result.json_path.empty() ? "Recording stopped. Recovery data saved."
						: "Recording stopped. Markers saved.");
	}
}

void SessionController::onRecordingFileSplit(const QString &path, uint64_t boundary_ns)
{
	if (!initialized_ || !timeline_.active() || path.isEmpty() || path.toStdString() == session_.video_path())
		return;
	const auto first_frame = current_frame(boundary_ns);
	if (!timeline_.split(boundary_ns))
		return;
	auto capture = bridge_.snapshot();
	capture.path = path.toStdString();
	if (capture_state_ == Capture::WaitingForDocument) {
		pending_capture_ = capture;
		return;
	}
	auto following = session_.take_markers_from_frame(first_frame);
	// Carried markers already use the previous segment's frame grid.
	if (!following.empty())
		capture.fps = session_.frame_rate();
	for (const auto &marker : following)
		store_.record_delete(marker.id);
	const auto result = finish_segment();

	start_document(capture, std::move(following));
	journal_warning_shown_ = false;

	emit markersReset(session_.get_markers(), session_.frame_rate());
	emit videoPathResolved(path);
	if (!capture_blocked())
		notify(memo::text("Recording split into: %1").arg(path), 3000);
	check_journal();
	if (!result.ok)
		warn("Warning: Previous segment could not be saved. Check the recovery cache and OBS log.", 5000);
}

void SessionController::start_document(const RecordingSnapshot &capture, std::vector<MemoMarker> markers)
{
	if (!preserve_current_document(!markers.empty())) {
		pending_capture_ = capture;
		capture_state_ = Capture::WaitingForDocument;
		return;
	}
	capture_state_ = Capture::Enabled;
	history_path_.clear();
	recovered_ = false;
	editor_.reset_history();
	emit editHistoryChanged();
	session_.replace({capture.path, QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(),
			  QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString(), capture.fps,
			  capture.width, capture.height},
			 std::move(markers));
	if (session_.get_markers().empty())
		store_.reset();
	else
		store_.begin(session_);
	++document_revision_;
	document_unsaved_ = !session_.get_markers().empty();
	if (unsaved_.over_limit()) {
		capture_state_ = Capture::Suspended;
		warn_capture_suspended();
	}
}

QString SessionController::document_title() const
{
	const auto path = history_path_.empty() ? session_.video_path() : history_path_;
	const auto title = path.empty() ? memo::text(timeline_.active()
							     ? "Resolving recording file..."
							     : (session_.session_id().empty() ? "No session loaded"
											      : "Unresolved recording"))
					: QFileInfo(QString::fromStdString(path)).fileName();
	return title + (history_path_.empty() ? QString() : memo::text(recovered_ ? " (Recovered)" : " (Loaded)")) +
	       (capture_blocked() ? memo::text(" (Unsaved; marker capture suspended)")
				  : (has_unsaved_current() ? memo::text(" (Unsaved)") : QString()));
}

bool SessionController::discard_unsaved_document(uint64_t id)
{
	if (id == 0) {
		if (!has_unsaved_current() || !store_.discard_cache())
			return false;
		document_unsaved_ = false;
		session_.clear_markers();
		editor_.reset_history();
		++document_revision_;
		resume_capture();
		emit markersReset(session_.get_markers(), session_.frame_rate());
		emit editHistoryChanged();
	} else {
		if (!unsaved_.discard(id)) {
			warn("Could not remove all recovery files. The unsaved entry was retained.");
			return false;
		}
		resume_capture();
	}
	emit unsavedDocumentsChanged();
	return true;
}
