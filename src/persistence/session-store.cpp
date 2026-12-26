#include "translation.hpp"
#include "session-store.hpp"
#include <QJsonParseError>
#include "session-codec.hpp"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include "session-journal.hpp"
#include <QUuid>
bool SessionStore::same_file(const std::string &a, const std::string &b)
{
	if (a.empty() || b.empty())
		return false;
	const QFileInfo left(QString::fromStdString(a)), right(QString::fromStdString(b));
	return left.absoluteFilePath() == right.absoluteFilePath() || left == right;
}

std::string SessionStore::create_recovery_copy(const RecordingSession &session) const
{
	if (cache_directory_.empty())
		return {};
	QDir dir(QString::fromStdString(cache_directory_) + "/unsaved");
	if (!dir.mkpath("."))
		return {};
	const auto path = dir.filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json").toStdString();
	SessionStore backup;
	return backup.save(session, path) ? path : std::string();
}
void SessionStore::acknowledge_saved(const std::string &path)
{
	if (journaling())
		return;
	source_path_ = path;
	if (same_file(path, cache_path_))
		cache_path_.clear();
	else
		remove_cache();
}
std::vector<std::string> SessionStore::recovery_copies() const
{
	std::vector<std::string> result;
	if (cache_directory_.empty())
		return result;
	QDir dir(QString::fromStdString(cache_directory_) + "/unsaved");
	for (const auto &file : dir.entryList({"*.json"}, QDir::Files))
		result.push_back(dir.filePath(file).toStdString());
	return result;
}
void SessionStore::close()
{
	if (file_)
		file_->close();
	file_.reset();
}
void SessionStore::remove_cache()
{
	if (!cache_path_.empty() && QFile::remove(QString::fromStdString(cache_path_)))
		cache_path_.clear();
}

bool SessionStore::discard_cache()
{
	close();
	if (!cache_path_.empty() && QFile::exists(QString::fromStdString(cache_path_)) &&
	    !QFile::remove(QString::fromStdString(cache_path_)))
		return false;
	cache_path_.clear();
	healthy_ = false;
	return true;
}

bool SessionStore::save_recovery_snapshot(const RecordingSession &session)
{
	if (journaling())
		return false;
	healthy_ = false;
	if (cache_path_.empty()) {
		QFileInfo video(QString::fromStdString(session.video_path()));
		QDir dir = session.video_path().empty() ? QDir(QString::fromStdString(cache_directory_)) : video.dir();
		if ((session.video_path().empty() && cache_directory_.empty()) || !dir.mkpath("."))
			return false;
		cache_path_ =
			dir.filePath("edited." + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".tmp.jsonl")
				.toStdString();
	}
	QSaveFile file(QString::fromStdString(cache_path_));
	if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
		return healthy_ = false;
	bool success = SessionJournal::write(file, SessionJournal::header(session));
	for (const auto &marker : session.get_markers())
		success = success && SessionJournal::write(file, SessionJournal::add(marker));
	if (!success) {
		file.cancelWriting();
		return healthy_ = false;
	}
	return healthy_ = file.commit();
}
void SessionStore::reset()
{
	close();
	source_path_.clear();
	cache_path_.clear();
	healthy_ = false;
}

bool SessionStore::begin(const RecordingSession &session)
{
	reset();
	QFileInfo video(QString::fromStdString(session.video_path()));
	QDir dir = session.video_path().empty() ? QDir(QString::fromStdString(cache_directory_)) : video.dir();
	if (session.video_path().empty() && cache_directory_.empty())
		return false;
	if (!dir.mkpath("."))
		return false;
	QString stem = session.video_path().empty() ? "recording" : video.completeBaseName();
	auto file = std::make_unique<QFile>(
		dir.filePath(stem + "." + QString::fromStdString(session.session_id()) + ".tmp.jsonl"));
	if (!file->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::NewOnly))
		return false;
	cache_path_ = file->fileName().toStdString();
	file_ = std::move(file);
	healthy_ = true;
	if (!append(SessionJournal::header(session)))
		return false;
	for (const auto &marker : session.get_markers())
		if (!record_add(marker))
			return false;
	return true;
}

bool SessionStore::append(const QJsonObject &operation)
{
	// A missed operation invalidates all later deltas until a full snapshot.
	healthy_ = healthy_ && file_ && SessionJournal::write(*file_, operation) && file_->flush();
	return healthy_;
}

bool SessionStore::record_stamp(const RecordingSession &session)
{
	if (session.get_markers().empty())
		return false;
	// Retry a failed first open with a full snapshot. Never abandon the path
	// of a journal we already own, even if appending later fails.
	if (cache_path_.empty())
		return begin(session);
	return record_add(session.get_markers().back());
}

