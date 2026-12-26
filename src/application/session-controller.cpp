#include "session-controller.hpp"
#include "exporter-registry.hpp"
#include "plugin-config.hpp"
#include "session-codec.hpp"
#include <QDateTime>
#include <QUuid>

#include "auto-export.hpp"
#include <QFileInfo>
#include <QCoreApplication>
#include <QEvent>
#include <algorithm>

bool SessionController::preserve_current_document(bool split_partition)
{
	if (!document_unsaved_)
		return true;
	if (!unsaved_.retain(session_, journal_current_, split_partition)) {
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

bool SessionController::save_unsaved_document(uint64_t id, const std::string &path)
{
	RecordingSession document;
	if (path.empty() || !read_unsaved_document(id, document) || !exporters_.export_by_id("json", document, path))
		return false;
	unsaved_.acknowledge_saved(id, path);
	resume_capture();
	emit unsavedDocumentsChanged();
	return true;
}

bool SessionController::save_current_document(const std::string &path)
{
	if (path.empty() || (is_recording() && !capture_blocked_) || !exporters_.export_by_id("json", session_, path))
		return false;
	store_.acknowledge_saved(path);
	document_unsaved_ = false;
	resume_capture();
	emit unsavedDocumentsChanged();
	return true;
}

void SessionController::resume_capture()
{
	if (!capture_blocked_ || !timeline_.active())
		return;
	const auto capture = pending_capture_;
	start_document(capture.path, capture.fps, capture.width, capture.height);
	if (!capture_blocked_) {
		emit markersReset(session_.get_markers(), session_.frame_rate());
		emit videoPathResolved(QString::fromStdString(capture.path));
		notify("Marker capture resumed. Earlier unsaved documents remain available in Unsaved.", 5000);
	}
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
		[this](const QString &message) { warn(message.toStdString()); });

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
	initialized_ = false;
	poll_timer_.stop();
	disconnect(&bridge, nullptr, this, nullptr);
	bridge.shutdown();
	QCoreApplication::removePostedEvents(this, QEvent::MetaCall);
	if (timeline_.active() && !finish_segment().ok)
		warn("Warning: Failed to persist session during shutdown.", 5000);
	timeline_.stop();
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
	uint64_t frames = bridge_.snapshot().total_frames;
	return TimecodeHelper::frame_index_to_ms(timeline_.relative_frames(frames), session_.frame_rate());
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
	if (capture_blocked_) {
		warn("Marker capture is suspended. Save an unsaved document first.", 5000);
		return false;
	}

	const auto capture = poll_recording_state();
	if (!timeline_.active() || capture_blocked_)
		return false;
	if (!capture.clock_ready) {
		warn("Recording time is not calibrated yet. Try stamping again after the first video packet.", 5000);
		return false;
	}

	if (type_index < 0 || type_index >= 4) {
		type_index = 0;
	}

	const auto &cfg = config_.values();
	std::string label = cfg.marker_types[type_index].label;
	std::string color = cfg.marker_types[type_index].color;
	bool paused = is_paused();

	MemoMarker m = session_.add_marker_at_frame(
		timeline_.relative_frames(capture.total_frames), type_index, label, color, comment, paused,
		QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString());
	if (!m.id) {
		warn("Marker ID range exhausted. Save this document before starting a new one.", 5000);
		return false;
	}
	if (session_.get_markers().size() == 1 && !store_.journaling())
		journal_current_ = store_.begin(session_);
	journal_current_ = store_.append({{"op", "add"}, {"marker", SessionCodec::encode_marker(m)}}) &&
			   journal_current_;
	document_unsaved_ = true;
	++document_revision_;
	int row = static_cast<int>(session_.get_markers().size()) - 1;
	record_edit({{static_cast<size_t>(row), std::nullopt, m}});

	std::string tc = m.active_timecode(session_.frame_rate());
	std::string msg = QCoreApplication::translate("TimestampMemo", "[%1] %2%3 Recorded")
				  .arg(QString::fromStdString(label), QString::fromStdString(tc),
				       paused ? QCoreApplication::translate("TimestampMemo", " (Paused)") : QString())
				  .toStdString();
	notify(msg, 3000);
	check_journal();

	emit markerAdded(m, row);
	return true;
}

bool SessionController::add_memo_marker(const std::string &comment, int type_index)
{
	return trigger_quick_marker(type_index, comment);
}

bool SessionController::update_marker_type(uint32_t id, int type)
{
	if (type < 0 || type >= 4)
		type = 0;
	for (const auto &marker : session_.get_markers())
		if (marker.id == id) {
			auto candidate = marker;
			candidate.type_index = type;
			if (marker.type_index >= 0 && marker.type_index < 4 &&
			    marker.label == config_.values().marker_types[marker.type_index].label)
				candidate.label = config_.values().marker_types[type].label;
			candidate.color = config_.values().marker_types[type].color;
			return apply_marker_update(candidate);
		}
	return false;
}
bool SessionController::update_marker_data(uint32_t id, const std::string &label, const std::string &color,
					   const std::string &comment)
{
	for (const auto &marker : session_.get_markers())
		if (marker.id == id) {
			auto candidate = marker;
			candidate.label = label;
			candidate.comment = comment;
			if (!color.empty())
				candidate.color = color;
			return apply_marker_update(candidate);
		}
	return false;
}
bool SessionController::apply_marker_update(const MemoMarker &candidate)
{
	const auto &markers = session_.get_markers();
	for (size_t row = 0; row < markers.size(); ++row)
		if (markers[row].id == candidate.id) {
			const auto previous = markers[row];
			if (!session_.update_marker(candidate.id, candidate.label, candidate.color, candidate.comment,
						    candidate.type_index))
				return false;
			journal_update(candidate.id);
			record_edit({{row, previous, candidate}});
			++document_revision_;
			persist_edits();
			emit markerUpdated(candidate, static_cast<int>(row));
			return true;
		}
	return false;
}

bool SessionController::delete_marker(uint32_t id)
{
	const auto &markers = session_.get_markers();
	for (size_t i = 0; i < markers.size(); ++i) {
		if (markers[i].id == id) {
			const auto previous = markers[i];
			session_.delete_marker(id);
			record_edit({{i, previous, std::nullopt}});
			++document_revision_;
			if (timeline_.active())
				journal_current_ = store_.append({{"op", "delete"}, {"id", static_cast<qint64>(id)}}) &&
						   journal_current_;
			persist_edits();
			emit markerRemoved(id, static_cast<int>(i));
			return true;
		}
	}
	return false;
}

void SessionController::clear_markers()
{
	MarkerEditHistory::Command command;
	const auto &markers = session_.get_markers();
	for (size_t row = 0; row < markers.size(); ++row)
		command.push_back({row, markers[row], std::nullopt});
	if (command.empty())
		return;
	session_.clear_markers();
	record_edit(std::move(command));
	++document_revision_;
	if (timeline_.active())
		journal_current_ = store_.append({{"op", "clear"}}) && journal_current_;
	persist_edits();
	emit markersReset({}, session_.frame_rate());
}

bool SessionController::load_from_json(const std::string &path)
{
	document_error_.clear();
	if (is_recording() || store_.journaling())
		return false;
	SessionStore reader;
	RecordingSession document;
	if (reader.load(path, document) && preserve_current_document() && store_.adopt_read(std::move(reader))) {
		session_ = std::move(document);
		history_.clear();
		emit editHistoryChanged();
		journal_current_ = false;
		++document_revision_;
		history_path_ = path;
		recovered_ = false;
		emit markersReset(session_.get_markers(), session_.frame_rate());
		return true;
	}
	document_error_ = reader.last_error();
	return false;
}

bool SessionController::recover_from_cache(const std::string &cache_path)
{
	document_error_.clear();
	if (is_recording() || store_.journaling())
		return false;
	SessionStore reader;
	RecordingSession document;
	if (reader.recover(cache_path, document) && preserve_current_document() &&
	    store_.adopt_read(std::move(reader))) {
		session_ = std::move(document);
		history_.clear();
		emit editHistoryChanged();
		journal_current_ = true;
		++document_revision_;
		history_path_ = cache_path;
		recovered_ = true;
		document_unsaved_ = !session_.get_markers().empty();
		emit markersReset(session_.get_markers(), session_.frame_rate());
		return true;
	}
	document_error_ = reader.last_error();
	return false;
}

void SessionController::persist_edits()
{
	document_unsaved_ = true;
	if (timeline_.active()) {
		check_journal();
	} else if (session_.get_markers().empty() && history_path_.empty() && store_.source_path().empty()) {
		// No persisted document to update. A subsequent Undo can create it.
		document_unsaved_ = false;
		journal_current_ = false;
		if (!store_.discard_cache())
			warn("Could not remove the empty recording journal.");
	} else if (config_.values().auto_export.json) {
		document_unsaved_ = !store_.save(session_);
		if (document_unsaved_)
			warn("Warning: Failed to save edited markers. Use Unsaved to save JSON elsewhere.", 5000);
		// A closed journal cannot contain edits made after STOPPED/recovery.
		journal_current_ = false;
	} else {
		journal_current_ = store_.save_recovery_snapshot(session_);
		if (!journal_current_)
			warn("Could not save recovery data for edited markers. Use Unsaved to save JSON elsewhere.");
	}
	emit unsavedDocumentsChanged();
}

void SessionController::check_journal()
{
	if (!session_.get_markers().empty() && !journal_current_ && !journal_warning_shown_) {
		journal_warning_shown_ = true;
		warn("Warning: Recovery cache could not be written. Export JSON to preserve markers.", 5000);
	}
}

void SessionController::resolve_path(const std::string &path)
{
	if (capture_blocked_ || !session_.video_path().empty() || path.empty())
		return;
	session_.set_video_path(path);
	++document_revision_;
	if (store_.journaling()) {
		journal_current_ =
			store_.append({{"op", "video_path"}, {"video_path", QString::fromStdString(path)}}) &&
			journal_current_;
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
	emit recordTimeChanged(TimecodeHelper::frame_index_to_ms(timeline_.relative_frames(capture.total_frames),
								 session_.frame_rate()));
	return capture;
}

void SessionController::onRecordingStarted()
{
	if (!initialized_ || timeline_.active())
		return;
	const auto capture = bridge_.snapshot();
	const auto &path = capture.path;
	const auto fps = capture.fps;
	const auto width = capture.width, height = capture.height;
	timeline_.start();
	start_document(path, fps, width, height);
	if (capture.paused)
		timeline_.pause();
	journal_warning_shown_ = false;

	emit markersReset(session_.get_markers(), session_.frame_rate());
	emit sessionStarted(QString::fromStdString(path));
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
	const auto options = config_.values().auto_export;
	SegmentResult result;
	result.empty = session_.get_markers().empty();
	result.ok = store_.finish(session_, options.json, &result.json_path);
	if (result.empty) {
		document_unsaved_ = false;
		journal_current_ = false;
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
	capture_blocked_ = false;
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

void SessionController::onRecordingFileSplit(const QString &path, uint64_t frame_offset)
{
	if (!initialized_ || !timeline_.active() || path.isEmpty() || path.toStdString() == session_.video_path())
		return;
	const auto first_frame = timeline_.relative_frames(frame_offset);
	if (!timeline_.split(frame_offset))
		return;
	const auto capture = bridge_.snapshot();
	if (capture_blocked_ && session_.video_path() != pending_capture_.path) {
		// The current document predates a blocked transition. No markers have
		// been captured in the skipped segments, so only advance the resume path.
		pending_capture_ = capture;
		pending_capture_.path = path.toStdString();
		return;
	}
	auto following = session_.take_markers_from_frame(first_frame);
	for (const auto &marker : following)
		journal_current_ = store_.append({{"op", "delete"}, {"id", static_cast<qint64>(marker.id)}}) &&
				   journal_current_;
	const auto result = finish_segment();

	const auto new_path = path.toStdString();
	const auto fps = capture.fps;
	const auto width = capture.width, height = capture.height;
	start_document(new_path, fps, width, height, std::move(following));
	journal_warning_shown_ = false;

	emit markersReset(session_.get_markers(), session_.frame_rate());
	emit videoPathResolved(QString::fromStdString(new_path));
	notify(QCoreApplication::translate("TimestampMemo", "Recording split into: %1")
		       .arg(QString::fromStdString(new_path))
		       .toStdString(),
	       3000);
	check_journal();
	if (!result.ok)
		warn("Warning: Previous segment could not be saved. Check the recovery cache and OBS log.", 5000);
}

void SessionController::start_document(const std::string &path, const VideoFrameRate &fps, uint32_t width,
				       uint32_t height, std::vector<MemoMarker> markers)
{
	pending_capture_.path = path;
	pending_capture_.fps = fps;
	pending_capture_.width = width;
	pending_capture_.height = height;
	capture_blocked_ = !preserve_current_document(!markers.empty());
	if (capture_blocked_)
		return;
	history_path_.clear();
	recovered_ = false;
	history_.clear();
	emit editHistoryChanged();
	session_.replace({path, QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(),
			  QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString(), fps, width,
			  height},
			 std::move(markers));
	store_.reset();
	journal_current_ = !session_.get_markers().empty() && store_.begin(session_);
	for (const auto &marker : session_.get_markers())
		journal_current_ = store_.append({{"op", "add"}, {"marker", SessionCodec::encode_marker(marker)}}) &&
				   journal_current_;
	++document_revision_;
	document_unsaved_ = !session_.get_markers().empty();
	if (unsaved_.over_limit()) {
		capture_blocked_ = true;
		warn_capture_suspended();
	}
}
void SessionController::journal_update(uint32_t id)
{
	if (!timeline_.active())
		return;
	for (const auto &m : session_.get_markers())
		if (m.id == id) {
			auto op = SessionCodec::encode_marker(m);
			op["op"] = "update";
			journal_current_ = store_.append(op) && journal_current_;
			break;
		}
}

QString SessionController::document_title() const
{
	const auto path = history_path_.empty() ? session_.video_path() : history_path_;
	const auto title = path.empty() ? QCoreApplication::translate("TimestampMemo",
								      timeline_.active()
									      ? "Resolving recording file..."
									      : (session_.session_id().empty()
											 ? "No session loaded"
											 : "Unresolved recording"))
					: QFileInfo(QString::fromStdString(path)).fileName();
	return title +
	       (history_path_.empty()
			? QString()
			: QCoreApplication::translate("TimestampMemo", recovered_ ? " (Recovered)" : " (Loaded)")) +
	       (capture_blocked_ ? QCoreApplication::translate("TimestampMemo", " (Unsaved; marker capture suspended)")
				 : (has_unsaved_current() ? QCoreApplication::translate("TimestampMemo", " (Unsaved)")
							  : QString()));
}

void SessionController::record_edit(MarkerEditHistory::Command command)
{
	if (!history_.record(std::move(command)))
		warn("This edit exceeds the Undo history limit. Earlier Undo history was cleared.");
	emit editHistoryChanged();
}

bool SessionController::undo()
{
	return apply_history(false);
}
bool SessionController::redo()
{
	return apply_history(true);
}

bool SessionController::apply_history(bool forward)
{
	const auto *command = forward ? history_.redo_command() : history_.undo_command();
	if (!command)
		return false;
	auto next = session_; // Transactional: an invalid command cannot partially change the document.
	for (const auto &change : *command) {
		const auto &from = forward ? change.before : change.after;
		const auto &to = forward ? change.after : change.before;
		const bool applied =
			from && to ? next.update_marker(to->id, to->label, to->color, to->comment, to->type_index)
				   : (to ? next.insert_marker(change.row, *to) : next.delete_marker(from->id));
		if (!applied) {
			warn("The edit could not be restored. The current document was retained.");
			return false;
		}
	}
	session_ = std::move(next);
	if (timeline_.active()) {
		for (const auto &change : *command) {
			const auto &from = forward ? change.before : change.after;
			const auto &to = forward ? change.after : change.before;
			if (from && to)
				journal_update(to->id);
			else if (to)
				journal_current_ = store_.append({{"op", "add"},
								  {"marker", SessionCodec::encode_marker(*to)},
								  {"row", static_cast<qint64>(change.row)}}) &&
						   journal_current_;
			else
				journal_current_ =
					store_.append({{"op", "delete"}, {"id", static_cast<qint64>(from->id)}}) &&
					journal_current_;
		}
	}
	if (forward)
		history_.did_redo();
	else
		history_.did_undo();
	++document_revision_;
	persist_edits();
	emit markersReset(session_.get_markers(), session_.frame_rate());
	emit editHistoryChanged();
	return true;
}

bool SessionController::discard_unsaved_document(uint64_t id)
{
	if (id == 0) {
		if (!has_unsaved_current() || !store_.discard_cache())
			return false;
		document_unsaved_ = false;
		journal_current_ = false;
		session_.clear_markers();
		history_.clear();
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
