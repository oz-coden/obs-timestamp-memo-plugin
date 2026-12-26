#include "auto-export.hpp"
#include "recording-gateway.hpp"
#include "session-controller.hpp"
#include "plugin-config.hpp"
#include "session-store.hpp"
#include "session-codec.hpp"
#include "exporter-registry.hpp"
#include <QCoreApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>
#include <QJsonDocument>
#include <QUuid>
#include <QJsonArray>
#include <limits>
#include <iostream>
#include <stdexcept>
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)
QString memo::text(const char *source)
{
	return QString::fromUtf8(source);
}

class FakeGateway final : public RecordingGateway {
public:
	RecordingSnapshot value;
	mutable int snapshots = 0;
	bool initialized = false;
	void initialize() override { initialized = true; }
	void shutdown() override { initialized = false; }
	RecordingSnapshot snapshot() const override
	{
		++snapshots;
		return value;
	}
	void drain_pending_events() override {}
	void start()
	{
		value.recording = true;
		value.paused = false;
		value.presentation_ns = 0;
		emit recordingStarted();
	}
	void pause()
	{
		value.paused = true;
		emit recordingPaused();
	}
	void resume()
	{
		value.paused = false;
		emit recordingUnpaused();
	}
	void set_frame(uint64_t frame)
	{
		value.presentation_ns = frame * 1000000000ULL * value.fps.den / value.fps.num;
	}
	void split(const std::string &path, uint64_t frames)
	{
		value.path = path;
		set_frame(frames);
		emit recordingFileChanged(QString::fromStdString(path), value.presentation_ns);
	}
	void stop()
	{
		value.recording = false;
		value.paused = false;
		emit recordingStopped();
	}
	void quick(int type) { emit quickMarkerRequested(type); }
};
static void unsaved_protection(SessionController &controller, FakeGateway &gateway, const QString &dir)
{
	QFile blocked(dir + "/blocked");
	CHECK(blocked.open(QIODevice::WriteOnly));
	blocked.close();
	gateway.value.path = (blocked.fileName() + "/old.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0, "must survive split"));
	gateway.split((dir + "/new.mkv").toStdString(), 60);
	CHECK(controller.is_recording() && controller.session().get_markers().empty());
	CHECK(controller.unsaved_documents().size() == 1);
	const auto id = controller.unsaved_documents().front().id;
	RecordingSession rescued;
	CHECK(controller.read_unsaved_document(id, rescued));
	CHECK(rescued.get_markers().front().comment == "must survive split");
	CHECK(!controller.save_unsaved_document(id, (blocked.fileName() + "/save.json").toStdString()));
	CHECK(controller.unsaved_documents().size() == 1);
	CHECK(controller.save_unsaved_document(id, (dir + "/rescued.json").toStdString()));
	CHECK(controller.unsaved_documents().empty());
	gateway.stop();
	CHECK(!controller.has_unsaved_current());
	// Journal failure with a subsequently writable JSON destination is safe.
	gateway.value.path = (dir + "/next-recording.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0));
	gateway.stop();
	CHECK(!controller.has_unsaved_current());
	gateway.value.path = (blocked.fileName() + "/stop.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0, "must survive stop and restart"));
	gateway.stop();
	CHECK(controller.has_unsaved_current());
	QFile invalid(dir + "/invalid-open.json");
	CHECK(invalid.open(QIODevice::WriteOnly));
	CHECK(invalid.write("{}") == 2);
	invalid.close();
	const auto pending_before = controller.unsaved_documents().size();
	CHECK(!controller.load_from_json(invalid.fileName().toStdString()));
	CHECK(!controller.recover_from_cache(invalid.fileName().toStdString()));
	CHECK(controller.has_unsaved_current());
	CHECK(controller.unsaved_documents().size() == pending_before);
	gateway.value.path = (dir + "/after-stop.mkv").toStdString();
	gateway.start();
	CHECK(controller.unsaved_documents().size() == 1);
	CHECK(controller.read_unsaved_document(controller.unsaved_documents().front().id, rescued));
	CHECK(rescued.get_markers().front().comment == "must survive stop and restart");
	gateway.stop();
	// A valid journal can back an unsaved entry without holding a snapshot.
	CHECK(QDir().mkpath(dir + "/journal-only.json"));
	gateway.value.path = (dir + "/journal-only.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0, "journal survives"));
	gateway.stop();
	CHECK(controller.has_unsaved_current());
	gateway.value.path = (dir + "/after-journal.mkv").toStdString();
	gateway.start();
	CHECK(!controller.unsaved_documents().back().memory);
	CHECK(controller.read_unsaved_document(controller.unsaved_documents().back().id, rescued));
	CHECK(rescued.get_markers().front().comment == "journal survives");
	gateway.stop();
	CHECK(QDir().mkpath(dir + "/edited-journal.json"));
	gateway.value.path = (dir + "/edited-journal.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0, "before stop"));
	gateway.stop();
	CHECK(controller.update_marker_data(controller.session().get_markers().front().id, "edited", "", "after stop"));
	gateway.value.path = (dir + "/after-edit.mkv").toStdString();
	gateway.start();
	CHECK(controller.read_unsaved_document(controller.unsaved_documents().back().id, rescued));
	CHECK(rescued.get_markers().front().comment == "after stop");
	gateway.stop();
}
static void bounded_unsaved_protection(const QString &dir)
{
	PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
	SessionStore store;
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	QFile blocked(dir + "/bounded-blocked");
	CHECK(blocked.open(QIODevice::WriteOnly));
	blocked.close();
	gateway.value.path = (blocked.fileName() + "/0.mkv").toStdString();
	gateway.start();
	for (int i = 0; i < 9; ++i) {
		CHECK(controller.trigger_quick_marker(0, "segment-" + std::to_string(i)));
		gateway.split((blocked.fileName() + QString("/%1.mkv").arg(i + 1)).toStdString(), 60ULL * (i + 1));
	}
	CHECK(controller.is_recording() && !controller.can_stamp());
	CHECK(controller.unsaved_documents().size() == 8);
	CHECK(controller.session().get_markers().front().comment == "segment-8");
	CHECK(!controller.trigger_quick_marker(0));
	// The next empty recording must never finalize the previous document,
	// even if its storage becomes writable before the stop event.
	CHECK(blocked.remove());
	CHECK(QDir().mkpath(blocked.fileName()));
	gateway.stop();
	CHECK(controller.has_unsaved_current());
	CHECK(QDir(blocked.fileName()).entryList(QDir::Files).isEmpty());
	gateway.start();
	CHECK(!controller.can_stamp());
	CHECK(controller.save_unsaved_document(controller.unsaved_documents().front().id,
					       (dir + "/bounded-rescue.json").toStdString()));
	CHECK(controller.can_stamp() && controller.unsaved_documents().size() == 8);
	CHECK(controller.trigger_quick_marker(0, "resumed"));
	gateway.stop();
	CHECK(controller.save_current_document((dir + "/current-rescue.json").toStdString()));
	CHECK(!controller.has_unsaved_current());
}
static void journal_failure_json_success(const QString &dir)
{
	PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
	SessionStore store;
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	QFile blocked(dir + "/temporarily-blocked");
	CHECK(blocked.open(QIODevice::WriteOnly));
	blocked.close();
	gateway.value.path = (blocked.fileName() + "/video.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0));
	CHECK(!store.journal_healthy());
	CHECK(blocked.remove());
	CHECK(QDir().mkpath(blocked.fileName()));
	gateway.stop();
	CHECK(!controller.has_unsaved_current());
	CHECK(QFile::exists(blocked.fileName() + "/video.json"));
	gateway.value.path = (blocked.fileName() + "/next.mkv").toStdString();
	gateway.start();
	CHECK(controller.unsaved_documents().empty());
	gateway.stop();
}
static void durable_unsaved_recovery(const QString &dir)
{
	const auto cache_dir = (dir + "/durable-cache").toStdString();
	const auto blocked_path = dir + "/durable-blocked";
	QFile blocked(blocked_path);
	CHECK(blocked.open(QIODevice::WriteOnly));
	blocked.close();
	{
		PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
		SessionStore store(cache_dir);
		ExporterRegistry exporters;
		FakeGateway gateway;
		SessionController controller(gateway, config, store, exporters);
		controller.initialize();
		gateway.value.path = (blocked_path + "/old.mkv").toStdString();
		gateway.start();
		CHECK(controller.trigger_quick_marker(0, "survives runtime destruction"));
		gateway.split((dir + "/durable-new.mkv").toStdString(), 60);
		CHECK(controller.unsaved_documents().size() == 1);
		CHECK(!controller.unsaved_documents().front().memory);
		gateway.stop();
	}
	PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
	SessionStore store(cache_dir);
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	CHECK(controller.unsaved_documents().size() == 1);
	RecordingSession restored;
	const auto id = controller.unsaved_documents().front().id;
	CHECK(controller.read_unsaved_document(id, restored));
	CHECK(restored.get_markers().front().comment == "survives runtime destruction");
	CHECK(controller.save_unsaved_document(id, (dir + "/durable-saved.json").toStdString()));
	CHECK(store.recovery_copies().empty());
}
static void recovery_collision_protection(const QString &dir)
{
	for (const auto &kind : {"same", "different", "corrupt", "missing", "unresolved"}) {
		const auto folder = dir + "/collision-" + kind;
		CHECK(QDir().mkpath(folder));
		RecordingSession original;
		original.replace({kind == std::string("unresolved") ? "" : (folder + "/video.mkv").toStdString(),
				  QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(),
				  "2026-10-02T00:00:00.000Z",
				  {60, 1},
				  1920,
				  1080});
		const auto marker = original.add_marker_at_frame(60, 0, "label", "#ffffff", "cached", false, "");
		SessionStore journal(folder.toStdString());
		CHECK(journal.begin(original));
		CHECK(journal.finish(original, false));
		const auto cache = journal.cache_path();
		const auto target = folder + "/video.json";
		if (kind == std::string("same") || kind == std::string("different")) {
			auto existing = original;
			if (kind == std::string("different")) {
				auto meta = SessionMetadata{
					original.video_path(),
					QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(),
					original.started_at(),
					original.frame_rate(),
					original.width(),
					original.height()};
				existing.replace(meta, original.get_markers());
			}
			SessionStore writer;
			CHECK(writer.save(existing, target.toStdString()));
		} else if (kind == std::string("corrupt")) {
			QFile bad(target);
			CHECK(bad.open(QIODevice::WriteOnly));
			CHECK(bad.write("{broken") == 7);
		}
		QFile before(target);
		const auto bytes = before.open(QIODevice::ReadOnly) ? before.readAll() : QByteArray();
		before.close();
		PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
		SessionStore store;
		ExporterRegistry exporters;
		FakeGateway gateway;
		SessionController controller(gateway, config, store, exporters);
		controller.initialize();
		CHECK(controller.recover_from_cache(cache));
		CHECK(controller.update_marker_data(marker.id, "label", "", "edited"));
		const bool safe = kind == std::string("same") || kind == std::string("missing");
		CHECK(controller.has_unsaved_current() == !safe);
		CHECK(QFile::exists(QString::fromStdString(cache)) == !safe);
		if (!safe && kind != std::string("unresolved")) {
			QFile after(target);
			CHECK(after.open(QIODevice::ReadOnly) && after.readAll() == bytes);
		}
		if (!safe) {
			// Use a file as a directory to exercise a guaranteed write failure.
			QFile blocked(folder + "/blocked");
			CHECK(blocked.open(QIODevice::WriteOnly));
			blocked.close();
			CHECK(!controller.save_current_document((blocked.fileName() + "/save.json").toStdString()));
			CHECK(QFile::exists(QString::fromStdString(cache)));
			CHECK(!controller.recover_from_cache(cache));
			CHECK(!controller.document_error().isEmpty());
			CHECK(controller.session().get_markers().front().comment == "edited");
			CHECK(controller.save_current_document((folder + "/rescued.json").toStdString()));
			CHECK(!QFile::exists(QString::fromStdString(cache)));
		}
	}
}
static void codec_validation(const QString &dir)
{
	RecordingSession source;
	source.replace({"video.mkv",
			QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(),
			"2026-10-02T00:00:00.000Z",
			{60000, 1001},
			1920,
			1080});
	for (const auto ms : {863999999ULL, 864000000ULL, 864000001ULL, 1728000000ULL}) {
		source.clear_markers();
		source.add_marker(ms, 0, "label", "#ffffff", "comment", false);
		RecordingSession decoded;
		CHECK(SessionCodec::decode(SessionCodec::encode(source), decoded));
		CHECK(decoded.get_markers().front().timestamp_ms == ms);
	}
	const auto valid = SessionCodec::encode(source);
	RecordingSession decoded;
	CHECK(SessionCodec::decode(valid, decoded));
	QString detail;
	for (const auto field : {"label", "comment", "frame_index", "timestamp_ms", "is_paused"}) {
		auto bad = valid;
		auto array = bad["markers"].toArray();
		auto item = array.first().toObject();
		item[field] = QJsonObject();
		array[0] = item;
		bad["markers"] = array;
		const auto prior = SessionCodec::encode(decoded);
		CHECK(!SessionCodec::decode(bad, decoded, &detail));
		CHECK(detail.contains("Marker #1") && detail.contains(field) && detail.contains("expected") &&
		      detail.contains("actual"));
		CHECK(SessionCodec::encode(decoded) == prior);
		const auto file_path = dir + "/detailed-error.json";
		QFile file(file_path);
		CHECK(file.open(QIODevice::WriteOnly));
		file.write(QJsonDocument(bad).toJson());
		file.close();
		SessionStore reader;
		CHECK(!reader.load(file_path.toStdString(), decoded));
		CHECK(reader.last_error() == detail);
	}
	CHECK(SessionCodec::decode(valid, decoded, &detail) && detail.isEmpty());
	const auto before = SessionCodec::encode(decoded);
	auto reject = [&](const QJsonObject &bad) {
		CHECK(!SessionCodec::decode(bad, decoded, &detail));
		CHECK(!detail.isEmpty());
		CHECK(SessionCodec::encode(decoded) == before);
	};
	for (const auto key : {"schema_version", "session_id", "video_file_path", "video_file_name", "started_at_utc",
			       "video_info", "markers"}) {
		auto bad = valid;
		bad.remove(key);
		reject(bad);
		bad = valid;
		bad[key] = false;
		reject(bad);
	}
	for (const auto &schema : {QJsonValue("1.0.0"), QJsonValue(1), QJsonValue("")}) {
		auto bad = valid;
		bad["schema_version"] = schema;
		reject(bad);
	}
	auto bad_id = valid;
	bad_id["session_id"] = "not-a-session-id";
	reject(bad_id);
	for (const auto key : {"id", "timestamp_ms", "frame_index", "type_index", "label", "color", "comment",
			       "is_paused", "created_at_utc", "timecode_ndf", "timecode_df"}) {
		for (const auto &value : {QJsonValue(), QJsonValue(QJsonArray{})}) {
			auto bad = valid;
			auto marker = bad["markers"].toArray().first().toObject();
			marker[key] = value;
			bad["markers"] = QJsonArray{marker};
			reject(bad);
		}
	}
	for (const auto key : {"timestamp_ms", "frame_index", "id", "type_index"}) {
		for (const auto &value :
		     {QJsonValue(-1), QJsonValue(0.5), QJsonValue(std::numeric_limits<qint64>::max())}) {
			auto bad = valid;
			auto marker = bad["markers"].toArray().first().toObject();
			marker[key] = value;
			bad["markers"] = QJsonArray{marker};
			reject(bad);
		}
	}
	for (const auto key : {"fps_num", "fps_den", "width", "height"}) {
		for (const auto &value :
		     {QJsonValue(), QJsonValue("60"), QJsonValue(0), QJsonValue(-1), QJsonValue(0.5)}) {
			auto bad = valid;
			auto video = bad["video_info"].toObject();
			video[key] = value;
			bad["video_info"] = video;
			reject(bad);
		}
	}
	auto bad = valid;
	auto marker = bad["markers"].toArray().first().toObject();
	marker["frame_index"] = 0;
	bad["markers"] = QJsonArray{marker};
	reject(bad);
	bad["markers"] = QJsonArray{valid["markers"].toArray().first(), valid["markers"].toArray().first()};
	reject(bad);
	// The exact JSON integer boundary is supported, not a duration limit.
	RecordingSession boundary;
	boundary.replace({"video.mkv", source.session_id(), source.started_at(), {1, 1}, 1920, 1080});
	boundary.add_marker(9007199254740991ULL, 0, "", "", "", false);
	CHECK(SessionCodec::decode(SessionCodec::encode(boundary), decoded));
	CHECK(decoded.get_markers().front().timestamp_ms == 9007199254740991ULL);
	auto too_large = SessionCodec::encode(boundary);
	auto large_marker = too_large["markers"].toArray().first().toObject();
	large_marker["timestamp_ms"] = static_cast<qint64>(9007199254740992LL);
	too_large["markers"] = QJsonArray{large_marker};
	CHECK(!SessionCodec::decode(too_large, decoded));
	SessionStore journal;
	source.set_video_path((dir + "/codec.mkv").toStdString());
	CHECK(journal.begin(source));
	const auto item = source.get_markers().front();
	CHECK(journal.finish(source, false));
	QFile input(QString::fromStdString(journal.cache_path()));
	CHECK(input.open(QIODevice::ReadOnly));
	const auto bytes = input.readAll();
	input.close();
	const auto first_line = bytes.indexOf('\n');
	auto header = QJsonDocument::fromJson(bytes.left(first_line)).object();
	for (auto version : {QJsonValue(QJsonValue::Undefined), QJsonValue("1.0.0")}) {
		header["schema_version"] = version;
		const auto invalid = QJsonDocument(header).toJson(QJsonDocument::Compact) + bytes.mid(first_line);
		const auto path = dir + "/invalid-schema.tmp.jsonl";
		QFile file(path);
		CHECK(file.open(QIODevice::WriteOnly));
		CHECK(file.write(invalid) == invalid.size());
		file.close();
		SessionStore reader;
		const auto prior = SessionCodec::encode(decoded);
		CHECK(!reader.recover(path.toStdString(), decoded));
		CHECK(reader.last_error().contains("line 1") && reader.last_error().contains("schema_version"));
		CHECK(SessionCodec::encode(decoded) == prior);
	}
	auto recover = [&](const QJsonObject &op, bool success) {
		const auto path = dir + "/codec-test.tmp.jsonl";
		QFile output(path);
		CHECK(output.open(QIODevice::WriteOnly));
		const auto data = bytes + QJsonDocument(op).toJson(QJsonDocument::Compact) + "\n";
		CHECK(output.write(data) == data.size());
		output.close();
		SessionStore reader;
		const auto prior = SessionCodec::encode(decoded);
		CHECK(reader.recover(path.toStdString(), decoded) == success);
		if (!success)
			CHECK(SessionCodec::encode(decoded) == prior);
	};
	auto update = SessionCodec::encode_marker(item);
	update["comment"] = "full update";
	recover({{"op", "update"}, {"marker", update}}, true);
	CHECK(decoded.get_markers().front().comment == "full update");
	update["is_paused"] = !item.is_paused;
	recover({{"op", "update"}, {"marker", update}}, false);
	recover({{"op", "update"}, {"id", static_cast<qint64>(item.id)}, {"comment", "partial"}}, false);
	recover({{"type", "clear"}}, false);
	auto other = SessionCodec::encode_marker(item);
	other["id"] = 99;
	recover({{"op", "marker"}, {"marker", other}}, false);
	other["op"] = "add";
	recover(other, false);
	recover({{"op", "delete"}, {"id", "1"}}, false);
	recover({{"op", "video_path"}}, false);
	recover({{"op", "unsupported"}}, false);
	recover({{"op", 1}}, false);
}
static void edit_history_and_recovery(const QString &dir)
{
	PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
	auto settings = config.values();
	settings.auto_export.json = false;
	CHECK(config.save(settings));
	SessionStore store((dir + "/undo-cache").toStdString());
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	gateway.value.path = (dir + "/undo.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0, "first"));
	const auto first = controller.session().get_markers().front();
	gateway.set_frame(60);
	CHECK(controller.trigger_quick_marker(1, "second"));
	const auto second = controller.session().get_markers().back();
	// A multi-row history command is one edit, even though its journal
	// replay may require several ordered insertions or removals.
	int history_changes = 0;
	const auto connection =
		QObject::connect(&controller, &SessionController::editHistoryChanged, [&] { ++history_changes; });
	const auto revision = controller.document_revision();
	const auto original = SessionCodec::encode(controller.session());
	auto check_journal = [&] {
		SessionStore check;
		RecordingSession snapshot;
		CHECK(check.recover(store.cache_path(), snapshot));
		CHECK(SessionCodec::encode(snapshot) == SessionCodec::encode(controller.session()));
	};
	controller.clear_markers();
	CHECK(controller.undo());
	CHECK(SessionCodec::encode(controller.session()) == original);
	check_journal();
	CHECK(controller.redo() && controller.session().get_markers().empty());
	check_journal();
	controller.clear_markers();
	CHECK(!controller.delete_marker(999));
	CHECK(controller.undo());
	check_journal();
	CHECK(controller.document_revision() == revision + 4 && history_changes == 4);
	QObject::disconnect(connection);
	CHECK(controller.delete_marker(first.id));
	CHECK(controller.undo());
	CHECK(controller.session().get_markers().front().id == first.id);
	CHECK(controller.session().get_markers().back().id == second.id);
	RecordingSession recovered;
	SessionStore reader;
	CHECK(reader.recover(store.cache_path(), recovered));
	CHECK(recovered.get_markers().front().id == first.id);
	CHECK(controller.redo() && controller.undo());
	CHECK(controller.update_marker_data(first.id, "custom", "", "edited"));
	CHECK(controller.update_marker_type(first.id, 3));
	CHECK(controller.undo());
	CHECK(controller.session().get_markers().front().type_index == 0);
	CHECK(controller.undo());
	CHECK(controller.session().get_markers().front().comment == "first");
	CHECK(controller.redo());
	CHECK(controller.session().get_markers().front().label == "custom");
	CHECK(controller.delete_marker(second.id));
	CHECK(!controller.can_redo());
	controller.clear_markers();
	CHECK(controller.undo() && controller.session().get_markers().size() == 1);
	gateway.stop();
	CHECK(!QFile::exists(dir + "/undo.json"));
	const auto journal = store.cache_path();
	CHECK(controller.update_marker_data(first.id, "custom", "", "stopped edit"));
	CHECK(!QFile::exists(dir + "/undo.json") && QFile::exists(QString::fromStdString(journal)));
	CHECK(reader.recover(journal, recovered));
	CHECK(recovered.get_markers().front().comment == "stopped edit");
	CHECK(controller.undo());
	CHECK(reader.recover(journal, recovered));
	CHECK(recovered.get_markers().front().comment == "edited");
	CHECK(controller.redo());
	const auto rescue = (dir + "/undo-explicit.json").toStdString();
	CHECK(controller.save_current_document(rescue));
	CHECK(reader.load(rescue, recovered));
	CHECK(recovered.get_markers().front().comment == "stopped edit");
	settings.auto_export.json = true;
	CHECK(config.save(settings));
	CHECK(controller.undo());
	CHECK(reader.load(rescue, recovered));
	CHECK(recovered.get_markers().front().comment == "edited");
	gateway.value.path = (dir + "/undo-new.mkv").toStdString();
	gateway.start();
	CHECK(!controller.can_undo() && !controller.can_redo());
	CHECK(controller.trigger_quick_marker(0));
	CHECK(controller.undo() && controller.session().get_markers().empty());
	CHECK(controller.redo() && controller.session().get_markers().size() == 1);
	gateway.split((dir + "/undo-split.mkv").toStdString(), 60);
	CHECK(!controller.can_undo());
	gateway.stop();
	CHECK(config.save(PluginSettings{}));
}

static void discard_documents(const QString &dir)
{
	PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
	CHECK(config.save(PluginSettings{}));
	SessionStore store((dir + "/discard-cache").toStdString());
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	CHECK(QDir().mkpath(dir + "/discard.json"));
	gateway.value.path = (dir + "/discard.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0, "discard only this"));
	const auto journal = store.cache_path();
	gateway.split((dir + "/discard-next.mkv").toStdString(), 60);
	CHECK(controller.unsaved_documents().size() == 1);
	CHECK(controller.discard_unsaved_document(controller.unsaved_documents().front().id));
	CHECK(controller.unsaved_documents().empty());
	CHECK(!QFile::exists(QString::fromStdString(journal)));
	CHECK(!controller.discard_unsaved_document(9999));
	CHECK(controller.trigger_quick_marker(0, "current remains"));
	CHECK(!controller.discard_unsaved_document(0));
	gateway.stop();
	CHECK(controller.session().get_markers().front().comment == "current remains");
	SessionController restarted(gateway, config, store, exporters);
	controller.shutdown();
	restarted.initialize();
	CHECK(restarted.unsaved_documents().empty());
}

static void discard_failure_retains_snapshot(const QString &dir)
{
	PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
	auto settings = PluginSettings{};
	settings.auto_export.json = false;
	CHECK(config.save(settings));
	FakeGateway gateway;
	SessionStore store((dir + "/discard-failure-cache").toStdString());
	ExporterRegistry exporters;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	gateway.value.path = (dir + "/discard-failure.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0, "first"));
	// Simulate a journal that can no longer append while recording continues.
	CHECK(store.finish(controller.session(), false));
	CHECK(controller.trigger_quick_marker(0, "newest must remain recoverable"));
	gateway.split((dir + "/discard-failure-next.mkv").toStdString(), 60);
	CHECK(controller.unsaved_documents().size() == 1);
	const auto entry = controller.unsaved_documents().front();
	CHECK(entry.recovery_path != entry.journal_path && !entry.recovery_path.empty());
	CHECK(QFile::remove(QString::fromStdString(entry.journal_path)));
	CHECK(QDir().mkpath(QString::fromStdString(entry.journal_path)));
	CHECK(!controller.discard_unsaved_document(entry.id));
	CHECK(QFile::exists(QString::fromStdString(entry.recovery_path)));
	RecordingSession retained;
	CHECK(controller.read_unsaved_document(entry.id, retained));
	CHECK(retained.get_markers().back().comment == "newest must remain recoverable");
	CHECK(QDir().rmdir(QString::fromStdString(entry.journal_path)));
	CHECK(controller.discard_unsaved_document(entry.id));
	CHECK(!QFile::exists(QString::fromStdString(entry.recovery_path)));
	gateway.stop();
}

static void empty_recordings(const QString &dir)
{
	for (bool json : {true, false}) {
		const auto folder = dir + (json ? "/empty-on" : "/empty-off");
		const QDir output(folder + "/video");
		PluginConfig config((folder + "/settings.ini").toStdString());
		PluginSettings settings;
		settings.auto_export = {json, true, true, true, true, true, true, true};
		CHECK(config.save(settings));
		SessionStore store((folder + "/cache").toStdString());
		ExporterRegistry exporters;
		FakeGateway gateway;
		SessionController controller(gateway, config, store, exporters);
		QString stopped, notification;
		int warnings = 0;
		QObject::connect(&controller, &SessionController::notificationRequested,
				 [&](const QString &message, int, NotificationSeverity severity) {
					 notification = message;
					 if (severity != NotificationSeverity::Info)
						 ++warnings;
				 });
		QObject::connect(&controller, &SessionController::sessionStopped,
				 [&](const QString &path) { stopped = path; });
		controller.initialize();
		gateway.start();
		gateway.value.path = output.filePath("empty.mkv").toStdString();
		controller.check_recording_file_changed();
		CHECK(!store.journaling() && !output.exists());
		gateway.stop();
		CHECK(stopped.isEmpty() && notification == "Recording stopped. No markers to save.");
		CHECK(!output.exists() && !controller.has_unsaved_current());

		gateway.start();
		gateway.split(output.filePath("middle.mkv").toStdString(), 30);
		CHECK(!output.exists() && controller.unsaved_documents().empty());
		CHECK(controller.trigger_quick_marker(0));
		const auto cache = QString::fromStdString(store.cache_path());
		CHECK(QFile::exists(cache));
		controller.clear_markers();
		CHECK(controller.undo() && controller.redo());
		gateway.stop();
		CHECK(!QFile::exists(cache) && output.entryList(QDir::Files).isEmpty());
		CHECK(!controller.has_unsaved_current() && controller.undo());
		CHECK(controller.session().get_markers().size() == 1);
		CHECK(QFile::exists(output.filePath("middle.json")) == json);
		CHECK(controller.redo());
		CHECK(!controller.has_unsaved_current());
		if (json) {
			RecordingSession cleared;
			SessionStore reader;
			CHECK(reader.load(output.filePath("middle.json").toStdString(), cleared));
			CHECK(cleared.get_markers().empty());
		}
		gateway.value.path = output.filePath("previous.mkv").toStdString();
		gateway.start();
		gateway.set_frame(31);
		CHECK(controller.trigger_quick_marker(1, "belongs to next segment"));
		const auto old_cache = QString::fromStdString(store.cache_path());
		gateway.split(output.filePath("next.mkv").toStdString(), 30);
		CHECK(!QFile::exists(old_cache) && output.entryList({"previous.*"}, QDir::Files).isEmpty());
		CHECK(controller.unsaved_documents().empty());
		CHECK(controller.session().get_markers().size() == 1 && store.journaling());
		gateway.stop();
		CHECK(QFile::exists(output.filePath("next.json")) == json);
		CHECK(QFile::exists(output.filePath("next.csv")));
		CHECK(controller.has_unsaved_current() == !json);
		if (!json)
			CHECK(controller.save_current_document(output.filePath("manual.json").toStdString()));
		gateway.value.path = output.filePath("exit.mkv").toStdString();
		gateway.start();
		controller.shutdown();
		CHECK(output.entryList({"exit.*", "*.tmp.jsonl"}, QDir::Files).isEmpty());
		CHECK(store.recovery_copies().empty() && controller.unsaved_documents().empty() && warnings == 0);
	}
}

static void safe_exports(const QString &dir)
{
	PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
	auto settings = PluginSettings{};
	settings.auto_export = {true, true, true, true, true, true, true, true};
	CHECK(config.save(settings));
	SessionStore store;
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	gateway.value.path = (dir + "/collision.mkv").toStdString();
	for (const auto *ext : {"csv", "edl", "srt", "vtt", "chapters.txt", "md", "xml"}) {
		QFile foreign(dir + "/collision." + ext);
		CHECK(foreign.open(QIODevice::WriteOnly));
		CHECK(foreign.write("foreign data") == 12);
	}
	gateway.start();
	CHECK(controller.trigger_quick_marker(0, "=HYPERLINK(\"https://invalid\")"));
	CHECK(controller.trigger_quick_marker(0, "+SUM(1,2)"));
	CHECK(controller.trigger_quick_marker(0, "-1+2"));
	CHECK(controller.trigger_quick_marker(0, "@formula"));
	CHECK(controller.trigger_quick_marker(0, "\t =formula"));
	CHECK(controller.trigger_quick_marker(0, "'=literal"));
	CHECK(controller.delete_marker(1));
	const auto session_id = controller.session().session_id();
	const auto original = controller.session().get_markers().front().comment;
	gateway.stop();
	for (const auto *ext : {"csv", "edl", "srt", "vtt", "chapters.txt", "md", "xml"}) {
		QFile foreign(dir + "/collision." + ext);
		CHECK(foreign.open(QIODevice::ReadOnly) && foreign.readAll() == "foreign data");
		CHECK(QFile::exists(dir + "/collision.timestamp-memo." + QString::fromStdString(session_id) + "." +
				    ext));
	}
	const auto csv_path = dir + "/collision.timestamp-memo." + QString::fromStdString(session_id) + ".csv";
	QFile csv(csv_path);
	CHECK(csv.open(QIODevice::ReadOnly));
	const auto bytes = csv.readAll();
	CHECK(bytes.startsWith("\xEF\xBB\xBFIndex,Marker ID,"));
	CHECK(bytes.contains("\n1,2,") && bytes.contains("\"'+SUM(1,2)\""));
	CHECK(bytes.contains("\"'-1+2\"") && bytes.contains("\"'@formula\""));
	CHECK(bytes.contains("\"'\t =formula\"") && bytes.contains("\"''=literal\""));
	CHECK(controller.session().get_markers().front().comment == original);
	CHECK(export_snapshots(controller.session(), settings.auto_export, exporters));
	CHECK(QFile::exists(dir + "/collision.timestamp-memo." + QString::fromStdString(session_id) + ".2.csv"));
	CHECK(config.save(PluginSettings{}));
}

static void config_isolation(const QString &dir)
{
	const auto path = dir + "/portable-plugin/settings.ini";
	PluginSettings local;
	local.marker_types[0].label = "マーカー1";
	PluginConfig config(path.toStdString(), local);
	CHECK(config.load() && !QFile::exists(path));
	auto settings = config.values();
	settings.marker_types[1].label = "日本語";
	settings.auto_export.json = false;
	CHECK(config.save(settings));
	PluginConfig restarted(path.toStdString());
	CHECK(restarted.load());
	CHECK(restarted.values().marker_types[0].label == "Marker 1");
	CHECK(restarted.values().marker_types[1].label == "日本語");
	CHECK(!restarted.values().auto_export.json);
	PluginConfig other((dir + "/other-portable/settings.ini").toStdString());
	CHECK(other.load() && other.values().marker_types[1].label == "Chapter");
	PluginConfig unavailable(std::string{});
	CHECK(!unavailable.load() && !unavailable.save(settings));
	QSettings raw(path, QSettings::IniFormat);
	raw.remove("SchemaVersion");
	raw.sync();
	CHECK(!restarted.load());
	raw.setValue("SchemaVersion", 999);
	raw.sync();
	CHECK(!restarted.load() && restarted.values().marker_types[1].label == "日本語");
}

static void delayed_split_at_memory_limit(const QString &dir)
{
	const auto blocked_path = dir + "/split-limit-blocked";
	QFile blocked(blocked_path);
	CHECK(blocked.open(QIODevice::WriteOnly));
	blocked.close();
	PluginConfig config((dir + "/split-limit.ini").toStdString());
	CHECK(config.save(PluginSettings{}));
	SessionStore store((blocked_path + "/cache").toStdString());
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	gateway.value.path = (blocked_path + "/0.mkv").toStdString();
	gateway.start();
	for (int i = 0; i < 8; ++i) {
		CHECK(controller.trigger_quick_marker(0, "retained-" + std::to_string(i)));
		gateway.split((blocked_path + QString("/%1.mkv").arg(i + 1)).toStdString(), 60ULL * (i + 1));
	}
	CHECK(controller.unsaved_documents().size() == 8 && controller.can_stamp());
	gateway.set_frame(539);
	CHECK(controller.trigger_quick_marker(0, "before delayed boundary"));
	gateway.set_frame(541);
	CHECK(controller.trigger_quick_marker(1, "after delayed boundary"));
	gateway.split((blocked_path + "/9.mkv").toStdString(), 540);
	CHECK(!controller.can_stamp() && controller.unsaved_documents().size() == 9);
	CHECK(controller.session().get_markers().size() == 1);
	CHECK(controller.session().get_markers()[0].comment == "after delayed boundary");
	CHECK(controller.session().get_markers()[0].frame_index == 1);
	RecordingSession previous;
	CHECK(controller.read_unsaved_document(controller.unsaved_documents().back().id, previous));
	CHECK(previous.get_markers().size() == 1 && previous.get_markers()[0].frame_index == 59);
	const auto live_id = controller.session().session_id();
	CHECK(!controller.has_unsaved_current());
	CHECK(!controller.save_current_document((dir + "/split-limit-live.json").toStdString()));
	CHECK(!controller.discard_unsaved_document(0));
	CHECK(controller.save_unsaved_document(controller.unsaved_documents().front().id,
					       (dir + "/split-limit-rescue-1.json").toStdString()));
	CHECK(controller.can_stamp() && controller.unsaved_documents().size() == 8);
	CHECK(controller.session().session_id() == live_id);
	gateway.set_frame(550);
	CHECK(controller.trigger_quick_marker(0, "resumed"));
	gateway.stop();
	const auto output = (dir + "/split-limit-current.json").toStdString();
	CHECK(controller.save_current_document(output));
	RecordingSession following;
	SessionStore reader;
	CHECK(reader.load(output, following));
	CHECK(following.session_id() == live_id);
	CHECK(following.video_path() == (blocked_path + "/9.mkv").toStdString());
	CHECK(following.get_markers().size() == 2 && following.get_markers()[0].frame_index == 1);
	CHECK(following.get_markers()[0].comment == "after delayed boundary");
	CHECK(following.get_markers()[1].frame_index == 10 && following.get_markers()[1].comment == "resumed");
}

static void auto_json_off_retains_unsaved(const QString &dir)
{
	const auto cache = (dir + "/off-retained-cache").toStdString();
	PluginConfig config((dir + "/off-retained-settings.ini").toStdString());
	auto settings = PluginSettings{};
	settings.auto_export.json = false;
	CHECK(config.save(settings));
	ExporterRegistry exporters;
	FakeGateway gateway;
	{
		SessionStore store(cache);
		SessionController controller(gateway, config, store, exporters);
		controller.initialize();
		gateway.value.path = (dir + "/off-first.mkv").toStdString();
		gateway.start();
		CHECK(controller.trigger_quick_marker(0, "first retained"));
		gateway.stop();
		CHECK(controller.has_unsaved_current());
		CHECK(!QFile::exists(dir + "/off-first.json"));
		gateway.value.path = (dir + "/off-second.mkv").toStdString();
		gateway.start();
		CHECK(controller.unsaved_documents().size() == 1);
		CHECK(controller.trigger_quick_marker(1, "second retained"));
		gateway.stop();
		CHECK(controller.has_unsaved_current());
		// Also exercise shutdown while a third document is still recording.
		gateway.value.path = (dir + "/off-third.mkv").toStdString();
		gateway.start();
		CHECK(controller.trigger_quick_marker(2, "third retained"));
		controller.shutdown();
		CHECK(store.recovery_copies().size() == 3);
	}
	gateway.value.recording = false;
	SessionStore store(cache);
	SessionController restarted(gateway, config, store, exporters);
	restarted.initialize();
	CHECK(restarted.unsaved_documents().size() == 3);
	for (const auto &entry : restarted.unsaved_documents()) {
		RecordingSession document;
		CHECK(restarted.read_unsaved_document(entry.id, document));
		CHECK(document.get_markers().size() == 1);
	}
	const auto id = restarted.unsaved_documents().front().id;
	const auto backup = restarted.unsaved_documents().front().recovery_path;
	CHECK(!restarted.load_from_json(backup));
	CHECK(!restarted.save_unsaved_document(id, backup));
	RecordingSession document;
	CHECK(restarted.read_unsaved_document(id, document));
	CHECK(restarted.save_unsaved_document(id, (dir + "/off-rescued.json").toStdString()));
	CHECK(restarted.unsaved_documents().size() == 2 && store.recovery_copies().size() == 2);
}

static void delayed_split_markers(const QString &dir)
{
	for (const bool auto_json : {false, true}) {
		const auto prefix = dir + (auto_json ? "/split-json" : "/split-journal");
		PluginConfig config((prefix + ".ini").toStdString());
		auto settings = PluginSettings{};
		settings.auto_export.json = auto_json;
		CHECK(config.save(settings));
		SessionStore store((prefix + "-cache").toStdString());
		ExporterRegistry exporters;
		FakeGateway gateway;
		gateway.value.fps = {60000, 1001};
		gateway.value.path = (prefix + "-first.mkv").toStdString();
		SessionController controller(gateway, config, store, exporters);
		controller.initialize();
		gateway.start();
		gateway.set_frame(599);
		CHECK(controller.trigger_quick_marker(0, "before"));
		gateway.set_frame(600);
		CHECK(controller.trigger_quick_marker(1, "boundary"));
		const auto boundary = controller.session().get_markers().back();
		gateway.pause();
		gateway.set_frame(601);
		CHECK(controller.trigger_quick_marker(2, "after"));
		const auto after = controller.session().get_markers().back();
		const auto first_journal = store.cache_path();
		gateway.split((prefix + "-second.mkv").toStdString(), 600);
		CHECK(controller.is_paused());
		const auto &moved = controller.session().get_markers();
		CHECK(moved.size() == 2 && moved[0].id == boundary.id && moved[1].id == after.id);
		CHECK(moved[0].frame_index == 0 && moved[0].timestamp_ms == 0);
		CHECK(moved[1].frame_index == 1 && moved[1].timestamp_ms == 17 && moved[1].is_paused);
		CHECK(moved[1].created_at_utc == after.created_at_utc && moved[1].color == after.color);
		CHECK(!controller.can_undo() && !controller.can_redo());
		SessionStore reader;
		RecordingSession old, recovered;
		CHECK(auto_json ? reader.load((prefix + "-first.json").toStdString(), old)
				: reader.recover(first_journal, old));
		CHECK(old.get_markers().size() == 1 && old.get_markers()[0].comment == "before");
		CHECK(reader.recover(store.cache_path(), recovered));
		CHECK(SessionCodec::encode(recovered) == SessionCodec::encode(controller.session()));
		gateway.resume();
		gateway.set_frame(660);
		CHECK(controller.trigger_quick_marker(3, "new"));
		CHECK(controller.session().get_markers().back().id > after.id);
		CHECK(controller.undo() && controller.session().get_markers().size() == 2);
		CHECK(controller.redo() && controller.session().get_markers().size() == 3);
		gateway.split((prefix + "-third.mkv").toStdString(), 660);
		CHECK(controller.session().get_markers().size() == 1);
		CHECK(controller.session().get_markers()[0].comment == "new");
		CHECK(controller.session().get_markers()[0].frame_index == 0);
		gateway.stop();
		CHECK(controller.has_unsaved_current() == !auto_json);
	}
}

static void nested_editor_notifications(const QString &dir)
{
	PluginConfig config((dir + "/nested-edits.ini").toStdString());
	SessionStore store;
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	gateway.value.path = (dir + "/nested-edits.mkv").toStdString();
	gateway.start();
	// A synchronous observer can undo an insertion before its row notification.
	int added = 0, updated = 0, resets = 0;
	QObject::connect(&controller, &SessionController::markerAdded, [&] { ++added; });
	QObject::connect(&controller, &SessionController::markerUpdated, [&] { ++updated; });
	QObject::connect(&controller, &SessionController::markersReset, [&] { ++resets; });
	QObject::connect(
		&controller, &SessionController::editHistoryChanged, &controller, [&] { controller.undo(); },
		Qt::SingleShotConnection);
	CHECK(controller.trigger_quick_marker(0));
	CHECK(added == 0 && controller.session().get_markers().empty());
	CHECK(controller.redo());
	const auto id = controller.session().get_markers().front().id;
	resets = 0;
	QObject::connect(
		&controller, &SessionController::unsavedDocumentsChanged, &controller,
		[&] { controller.delete_marker(id); }, Qt::SingleShotConnection);
	CHECK(controller.update_marker_type(id, 1));
	CHECK(updated == 0 && resets == 1 && controller.session().get_markers().empty());
	gateway.stop();
	CHECK(!QFile::exists(dir + "/nested-edits.json"));
}

static void single_delete_persistence(const QString &dir)
{
	PluginConfig config((dir + "/delete-once.ini").toStdString());
	SessionStore store;
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	gateway.value.path = (dir + "/delete-once.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0));
	gateway.stop();
	int saves = 0;
	QObject::connect(&controller, &SessionController::unsavedDocumentsChanged, [&] { ++saves; });
	CHECK(controller.delete_marker(controller.session().get_markers().front().id));
	CHECK(saves == 1);
	RecordingSession loaded;
	SessionStore reader;
	CHECK(reader.load((dir + "/delete-once.json").toStdString(), loaded));
	CHECK(loaded.get_markers().empty());
}

static void journal_ownership(const QString &dir)
{
	PluginConfig config((dir + "/owner.ini").toStdString());
	auto settings = config.values();
	settings.auto_export.json = false;
	CHECK(config.save(settings));
	SessionStore store((dir + "/owner-cache").toStdString());
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	gateway.value.path = (dir + "/owner.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0, "first"));
	gateway.stop();
	const auto first = store.cache_path();
	CHECK(controller.recover_from_cache(first));
	CHECK(controller.unsaved_documents().empty());
	gateway.value.path = (dir + "/other-owner.mkv").toStdString();
	gateway.start();
	CHECK(controller.trigger_quick_marker(1, "second"));
	CHECK(!controller.save_unsaved_document(controller.unsaved_documents().front().id, store.cache_path()));
	gateway.stop();
	const auto second = store.cache_path();
	CHECK(controller.unsaved_documents().size() == 1);
	const QFileInfo info(QString::fromStdString(first));
	const auto alias = (info.path() + "/./" + info.fileName()).toStdString();
	CHECK(controller.owns_recovery_path(alias));
	CHECK(!controller.save_current_document(alias));
	CHECK(!controller.save_unsaved_document(controller.unsaved_documents().front().id, second));
	CHECK(controller.recover_from_cache(alias));
	CHECK(controller.has_unsaved_current() && controller.unsaved_documents().size() == 1);
	CHECK(controller.unsaved_documents().front().journal_path == second);
	CHECK(controller.session().get_markers().front().comment == "first");
	CHECK(controller.save_current_document((dir + "/saved-first.json").toStdString()));
	CHECK(!QFile::exists(QString::fromStdString(first)));
	RecordingSession other;
	CHECK(controller.read_unsaved_document(controller.unsaved_documents().front().id, other));
	CHECK(other.get_markers().front().comment == "second");
}

static void late_path_at_shutdown(const QString &dir)
{
	PluginConfig config((dir + "/late-exit.ini").toStdString());
	SessionStore store((dir + "/late-exit-cache").toStdString());
	ExporterRegistry exporters;
	FakeGateway gateway;
	SessionController controller(gateway, config, store, exporters);
	controller.initialize();
	gateway.start();
	CHECK(controller.trigger_quick_marker(0));
	gateway.value.path = (dir + "/late-exit.mkv").toStdString();
	controller.shutdown();
	CHECK(QFile::exists(dir + "/late-exit.json"));
	CHECK(controller.unsaved_documents().empty());
}

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);
	QTemporaryDir dir(QDir::currentPath() + "/application-data-XXXXXX");
	try {
		nested_editor_notifications(dir.path());
		single_delete_persistence(dir.path());
		journal_ownership(dir.path());
		late_path_at_shutdown(dir.path());
		CHECK(dir.isValid());
		auto_json_off_retains_unsaved(dir.path());
		delayed_split_markers(dir.path());
		delayed_split_at_memory_limit(dir.path());
		edit_history_and_recovery(dir.path());
		discard_documents(dir.path());
		discard_failure_retains_snapshot(dir.path());
		empty_recordings(dir.path());
		safe_exports(dir.path());
		config_isolation(dir.path());
		const auto path = dir.path() + "/main.ini";
		PluginConfig config(path.toStdString());
		CHECK(config.load());
		auto settings = config.values();
		settings.marker_types[1].label = "Custom";
		settings.marker_types[1].color = "#abcdef";
		settings.auto_export.json = false;
		CHECK(config.save(settings));
		PluginConfig reloaded(path.toStdString());
		CHECK(reloaded.load());
		CHECK(reloaded.values().marker_types[1].label == "Custom");
		CHECK(!reloaded.values().auto_export.json);
		{
			QSettings raw(path, QSettings::IniFormat);
			raw.setValue("Markers/marker_2_color", "invalid color");
			raw.remove("Markers/marker_2_label");
			raw.sync();
		}
		CHECK(reloaded.load());
		CHECK(reloaded.values().marker_types[1].color == "#2ecc71");
		CHECK(reloaded.values().marker_types[1].label == "Chapter");
		settings.auto_export.json = true;
		CHECK(config.save(settings));
		SessionStore store((dir.path() + "/cache").toStdString());
		ExporterRegistry exporters;
		FakeGateway gateway;
		gateway.value.fps = {60000, 1001};
		gateway.value.width = 1280;
		gateway.value.height = 720;
		SessionController controller(gateway, config, store, exporters);
		controller.initialize();
		CHECK(gateway.initialized && !controller.is_recording());
		CHECK(!controller.trigger_quick_marker(0));
		gateway.start();
		CHECK(controller.is_recording());
		gateway.set_frame(60);
		gateway.snapshots = 0;
		gateway.quick(1);
		CHECK(gateway.snapshots == 1);
		CHECK(controller.session().get_markers().size() == 1);
		CHECK(controller.session().get_markers().front().frame_index == 60);
		CHECK(controller.session().get_markers().front().label == "Custom");
		const auto custom_id = controller.session().get_markers().front().id;
		CHECK(controller.update_marker_data(custom_id, "Hand edited label", "", "memo"));
		CHECK(controller.update_marker_type(custom_id, 3));
		CHECK(controller.session().get_markers().front().label == "Hand edited label");
		CHECK(controller.session().get_markers().front().color == "#e74c3c");
		CHECK(controller.update_marker_data(custom_id, "Cut / Edit", "", "memo"));
		CHECK(controller.update_marker_type(custom_id, 1));
		CHECK(controller.session().get_markers().front().label == "Custom");
		gateway.pause();
		gateway.quick(0);
		CHECK(controller.is_paused() && controller.session().get_markers().back().is_paused);
		gateway.resume();
		gateway.value.path = (dir.path() + "/one.mkv").toStdString();
		controller.check_recording_file_changed();
		CHECK(controller.session().video_path() == gateway.value.path);
		CHECK(!controller.load_from_json("anything.json"));
		auto original = controller.session().session_id();
		gateway.split((dir.path() + "/two.mkv").toStdString(), 61);
		CHECK(controller.session().session_id() != original && controller.current_record_ms() == 0);
		gateway.set_frame(121);
		gateway.quick(2);
		CHECK(controller.session().get_markers().front().timestamp_ms == 1001);
		gateway.split((dir.path() + "/out-of-order.mkv").toStdString(), 59);
		CHECK(controller.session().video_path() == (dir.path() + "/two.mkv").toStdString());
		gateway.stop();
		CHECK(!controller.is_recording() && QFile::exists(dir.path() + "/two.json"));
		CHECK(controller.load_from_json((dir.path() + "/one.json").toStdString()));
		CHECK(controller.document_title() == "one.json (Loaded)");
		CHECK(controller.session().get_markers().size() == 2);
		auto json = SessionCodec::encode(controller.session());
		RecordingSession decoded;
		CHECK(SessionCodec::decode(json, decoded));
		CHECK(SessionCodec::encode(decoded) == json);
		controller.shutdown();
		CHECK(!gateway.initialized);
		controller.initialize();
		gateway.value.path = (dir.path() + "/reload.mkv").toStdString();
		gateway.start();
		gateway.quick(0);
		CHECK(controller.session().get_markers().size() == 1);
		gateway.stop();
		controller.shutdown();
		controller.initialize();
		unsaved_protection(controller, gateway, dir.path());
		controller.shutdown();
		bounded_unsaved_protection(dir.path());
		journal_failure_json_success(dir.path());
		durable_unsaved_recovery(dir.path());
		recovery_collision_protection(dir.path());
		codec_validation(dir.path());
		// A failed settings write must not publish a partly edited live value.
		QFile blocked(dir.path() + "/blocked");
		CHECK(blocked.open(QIODevice::WriteOnly));
		blocked.close();
		PluginConfig failed((blocked.fileName() + "/settings.ini").toStdString());
		auto candidate = config.values();
		candidate.marker_types[0].label = "Must not apply";
		CHECK(!failed.save(candidate));
		CHECK(failed.values().marker_types[0].label != "Must not apply");
		std::cout
			<< "PASS application lifecycle, settings conversion/failure, history and serialization without OBS or Widgets\n";
		return 0;
	} catch (const std::exception &e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