bool SessionStore::record_add(const MemoMarker &marker, std::optional<size_t> row)
{
	return append(SessionJournal::add(marker, row));
}
bool SessionStore::record_update(const MemoMarker &marker)
{
	return append({{"op", "update"}, {"marker", SessionCodec::encode_marker(marker)}});
}
bool SessionStore::record_delete(uint32_t id)
{
	return append({{"op", "delete"}, {"id", static_cast<qint64>(id)}});
}
bool SessionStore::record_clear()
{
	return append({{"op", "clear"}});
}
bool SessionStore::record_video_path(const std::string &path)
{
	return append({{"op", "video_path"}, {"video_path", QString::fromStdString(path)}});
}

bool SessionStore::save_edits(const RecordingSession &session)
{
	// An edit after STOPPED is newer than the closed journal, even if saving fails.
	healthy_ = false;
	return save(session);
}

bool SessionStore::finish(const RecordingSession &session, bool save_json, std::string *path)
{
	close();
	if (path)
		path->clear();
	if (session.get_markers().empty())
		return discard_cache();
	if (!save_json)
		return healthy_;
	if (!save(session))
		return false;
	if (path)
		*path = source_path_;
	return true;
}
bool SessionStore::save(const RecordingSession &session, const std::string &target)
{
	std::string path = target.empty() ? source_path_ : target;
	if (path.empty()) {
		if (session.video_path().empty())
			return false;
		QFileInfo video(QString::fromStdString(session.video_path()));
		path = video.dir().filePath(video.completeBaseName() + ".json").toStdString();
	}
	QFileInfo info(QString::fromStdString(path));
	// Basenames are not document identities. Never overwrite another session
	// (or an unreadable document) during an automatic save/recovery update.
	if (info.exists()) {
		QFile existing(info.filePath());
		if (!existing.open(QIODevice::ReadOnly))
			return false;
		const auto bytes = existing.readAll();
		const auto json = QJsonDocument::fromJson(bytes);
		RecordingSession previous;
		if (existing.error() != QFileDevice::NoError || !json.isObject() ||
		    !SessionCodec::decode(json.object(), previous) || previous.session_id() != session.session_id() ||
		    previous.started_at() != session.started_at())
			return false;
	}
	if (!info.dir().mkpath("."))
		return false;
	QSaveFile file(QString::fromStdString(path));
	if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
		return false;
	auto bytes = QJsonDocument(SessionCodec::encode(session)).toJson(QJsonDocument::Indented);
	if (file.write(bytes) != bytes.size()) {
		file.cancelWriting();
		return false;
	}
	if (!file.commit())
		return false;
	if (!journaling()) {
		source_path_ = path;
		remove_cache();
	}
	return true;
}
bool SessionStore::load(const std::string &path, RecordingSession &session)
{
	last_error_.clear();
	if (journaling()) {
		last_error_ = memo::text("Cannot open a document while its journal is active.");
		return false;
	}
	QFile file(QString::fromStdString(path));
	if (!file.open(QIODevice::ReadOnly)) {
		last_error_ = file.errorString();
		return false;
	}
	const auto bytes = file.readAll();
	if (file.error() != QFileDevice::NoError) {
		last_error_ = file.errorString();
		return false;
	}
	QJsonParseError parse;
	const auto doc = QJsonDocument::fromJson(bytes, &parse);
	if (!doc.isObject()) {
		last_error_ = parse.error != QJsonParseError::NoError
				      ? memo::text("JSON syntax error at byte %1: %2")
						.arg(parse.offset)
						.arg(parse.errorString())
				      : memo::text("Expected a JSON object at the document root.");
		return false;
	}
	if (!SessionCodec::decode(doc.object(), session, &last_error_))
		return false;
	cache_path_.clear();
	source_path_ = path;
	healthy_ = false;
	return true;
}
bool SessionStore::adopt_read(SessionStore &&reader)
{
	if (journaling() || reader.journaling() || (reader.source_path_.empty() && reader.cache_path_.empty()))
		return false;
	source_path_ = std::move(reader.source_path_);
	cache_path_ = std::move(reader.cache_path_);
	healthy_ = reader.healthy_;
	return true;
}
bool SessionStore::recover(const std::string &path, RecordingSession &session)
{
	last_error_ = memo::text("Cannot recover a document while its journal is active.");
	if (journaling())
		return false;
	last_error_.clear();
	QFile file(QString::fromStdString(path));
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
		last_error_ = file.errorString();
		return false;
	}
	if (!SessionJournal::read(file, session, last_error_))
		return false;
	cache_path_ = path;
	source_path_.clear();
	healthy_ = true;
	return true;
}
