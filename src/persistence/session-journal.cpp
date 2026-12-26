#include "session-journal.hpp"
#include "session-codec.hpp"
#include "translation.hpp"
#include <QFile>
#include <QJsonDocument>
#include <algorithm>
#include <unordered_set>

QJsonObject SessionJournal::header(const RecordingSession &session)
{
	auto result = SessionCodec::encode_metadata(session);
	result["op"] = "header";
	return result;
}

QJsonObject SessionJournal::add(const MemoMarker &marker, std::optional<size_t> row)
{
	QJsonObject result{{"op", "add"}, {"marker", SessionCodec::encode_marker(marker)}};
	if (row)
		result["row"] = static_cast<qint64>(*row);
	return result;
}

bool SessionJournal::write(QIODevice &file, const QJsonObject &operation)
{
	const auto bytes = QJsonDocument(operation).toJson(QJsonDocument::Compact) + '\n';
	return file.write(bytes) == bytes.size();
}

namespace {
// Replay into an independent document so a malformed line cannot partially
// replace the current recording. Only the last, torn write can be ignored.
struct Replay {
	SessionMetadata metadata;
	std::vector<MemoMarker> markers;
	std::unordered_set<uint32_t> ids;

	bool apply(const QJsonObject &obj, QString &error)
	{
		const auto op = obj["op"].toString();
		if (metadata.session_id.empty())
			return op == "header" && SessionCodec::decode_metadata(obj, metadata, &error);
		if (op == "clear") {
			markers.clear();
			ids.clear();
			return true;
		}
		if (op == "video_path") {
			if (!obj["video_path"].isString())
				return false;
			metadata.video_path = obj["video_path"].toString().toStdString();
			return true;
		}
		if (op == "delete") {
			const auto id = obj["id"].toInteger(-1);
			const auto it = std::find_if(markers.begin(), markers.end(),
						     [id](const auto &m) { return m.id == id; });
			if (it == markers.end())
				return false;
			ids.erase(it->id);
			markers.erase(it);
			return true;
		}
		if (op != "add" && op != "update") {
			error = memo::text(
					"Field 'op': expected header/add/update/delete/clear/video_path; actual '%1'.")
					.arg(op.left(80));
			return false;
		}
		const auto object = obj["marker"].toObject();
		MemoMarker marker;
		if (!SessionCodec::decode_marker(object, metadata.fps, marker, &error)) {
			error = memo::text("Marker ID %1: %2").arg(object["id"].toVariant().toString(), error);
			return false;
		}
		if (op == "update") {
			const auto it = std::find_if(markers.begin(), markers.end(),
						     [&](const auto &m) { return m.id == marker.id; });
			if (it == markers.end() || it->timestamp_ms != marker.timestamp_ms ||
			    it->frame_index != marker.frame_index || it->created_at_utc != marker.created_at_utc ||
			    it->is_paused != marker.is_paused)
				return false;
			*it = std::move(marker);
			return true;
		}
		if (!ids.insert(marker.id).second) {
			error = memo::text("Expected a unique marker ID.");
			return false;
		}
		const auto row = obj.contains("row") ? obj["row"].toInteger(-1) : static_cast<qint64>(markers.size());
		if (row < 0 || static_cast<uint64_t>(row) > markers.size())
			return false;
		markers.insert(markers.begin() + static_cast<std::ptrdiff_t>(row), std::move(marker));
		return true;
	}
};
} // namespace

bool SessionJournal::read(QFile &file, RecordingSession &document, QString &error)
{
	Replay replay;
	int line = 0;
	auto fail = [&](const QString &detail) {
		error = memo::text("Journal line %1: %2")
				.arg(line)
				.arg(detail.isEmpty() ? memo::text("Invalid journal operation or marker reference.")
						      : detail);
		return false;
	};
	while (!file.atEnd()) {
		++line;
		const auto raw = file.readLine();
		if (raw.trimmed().isEmpty())
			continue;
		QJsonParseError parse;
		const auto doc = QJsonDocument::fromJson(raw, &parse);
		if (parse.error != QJsonParseError::NoError) {
			if (file.atEnd() && !raw.endsWith('\n'))
				break;
			return fail(memo::text("JSON syntax error at byte %1: %2")
					    .arg(parse.offset)
					    .arg(parse.errorString()));
		}
		QString detail;
		if (!doc.isObject() || !replay.apply(doc.object(), detail))
			return fail(detail);
	}
	if (file.error() != QFileDevice::NoError)
		return fail(file.errorString());
	if (replay.metadata.session_id.empty())
		return fail({});
	document.replace(std::move(replay.metadata), std::move(replay.markers));
	error.clear();
	return true;
}
