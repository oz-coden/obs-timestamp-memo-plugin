#include "session-store.hpp"
#include <QCoreApplication>
#include <QJsonParseError>
#include "session-codec.hpp"
#include <algorithm>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <unordered_set>
#include <QUuid>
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
	if (QFileInfo(QString::fromStdString(path)).absoluteFilePath() ==
	    QFileInfo(QString::fromStdString(cache_path_)).absoluteFilePath())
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
	if (stream_)
		stream_->flush();
	if (file_)
		file_->close();
	stream_.reset();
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
	auto header = SessionCodec::encode(session)["video_info"].toObject();
	header["op"] = "header";
	header["schema_version"] = "1.0.0";
	header["session_id"] = QString::fromStdString(session.session_id());
	header["video_path"] = QString::fromStdString(session.video_path());
	header["started_at"] = QString::fromStdString(session.started_at());
	auto write = [&file](const QJsonObject &object) {
		const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
		return file.write(bytes) == bytes.size();
	};
	bool success = write(header);
	for (const auto &marker : session.get_markers())
		success = success && write({{"op", "add"}, {"marker", SessionCodec::encode_marker(marker)}});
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
	stream_ = std::make_unique<QTextStream>(file_.get());
	auto header = SessionCodec::encode(session)["video_info"].toObject();
	header["op"] = "header";
	header["schema_version"] = "1.0.0";
	header["session_id"] = QString::fromStdString(session.session_id());
	header["video_path"] = QString::fromStdString(session.video_path());
	header["started_at"] = QString::fromStdString(session.started_at());
	return append(header);
}
bool SessionStore::append(const QJsonObject &op)
{
	if (!stream_ || !file_)
		return healthy_ = false;
	*stream_ << QString::fromUtf8(QJsonDocument(op).toJson(QJsonDocument::Compact)) << "\n";
	stream_->flush();
	healthy_ = stream_->status() == QTextStream::Ok && file_->flush();
	return healthy_;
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
		last_error_ = QCoreApplication::translate("TimestampMemo",
							  "Cannot open a document while its journal is active.");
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
				      ? QCoreApplication::translate("TimestampMemo", "JSON syntax error at byte %1: %2")
						.arg(parse.offset)
						.arg(parse.errorString())
				      : QCoreApplication::translate("TimestampMemo",
								    "Expected a JSON object at the document root.");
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
	last_error_ =
		QCoreApplication::translate("TimestampMemo", "Cannot recover a document while its journal is active.");
	if (journaling())
		return false;
	last_error_.clear();
	QFile file(QString::fromStdString(path));
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
		last_error_ = file.errorString();
		return false;
	}
	int line_number = 0;
	const auto read_journal = [&]() -> bool {
		QJsonObject root;
		std::vector<MemoMarker> markers;
		std::unordered_set<uint32_t> ids;
		bool header = false;
		VideoFrameRate fps;
		while (!file.atEnd()) {
			++line_number;
			last_error_ = QCoreApplication::translate("TimestampMemo",
								  "Invalid journal operation or marker reference.");
			auto raw = file.readLine(), line = raw.trimmed();
			if (line.isEmpty())
				continue;
			QJsonParseError parse;
			auto doc = QJsonDocument::fromJson(line, &parse);
			if (!doc.isObject()) {
				if (file.atEnd() && !raw.endsWith('\n'))
					break;
				last_error_ =
					QCoreApplication::translate("TimestampMemo", "JSON syntax error at byte %1: %2")
						.arg(parse.offset)
						.arg(parse.errorString());
				return false;
			}
			auto obj = doc.object();
			const auto operation = obj.contains("op") ? obj["op"] : obj["type"];
			if (!operation.isString())
				return false;
			auto op = operation.toString();
			if (!header && op != "header")
				return false;
			if (op == "header") {
				if (header)
					return false;
				header = true;
				root["session_id"] = obj["session_id"];
				root["video_file_path"] = obj["video_path"];
				root["started_at_utc"] = obj["started_at"];
				root["video_info"] = obj;
				if (obj.contains("schema_version"))
					root["schema_version"] = obj["schema_version"];
				root["markers"] = QJsonArray();
				RecordingSession checked;
				if (!SessionCodec::decode(root, checked, &last_error_))
					return false;
				fps = checked.frame_rate();
			} else if (op == "add" || op == "marker") {
				MemoMarker m;
				if ((obj.contains("marker") && !obj["marker"].isObject()) ||
				    !SessionCodec::decode_marker(obj.contains("marker") ? obj["marker"].toObject()
											: obj,
								 fps, m, &last_error_) ||
				    !ids.insert(m.id).second) {
					if (last_error_.isEmpty())
						last_error_ = QCoreApplication::translate(
							"TimestampMemo", "Expected a unique marker ID.");
					const auto marker = obj.contains("marker") ? obj["marker"].toObject() : obj;
					last_error_ = QCoreApplication::translate("TimestampMemo", "Marker ID %1: %2")
							      .arg(marker["id"].toVariant().toString(), last_error_);
					return false;
				}
				if (obj.contains("row")) {
					const auto row = obj["row"].toInteger(-1);
					if (!obj["row"].isDouble() || row < 0 || obj["row"] != QJsonValue(row) ||
					    static_cast<uint64_t>(row) > markers.size())
						return false;
					markers.insert(markers.begin() + static_cast<std::ptrdiff_t>(row), m);
				} else
					markers.push_back(m);
			} else if (op == "update" || op == "delete") {
				auto id = obj["id"].toInteger(-1);
				if (!obj["id"].isDouble() || id <= 0 || obj["id"] != QJsonValue(id))
					return false;
				auto it = std::find_if(markers.begin(), markers.end(),
						       [id](const auto &m) { return m.id == id; });
				if (it == markers.end())
					return false;
				if (op == "delete") {
					ids.erase(it->id);
					markers.erase(it);
				} else {
					if (!SessionCodec::update_marker(obj, fps, *it, &last_error_))
						return false;
				}
			} else if (op == "clear") {
				markers.clear();
				ids.clear();
			} else if (op == "video_path") {
				if (!obj["video_path"].isString())
					return false;
				root["video_file_path"] = obj["video_path"];
			} else {
				last_error_ =
					QCoreApplication::translate(
						"TimestampMemo",
						"Field 'op': expected header/add/update/delete/clear/video_path; actual '%1'.")
						.arg(op.left(80));
				return false;
			}
		}
		if (file.error() != QFileDevice::NoError || !header)
			return false;
		QJsonArray array;
		for (const auto &m : markers)
			array.append(SessionCodec::encode_marker(m));
		root["markers"] = array;
		if (!SessionCodec::decode(root, session, &last_error_))
			return false;
		cache_path_ = path;
		source_path_.clear();
		healthy_ = true;
		return true;
	};
	const bool ok = read_journal();
	if (ok)
		last_error_.clear();
	else {
		if (last_error_.isEmpty())
			last_error_ = QCoreApplication::translate("TimestampMemo",
								  "Duplicate marker ID or invalid operation.");
		last_error_ = QCoreApplication::translate("TimestampMemo", "Journal line %1: %2")
				      .arg(line_number)
				      .arg(last_error_);
	}
	return ok;
}
