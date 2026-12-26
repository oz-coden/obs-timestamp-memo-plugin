#include "obs-stubs.hpp"
#include "obs-bridge.hpp"
#include "status-notifier.hpp"
#include "dock-widget.hpp"
#include "settings-dialog.hpp"
#include "recording-session.hpp"
#include "session-store.hpp"
#include "session-codec.hpp"
#include <QDateTime>
#include <QUuid>
#include "session-controller.hpp"
#include "plugin-config.hpp"
#include "exporter-registry.hpp"
#include "export-dialog.hpp"
#include "marker-table-model.hpp"
#include "youtube-exporter.hpp"
#include "vtt-exporter.hpp"
#include "timecode-helper.hpp"
#include <QApplication>
#include <QAbstractButton>
#include <QButtonGroup>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QGroupBox>
#include <QPointer>
#include <QLayout>
#include "translation.hpp"
#include <QTableView>
#include <QTemporaryDir>
#include <QTimer>
#include <iostream>
#include <stdexcept>
#include <thread>

bool obs_module_load();
void obs_module_unload();
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(std::string(__FILE__) + ":" + std::to_string(__LINE__) + ": " #condition); } while (false)

static QByteArray read_file(const QString &path)
{
	QFile file(path);
	CHECK(file.open(QIODevice::ReadOnly));
	return file.readAll();
}
static void write_file(const QString &path, const QByteArray &bytes)
{
	QFile file(path);
	CHECK(file.open(QIODevice::WriteOnly));
	CHECK(file.write(bytes) == bytes.size());
}
static QStringList caches(const QString &dir)
{
	return QDir(dir).entryList({"*.tmp.jsonl"}, QDir::Files);
}
static void drain()
{
	QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
	QApplication::processEvents();
}

static void timecodes()
{
	for (const auto fps : {VideoFrameRate{30000, 1001}, VideoFrameRate{60000, 1001}, VideoFrameRate{24000, 1001},
			       VideoFrameRate{60, 1}}) {
		for (uint64_t frame : {0ULL, 1797ULL, 1798ULL, 1800ULL, 17982ULL, 35964ULL, 107892ULL, 215784ULL}) {
			CHECK(TimecodeHelper::smpte_to_frame_index(TimecodeHelper::frame_index_to_smpte(frame, fps),
								   fps) == frame);
			CHECK(TimecodeHelper::smpte_to_frame_index(
				      TimecodeHelper::frame_index_to_smpte(frame, fps, true), fps) == frame);
		}
	}
	CHECK(TimecodeHelper::frame_index_to_smpte(1800, {30000, 1001}) == "00:01:00;02");
	CHECK(TimecodeHelper::smpte_to_frame_index("00:01:00;00", {30000, 1001}) == 0);
	CHECK(TimecodeHelper::smpte_to_frame_index("00:60:00:00", {60, 1}) == 0);
	CHECK(TimecodeHelper::smpte_to_frame_index("00:00:00:60", {60, 1}) == 0);
	CHECK(TimecodeHelper::smpte_to_frame_index("00:00:01:ab", {60, 1}) == 0);
	CHECK(TimecodeHelper::smpte_to_frame_index("00:00:01:01junk", {60, 1}) == 0);
	std::cout << "PASS timecode DF/NDF boundaries and invalid inputs\n";
}

static bool begin(SessionStore &store, RecordingSession &session, const std::string &path, VideoFrameRate fps,
		  uint32_t width, uint32_t height)
{
	session.replace({path, QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(),
			 QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString(), fps, width,
			 height});
	return store.begin(session);
}

static void persistence(const QString &dir)
{
	for (const auto fps : {VideoFrameRate{30000, 1001}, VideoFrameRate{60000, 1001}, VideoFrameRate{24000, 1001}}) {
		QString video = dir + "/録画-" + QString::number(fps.num) + ".mkv";
		RecordingSession session;
		SessionStore session_store((dir + "/fallback").toStdString());
		CHECK(begin(session_store, session, video.toStdString(), fps, 2560, 1440));
		auto marker = session.add_marker(1000, 0, "日本語", "#3498db", "comment", false);
		CHECK(session.update_marker(marker.id, "Cut", "#e74c3c", "changed", 3));
		CHECK(session_store.record_add(session.get_markers().front()));
		std::string path;
		CHECK(session_store.finish(session, true, &path));
		CHECK(!path.empty());
		RecordingSession loaded;
		SessionStore loaded_store((dir + "/fallback").toStdString());
		CHECK(loaded_store.load(path, loaded));
		CHECK(loaded.frame_rate().num == fps.num && loaded.frame_rate().den == fps.den);
		CHECK(loaded.get_markers().at(0).type_index == 3);
		CHECK(loaded.get_markers().at(0).timecode_df == session.get_markers().at(0).timecode_df);
		QString alias = dir + "/別名-" + QString::number(fps.num) + ".json";
		write_file(alias, read_file(QString::fromStdString(path)));
		QByteArray original = read_file(QString::fromStdString(path));
		CHECK(loaded_store.load(alias.toStdString(), loaded));
		CHECK(loaded.update_marker(marker.id, "Updated", "#ffffff", "saved to source"));
		CHECK(loaded_store.save(loaded));
		CHECK(read_file(QString::fromStdString(path)) == original);
		CHECK(read_file(alias).contains("saved to source"));
		write_file(dir + "/bad.json", "{}");
		auto before = SessionCodec::encode(loaded);
		CHECK(!loaded_store.load((dir + "/bad.json").toStdString(), loaded));
		CHECK(SessionCodec::encode(loaded) == before);
	}
	std::cout << "PASS fractional FPS, type persistence, Unicode and source JSON isolation\n";
}

static void journaling(const QString &dir)
{
	RecordingSession first, second;
	SessionStore first_store, second_store;
	QString video = dir + "/reused.mkv";
	CHECK(begin(first_store, first, video.toStdString(), {60000, 1001}, 1920, 1080));
	auto marker = first.add_marker(1001, 0, "First", "#3498db", "", false);
	CHECK(first.update_marker(marker.id, "Type 3", "#e74c3c", "persisted", 3));
	CHECK(first_store.record_add(first.get_markers().front()));
	CHECK(first_store.finish(first, false));
	QStringList before = caches(dir);
	CHECK(before.size() == 1);
	QString first_cache = dir + "/" + before.front();
	QByteArray original = read_file(first_cache);
	CHECK(begin(second_store, second, video.toStdString(), {60000, 1001}, 1920, 1080));
	CHECK(caches(dir).size() == 2);
	CHECK(read_file(first_cache) == original);
	CHECK(second_store.finish(second, false));
	CHECK(!QFile::exists(dir + "/reused.json"));
	RecordingSession recovered;
	SessionStore recovered_store((dir + "/fallback").toStdString());
	CHECK(recovered_store.recover(first_cache.toStdString(), recovered));
	CHECK(recovered.get_markers().at(0).type_index == 3);
	CHECK(recovered.frame_rate().num == 60000 && recovered.frame_rate().den == 1001);
	CHECK(recovered_store.save(recovered));
	CHECK(!QFile::exists(first_cache));
	CHECK(caches(dir).isEmpty());
	write_file(dir + "/torn.tmp.jsonl", original + "{\"op\":");
	CHECK(recovered_store.recover((dir + "/torn.tmp.jsonl").toStdString(), recovered));
	CHECK(recovered.get_markers().size() == 1);
	auto recovered_before = SessionCodec::encode(recovered);
	write_file(dir + "/corrupt.tmp.jsonl", original + "{broken}\n");
	CHECK(!recovered_store.recover((dir + "/corrupt.tmp.jsonl").toStdString(), recovered));
	CHECK(SessionCodec::encode(recovered) == recovered_before);

	RecordingSession delayed;
	SessionStore delayed_store((dir + "/fallback").toStdString());
	CHECK(begin(delayed_store, delayed, "", {30000, 1001}, 1920, 1080));
	auto early = delayed.add_marker(1000, 0, "Before path", "#3498db", "early", false);
	CHECK(delayed_store.record_add(early));
	QString fallback = dir + "/fallback";
	CHECK(caches(fallback).size() == 1);
	QString fallback_cache = fallback + "/" + caches(fallback).front();
	delayed.set_video_path((dir + "/late.mkv").toStdString());
	CHECK(delayed_store.record_video_path(delayed.video_path()));
	CHECK(recovered_store.recover(fallback_cache.toStdString(), recovered));
	CHECK(recovered.get_markers().at(0).comment == "early");
	CHECK(recovered.video_path() == (dir + "/late.mkv").toStdString());
	CHECK(delayed_store.finish(delayed, true));
	CHECK(!QFile::exists(fallback_cache));

	RecordingSession failed;
	SessionStore failed_store((dir + "/fallback").toStdString());
	write_file(dir + "/blocked", "existing file");
	CHECK(!begin(failed_store, failed, (dir + "/blocked/video.mkv").toStdString(), {60, 1}, 1920, 1080));
	CHECK(!failed_store.journal_healthy());
	failed.add_marker(0, 0, "In memory", "", "", false);
	CHECK(!failed_store.finish(failed, true));
	CHECK(failed.get_markers().size() == 1);
	std::cout << "PASS unique journals, JSON disabled, delayed path recovery and I/O failure retention\n";
}

static void exports(const QString &dir)
{
	RecordingSession session;
	SessionStore session_store((dir + "/fallback").toStdString());
	CHECK(begin(session_store, session, (dir + "/exports.mkv").toStdString(), {60000, 1001}, 1920, 1080));
	session.add_marker(2000, 1, "late", "#ffffff", "& <tag>\n\ntext", false);
	session.add_marker(0, 0, "早い", "#000000", "comma, quote\"", false);
	session.add_marker(2500, 0, "same second", "", "control\x01", true);
	RecordingSession snapshot(session);
	CHECK(session_store.finish(session, true));
	session.clear_markers();
	CHECK(snapshot.get_markers().size() == 3);
	ExporterRegistry catalogue;
	auto registry = catalogue.get_all();
	CHECK(registry.size() == 8);
	for (const auto &exporter : registry) {
		QString path = dir + "/書出し." + QString::fromStdString(exporter->get_file_extension());
		CHECK(exporter->export_to_file(snapshot, path.toStdString()));
		CHECK(!read_file(path).isEmpty());
		CHECK(!exporter->export_to_file(
			snapshot, (dir + "/blocked/fail." + QString::fromStdString(exporter->get_file_extension()))
					  .toStdString()));
	}
	CHECK(read_file(dir + "/書出し.csv").startsWith(QByteArray::fromHex("efbbbf")));
	CHECK(read_file(dir + "/書出し.srt").startsWith(QByteArray::fromHex("efbbbf")));
	CHECK(!read_file(dir + "/書出し.xml").contains('\x01'));
	auto chapters = YoutubeExporter::generate_chapters(snapshot);
	CHECK(chapters.starts_with("00:00 "));
	CHECK(chapters.find("00:02 late") != std::string::npos);
	CHECK(chapters.find(" / same second") != std::string::npos);
	auto vtt = VttExporter().export_to_string(snapshot);
	CHECK(vtt.find("&amp; &lt;tag&gt;") != std::string::npos);
	CHECK(vtt.find("00:00:00.000") < vtt.find("00:00:02.000"));
	CHECK(vtt.find("<tag>") == std::string::npos);
	QPointer<QLayout> layout_guard;
	{
		ExportDialog dialog(snapshot, catalogue, [](const std::string &) { return false; });
		layout_guard = dialog.findChild<QGroupBox *>()->layout();
		snapshot.clear_markers();
		dialog.findChild<QButtonGroup *>()->button(5)->setChecked(true);
		CHECK(QMetaObject::invokeMethod(&dialog, "onCopyClicked", Qt::DirectConnection));
		CHECK(QApplication::clipboard()->text().contains("same second"));
		CHECK(QApplication::activeModalWidget() == nullptr);
	}
	CHECK(layout_guard.isNull());
	std::cout << "PASS all 8 exporters, snapshot, BOM, ordering and escaped VTT\n";
}

static void model_reentrancy()
{
	MarkerTableModel model;
	model.add_marker(MemoMarker::create(1, 0, {60, 1}, 0, "old", "", "", false), {60, 1});
	uint32_t emitted_id = 0;
	CHECK(model.setData(model.index(0, MarkerTableModel::Col_Label), "unapplied"));
	CHECK(model.data(model.index(0, MarkerTableModel::Col_Label)).toString() == "old");
	QObject::connect(&model, &MarkerTableModel::markerDataChanged, &model,
			 [&model](uint32_t, const QString &, const QString &) { model.clear(); });
	QObject::connect(&model, &MarkerTableModel::markerDataChanged, &model,
			 [&emitted_id](uint32_t id, const QString &, const QString &) { emitted_id = id; });
	CHECK(model.setData(model.index(0, MarkerTableModel::Col_Label), "new"));
	CHECK(emitted_id == 1);
	CHECK(model.rowCount() == 0);
	std::cout << "PASS model signal reentrancy\n";
}

static void export_refresh(const QString &dir, QMainWindow &window)
{
	FakeObs::reset(&window, dir + "/fallback");
	CHECK(obs_module_load());
	auto *content = qobject_cast<DockWidget *>(FakeObs::dock()->widget());
	auto &controller = content->controller();
	FakeObs::start(dir + "/export-refresh.mkv", 60);
	CHECK(controller.trigger_quick_marker(0, "original"));
	CHECK(QMetaObject::invokeMethod(content, "onExportClicked", Qt::DirectConnection));
	auto *dialog = content->findChild<ExportDialog *>();
	CHECK(dialog);
	const auto id = controller.session().get_markers().front().id;
	CHECK(controller.update_marker_data(id, "label", "", "refreshed"));
	CHECK(QMetaObject::invokeMethod(content, "onExportClicked", Qt::DirectConnection));
	CHECK(content->findChildren<ExportDialog *>().size() == 1);
	dialog->findChild<QButtonGroup *>()->button(5)->setChecked(true);
	CHECK(QMetaObject::invokeMethod(dialog, "onCopyClicked", Qt::DirectConnection));
	CHECK(QApplication::clipboard()->text().contains("refreshed"));
	// Drive real non-native file dialogs, changing the document inside their
	// nested event loops. Each write must retain its operation-start snapshot.
	auto save_during = [&](const QString &path, const auto &mutation) {
		QTimer picker;
		picker.setInterval(5);
		bool handled = false;
		QObject::connect(&picker, &QTimer::timeout, &picker, [&]() {
			auto *file_dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
			if (!file_dialog)
				return;
			picker.stop();
			mutation();
			file_dialog->selectFile(path);
			// selectFile does not replace a focused filename editor once visible.
			auto *filename = file_dialog->findChild<QLineEdit *>("fileNameEdit");
			CHECK(filename);
			filename->setText(path);
			CHECK(file_dialog->selectedFiles().first() == path);
			handled = QMetaObject::invokeMethod(file_dialog, "accept", Qt::DirectConnection);
		});
		const auto expected = SessionCodec::encode(controller.session());
		dialog->findChild<QButtonGroup *>()->button(0)->setChecked(true);
		picker.start();
		CHECK(QMetaObject::invokeMethod(dialog, "onExportClicked", Qt::DirectConnection));
		CHECK(handled);
		CHECK(QJsonDocument::fromJson(read_file(path)).object() == expected);
	};
	save_during(dir + "/export-during-edit.json", [&]() {
		CHECK(controller.update_marker_data(id, "label", "", "edited during picker"));
		CHECK(QMetaObject::invokeMethod(content, "onExportClicked", Qt::DirectConnection));
	});
	save_during(dir + "/export-during-split.json", [&]() {
		FakeObs::split(dir + "/export-split.mkv", 60);
		QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
		CHECK(controller.trigger_quick_marker(0, "new segment"));
		CHECK(QMetaObject::invokeMethod(content, "onExportClicked", Qt::DirectConnection));
	});
	FakeObs::stop();
	CHECK(controller.load_from_json((dir + "/export-during-edit.json").toStdString()));
	CHECK(QMetaObject::invokeMethod(content, "onExportClicked", Qt::DirectConnection));
	auto revision = controller.session();
	CHECK(revision.update_marker(id, "label", "#ffffff", "same UUID, another revision"));
	SessionStore writer;
	CHECK(writer.save(revision, (dir + "/export-revision.json").toStdString()));
	const auto previous_revision = controller.document_revision();
	CHECK(controller.load_from_json((dir + "/export-revision.json").toStdString()));
	CHECK(controller.document_revision() > previous_revision);
	CHECK(QMetaObject::invokeMethod(content, "onExportClicked", Qt::DirectConnection));
	dialog->findChild<QButtonGroup *>()->button(5)->setChecked(true);
	CHECK(QMetaObject::invokeMethod(dialog, "onCopyClicked", Qt::DirectConnection));
	CHECK(QApplication::clipboard()->text().contains("same UUID, another revision"));
	QPointer<ExportDialog> old_dialog(dialog);
	dialog->close();
	QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
	CHECK(old_dialog.isNull());
	CHECK(QMetaObject::invokeMethod(content, "onExportClicked", Qt::DirectConnection));
	CHECK(content->findChildren<ExportDialog *>().size() == 1);
	obs_module_unload();
}

static void metadata_caching(const QString &dir, QMainWindow &window)
{
	FakeObs::reset(&window, dir + "/fallback");
	FakeObs::set_rate(60000, 1001);
	FakeObs::set_encoder(1, 1920, 1080);
	ObsBridge bridge;
	bridge.initialize();
	CHECK(FakeObs::recording_output_queries() == 0);
	CHECK(FakeObs::metadata_queries() == 0);
	FakeObs::start(dir + "/metadata.mkv", 60);
	const auto first = bridge.snapshot();
	CHECK(first.fps.num == 60000 && first.width == 1920);
	const auto queries = FakeObs::metadata_queries();
	FakeObs::set_frames(120);
	CHECK(bridge.snapshot().presentation_ns == 2002000000ULL);
	CHECK(bridge.snapshot().fps.num == first.fps.num);
	CHECK(FakeObs::metadata_queries() == queries);
	FakeObs::replace_encoder(2, 1280, 720);
	const auto changed = bridge.snapshot();
	CHECK(changed.fps.num == 30000 && changed.width == 1280 && changed.height == 720);
	CHECK(FakeObs::metadata_queries() > queries);
	FakeObs::stop();
	FakeObs::set_encoder(1, 640, 480);
	FakeObs::start(dir + "/metadata-next.mkv");
	CHECK(bridge.snapshot().width == 640 && bridge.snapshot().fps.num == 60000);
	FakeObs::stop();
	FakeObs::video_info_available(false);
	FakeObs::start(dir + "/metadata-retry.mkv");
	CHECK(bridge.snapshot().fps.num == 60);
	FakeObs::video_info_available(true);
	CHECK(bridge.snapshot().fps.num == 60000);
	FakeObs::stop();
	bridge.shutdown();
	const auto after = FakeObs::metadata_queries();
	CHECK(!bridge.snapshot().recording && FakeObs::metadata_queries() == after);
	CHECK(FakeObs::output_refs() == 0);
}

static void lifecycle_and_ui(const QString &dir, QMainWindow &window)
{
	FakeObs::reset(&window, dir + "/fallback");
	CHECK(obs_module_load());
	CHECK(obs_module_load());
	CHECK(FakeObs::recording_output_queries() == 0);
	CHECK(FakeObs::invalid_frontend_calls() == 0);
	CHECK(FakeObs::callbacks() == 2 && FakeObs::save_callbacks() == 1 && FakeObs::hotkeys() == 5);
	CHECK(FakeObs::dock());
	CHECK(!qobject_cast<QDockWidget *>(FakeObs::dock()->widget()));
	CHECK(FakeObs::dock()->findChildren<QDockWidget *>().empty());
	auto *table = FakeObs::dock()->findChild<QTableView *>();
	CHECK(table);
	FakeObs::dock()->show();
	window.show();
	drain();
	auto &controller = qobject_cast<DockWidget *>(FakeObs::dock()->widget())->controller();
	CHECK(!controller.trigger_quick_marker(0));
	CHECK(FakeObs::recording_output_queries() == 0);
	FakeObs::set_rate(60000, 1001);
	FakeObs::start(dir + "/segment1.mkv", 599);
	CHECK(controller.trigger_quick_marker(0));
	CHECK(table->model()->rowCount() == 1);
	CHECK(table->model()->setData(table->model()->index(0, MarkerTableModel::Col_Comment), "UI edit"));
	CHECK(controller.session().get_markers().front().comment == "UI edit");
	CHECK(table->model()->data(table->model()->index(0, MarkerTableModel::Col_Comment)).toString() == "UI edit");
	uint32_t id = controller.session().get_markers().at(0).id;
	CHECK(controller.update_marker_type(id, 3));
	CHECK(controller.session().get_markers().at(0).type_index == 3);
	FakeObs::set_paused(true);
	CHECK(controller.trigger_quick_marker(1));
	CHECK(controller.session().get_markers().back().is_paused);
	FakeObs::set_paused(false);
	std::thread split_thread([&dir]() { FakeObs::split(dir + "/segment2.mkv", 600); });
	split_thread.join();
	CHECK(controller.session().video_path() == (dir + "/segment1.mkv").toStdString());
	drain();
	CHECK(controller.session().video_path() == (dir + "/segment2.mkv").toStdString());
	CHECK(controller.current_record_ms() == 0);
	FakeObs::set_frames(660);
	CHECK(controller.trigger_quick_marker(0));
	CHECK(controller.session().get_markers().at(0).timestamp_ms == 1001);
	CHECK(read_file(dir + "/segment1.json").contains("Cut / Edit"));
	auto *content = qobject_cast<DockWidget *>(FakeObs::dock()->widget());
	CHECK(QMetaObject::invokeMethod(content, "onExportClicked", Qt::DirectConnection));
	CHECK(QMetaObject::invokeMethod(content, "onExportClicked", Qt::DirectConnection));
	CHECK(content->findChildren<ExportDialog *>().size() == 1);
	CHECK(content->findChild<ExportDialog *>()->windowModality() == Qt::NonModal);
	CHECK(QMetaObject::invokeMethod(content, "onSettingsClicked", Qt::DirectConnection));
	CHECK(QMetaObject::invokeMethod(content, "onSettingsClicked", Qt::DirectConnection));
	CHECK(content->findChildren<SettingsDialog *>().size() == 1);
	CHECK(QApplication::activeModalWidget() == nullptr);
	CHECK(FakeObs::output_refs() == 1 && FakeObs::file_callbacks() == 1);

	QTimer::singleShot(0, [&controller]() {
		auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
		CHECK(menu);
		controller.clear_markers();
		for (int i = 0; i < 40; ++i)
			controller.trigger_quick_marker(0);
		menu->setActiveAction(menu->actions().front());
		QKeyEvent key(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
		QApplication::sendEvent(menu, &key);
	});
	QPoint point = table->visualRect(table->model()->index(0, 0)).center();
	CHECK(QMetaObject::invokeMethod(FakeObs::dock()->widget(), "onContextMenuRequested", Qt::DirectConnection,
					Q_ARG(QPoint, point)));
	CHECK(QApplication::clipboard()->text() == "00:00:01;00");
	FakeObs::stop();
	CHECK(FakeObs::output_refs() == 0 && FakeObs::file_callbacks() == 0);
	const auto queries_after_stop = FakeObs::recording_output_queries();
	CHECK(!controller.trigger_quick_marker(0));
	CHECK(FakeObs::recording_output_queries() == queries_after_stop);
	FakeObs::start(dir + "/pending1.mkv");
	CHECK(controller.trigger_quick_marker(0));
	FakeObs::split(dir + "/pending2.mkv", 600);
	FakeObs::stop();
	CHECK(controller.session().video_path() == (dir + "/pending2.mkv").toStdString());
	CHECK(QFile::exists(dir + "/pending1.json") && !QFile::exists(dir + "/pending2.json"));
	QPointer<DockWidget> removed_content = qobject_cast<DockWidget *>(FakeObs::dock()->widget());
	obs_module_unload();
	CHECK(removed_content.isNull());
	CHECK(FakeObs::callbacks() == 0 && FakeObs::hotkeys() == 0);
	CHECK(obs_module_load());
	auto &reloaded = qobject_cast<DockWidget *>(FakeObs::dock()->widget())->controller();
	FakeObs::start(dir + "/reload.mkv");
	FakeObs::hotkey(0);
	CHECK(reloaded.session().get_markers().size() == 1);
	CHECK(FakeObs::dock()->findChild<QTableView *>()->model()->rowCount() == 1);
	FakeObs::stop();
	FakeObs::set_encoder(2, 1280, 720);
	FakeObs::start(dir + "/divisor.mkv", 30);
	CHECK(reloaded.trigger_quick_marker(0));
	CHECK(reloaded.session().frame_rate().num == 30000 && reloaded.session().frame_rate().den == 1001);
	CHECK(reloaded.session().get_markers().at(0).timestamp_ms == 1001);
	CHECK(reloaded.session().width() == 1280 && reloaded.session().height() == 720);
	FakeObs::exit();
	drain();
	obs_module_unload();
	CHECK(FakeObs::invalid_frontend_calls() == 0);
	CHECK(FakeObs::callbacks() == 0 && FakeObs::save_callbacks() == 0 && FakeObs::hotkeys() == 0);
	CHECK(FakeObs::output_refs() == 0 && FakeObs::file_callbacks() == 0);
	CHECK(!FakeObs::dock());
	CHECK(QFile::exists(dir + "/divisor.json"));
	FakeObs::reset(&window, dir + "/fallback");
	FakeObs::reject_dock(true);
	CHECK(!obs_module_load());
	CHECK(FakeObs::callbacks() == 0 && FakeObs::save_callbacks() == 0 && FakeObs::hotkeys() == 0);
	CHECK(FakeObs::recording_output_queries() == 0 && FakeObs::invalid_frontend_calls() == 0);
	FakeObs::reject_dock(false);
	// A late load during recording must still attach, stamp and flush on unload.
	FakeObs::start(dir + "/already-recording.mkv", 30);
	CHECK(obs_module_load());
	auto &late = qobject_cast<DockWidget *>(FakeObs::dock()->widget())->controller();
	CHECK(late.is_recording());
	CHECK(!late.trigger_quick_marker(0)); // Wait for the first timed packet after attachment.
	FakeObs::set_frames(30);
	CHECK(late.trigger_quick_marker(0));
	CHECK(late.session().get_markers().at(0).timestamp_ms == 1001);
	CHECK(FakeObs::recording_output_queries() == 1 && FakeObs::output_refs() == 1);
	obs_module_unload();
	CHECK(FakeObs::output_refs() == 0 && FakeObs::file_callbacks() == 0);
	CHECK(FakeObs::callbacks() == 0 && FakeObs::hotkeys() == 0);
	CHECK(FakeObs::invalid_frontend_calls() == 0);
	CHECK(QFile::exists(dir + "/already-recording.json"));
	std::cout << "PASS UI hierarchy, context menu mutation, paused markers, split, reload, EXIT and dock failure\n";
}

static void presentation_time(const QString &dir, QMainWindow &window)
{
	FakeObs::reset(&window, dir + "/clock-cache");
	FakeObs::set_rate(60, 1);
	FakeObs::set_encoder(1, 1920, 1080);
	ObsBridge bridge;
	bridge.initialize();
	CHECK(FakeObs::recording_output_queries() == 0 && FakeObs::packet_callbacks() == 0);
	FakeObs::start(dir + "/clock.mkv");
	CHECK(FakeObs::packet_callbacks() == 1);
	FakeObs::set_frames(30);                 // Encoded output has delivered only half a second.
	FakeObs::set_video_clock(2000000000ULL); // The rendered video is already at one second.
	CHECK(bridge.snapshot().presentation_ns == 1000000000ULL && bridge.snapshot().clock_ready);
	// B-frame delivery order does not rewind the calibration anchor.
	FakeObs::video_packet(12, 60, 1200000000ULL);
	CHECK(bridge.snapshot().presentation_ns == 1000000000ULL);
	FakeObs::set_paused(true);
	FakeObs::set_video_clock(9000000000ULL);
	CHECK(bridge.snapshot().presentation_ns == 1000000000ULL);
	FakeObs::set_paused(false);
	FakeObs::set_video_clock(10000000000ULL);
	CHECK(bridge.snapshot().presentation_ns == 2000000000ULL);
	FakeObs::video_packet(54, 60, 1900000000ULL); // Delayed pre-pause packet.
	CHECK(bridge.snapshot().presentation_ns == 2000000000ULL);
	FakeObs::video_packet(90, 60, 9500000000ULL, true);
	CHECK(bridge.snapshot().presentation_ns == 2000000000ULL);
	uint64_t boundary = 0;
	QObject::connect(&bridge, &RecordingGateway::recordingFileChanged,
			 [&boundary](const QString &, uint64_t time_ns) { boundary = time_ns; });
	// The stub split publishes a keyframe PTS; verify that the queued event uses
	// that presentation boundary rather than the number of output packets.
	FakeObs::split(dir + "/clock-next.mkv", 180);
	bridge.drain_pending_events();
	CHECK(boundary == 3000000000ULL);
	FakeObs::stop();
	CHECK(FakeObs::packet_callbacks() == 0 && FakeObs::output_refs() == 0);
	FakeObs::set_rate(60000, 1001);
	FakeObs::start(dir + "/clock-fractional.mkv");
	FakeObs::set_video_clock(2001000000ULL);
	CHECK(bridge.snapshot().presentation_ns == 1001000000ULL);
	FakeObs::stop();
	FakeObs::timed_packets(false);
	int estimates = 0;
	QObject::connect(&bridge, &RecordingGateway::integrationWarning,
			 [&estimates](const QString &) { ++estimates; });
	FakeObs::start(dir + "/clock-no-audio.mkv");
	CHECK(estimates == 1 && bridge.snapshot().clock_ready);
	FakeObs::stop();
	bridge.shutdown();
	CHECK(FakeObs::invalid_frontend_calls() == 0);
	FakeObs::reset(&window, dir + "/fallback");
}

static void notification_severity(const QString &dir)
{
	QMainWindow window;
	PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
	auto settings = config.values();
	settings.show_status_bar_notification = false;
	CHECK(config.save(settings));
	StatusNotifier notifier(window, config);
	notifier.initialize();
	notifier.notify("ordinary", 3000, NotificationSeverity::Info);
	CHECK(window.statusBar()->currentMessage().isEmpty());
	notifier.notify("save failed", 5000, NotificationSeverity::Warning);
	CHECK(window.statusBar()->currentMessage() == "save failed");
	notifier.notify("data at risk", 5000, NotificationSeverity::Error);
	CHECK(window.statusBar()->currentMessage() == "data at risk");
	notifier.shutdown();
	notifier.notify("after shutdown", 5000, NotificationSeverity::Error);
	CHECK(window.statusBar()->currentMessage() == "data at risk");
	settings.show_status_bar_notification = true;
	CHECK(config.save(settings));
}

static void global_hotkeys(const QString &dir, QMainWindow &window)
{
	const auto home = dir + "/global-hotkeys";
	FakeObs::reset(&window, home);
	{
		ObsBridge bridge;
		bridge.initialize();
		CHECK(FakeObs::recording_output_queries() == 0);
		FakeObs::load_scene_hotkeys("LEGACY");
		CHECK(FakeObs::hotkey_binding(0).isEmpty());
		CHECK(!QFile::exists(home + "/hotkeys.json"));
		FakeObs::set_hotkey_binding(0, "GLOBAL");
		FakeObs::set_hotkey_binding(4, "FOCUS");
		FakeObs::save_scene_hotkeys();
		CHECK(QFile::exists(home + "/hotkeys.json"));
		FakeObs::load_scene_hotkeys("DIFFERENT-COLLECTION");
		CHECK(FakeObs::hotkey_binding(0) == "GLOBAL");
		CHECK(FakeObs::hotkey_binding(4) == "FOCUS");
		bridge.shutdown();
	}
	FakeObs::reset(&window, home);
	{
		ObsBridge bridge;
		bridge.initialize();
		CHECK(FakeObs::hotkey_binding(0) == "GLOBAL");
		CHECK(FakeObs::hotkey_binding(4) == "FOCUS");
		FakeObs::load_scene_hotkeys("NEW-COLLECTION");
		CHECK(FakeObs::hotkey_binding(0) == "GLOBAL");
		bridge.shutdown();
	}
	const auto corrupt_home = dir + "/corrupt-hotkeys";
	CHECK(QDir().mkpath(corrupt_home));
	write_file(corrupt_home + "/hotkeys.json", "{corrupt");
	FakeObs::reset(&window, corrupt_home);
	{
		ObsBridge bridge;
		int warnings = 0;
		QObject::connect(&bridge, &RecordingGateway::integrationWarning,
				 [&warnings](const QString &) { ++warnings; });
		bridge.initialize();
		CHECK(warnings == 1);
		FakeObs::load_scene_hotkeys("MUST-NOT-OVERWRITE");
		FakeObs::save_scene_hotkeys();
		bridge.shutdown();
		CHECK(read_file(corrupt_home + "/hotkeys.json") == "{corrupt");
	}
	FakeObs::reset(&window, dir + "/fallback");
	CHECK(FakeObs::hotkeys() == 0 && FakeObs::callbacks() == 0 && FakeObs::save_callbacks() == 0);
}

static void edit_actions(const QString &dir, QMainWindow &window)
{
	FakeObs::reset(&window, dir + "/edit-action-cache");
	FakeObs::set_rate(60, 1);
	FakeObs::set_encoder(1, 1920, 1080);
	CHECK(obs_module_load());
	auto *content = qobject_cast<DockWidget *>(FakeObs::dock()->widget());
	auto &controller = content->controller();
	auto *table = content->findChild<QTableView *>();
	auto *undo = content->findChild<QAction *>("UndoMarkers");
	auto *redo = content->findChild<QAction *>("RedoMarkers");
	CHECK(undo && redo && !undo->isEnabled() && !redo->isEnabled());
	CHECK(undo->shortcuts() == QKeySequence::keyBindings(QKeySequence::Undo));
	CHECK(redo->shortcuts() == QKeySequence::keyBindings(QKeySequence::Redo));
	FakeObs::start(dir + "/edit-action.mkv");
	CHECK(controller.trigger_quick_marker(0, "retained memo"));
	CHECK(controller.trigger_quick_marker(1));
	const auto id = controller.session().get_markers().front().id;
	CHECK(controller.delete_marker(id) && table->model()->rowCount() == 1);
	undo->trigger();
	CHECK(table->model()->rowCount() == 2 && controller.session().get_markers().front().id == id);
	CHECK(table->model()->index(0, MarkerTableModel::Col_Comment).data().toString() == "retained memo");
	redo->trigger();
	CHECK(table->model()->rowCount() == 1);
	undo->trigger();
	CHECK(table->model()->setData(table->model()->index(0, MarkerTableModel::Col_Label), "custom label"));
	CHECK(controller.update_marker_type(id, 2));
	undo->trigger();
	CHECK(controller.session().get_markers().front().type_index == 0);
	CHECK(table->model()->index(0, MarkerTableModel::Col_Label).data().toString() == "custom label");
	FakeObs::stop();
	obs_module_unload();
	FakeObs::reset(&window, dir + "/fallback");
}

static void unsaved_menu_document_changes(const QString &dir, QMainWindow &window)
{
	// Save, Export and Discard all refer to the document named when the menu opens.
	for (int operation = 0; operation < 3; ++operation) {
		const auto prefix = dir + QString("/stale-menu-%1").arg(operation);
		FakeObs::reset(&window, prefix + "-cache");
		FakeObs::set_rate(60, 1);
		FakeObs::set_encoder(1, 1920, 1080);
		CHECK(QDir().mkpath(prefix + "-a.json"));
		CHECK(QDir().mkpath(prefix + "-b.json"));
		CHECK(obs_module_load());
		auto *content = qobject_cast<DockWidget *>(FakeObs::dock()->widget());
		auto &controller = content->controller();
		FakeObs::start(prefix + "-a.mkv");
		CHECK(controller.trigger_quick_marker(0, "A retained"));
		FakeObs::stop();
		CHECK(controller.has_unsaved_current());
		bool rejected = false;
		QString current_journal;
		QTimer::singleShot(0, [&]() {
			auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
			CHECK(menu && menu->actions().size() == 1);
			auto *original = menu->actions().front();
			CHECK(original->text().contains("-a.mkv"));
			FakeObs::start(prefix + "-b.mkv");
			CHECK(controller.trigger_quick_marker(0, "B must survive"));
			FakeObs::stop();
			CHECK(controller.has_unsaved_current());
			current_journal = caches(dir).filter(QFileInfo(prefix).fileName() + "-b.").value(0);
			CHECK(!current_journal.isEmpty());
			menu->setActiveAction(original);
			QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
			QApplication::sendEvent(menu, &right);
			QTimer::singleShot(0, [&]() {
				auto *submenu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
				CHECK(submenu && submenu->actions().size() == 3);
				submenu->setActiveAction(submenu->actions()[operation]);
				QTimer::singleShot(0, [&]() {
					auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
					// QMessageBox ignores window titles on macOS. Check the
					// diagnostic itself on every platform.
					CHECK(box &&
					      box->text() ==
						      "The current document changed. Choose the unsaved document again.");
					rejected = true;
					box->button(QMessageBox::Ok)->click();
				});
				QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
				QApplication::sendEvent(submenu, &enter);
			});
		});
		CHECK(QMetaObject::invokeMethod(content, "onUnsavedClicked", Qt::DirectConnection));
		CHECK(rejected && controller.session().video_path() == (prefix + "-b.mkv").toStdString());
		CHECK(controller.session().get_markers().size() == 1);
		CHECK(controller.session().get_markers()[0].comment == "B must survive");
		CHECK(controller.has_unsaved_current() && controller.unsaved_documents().size() == 1);
		CHECK(QFile::exists(dir + "/" + current_journal));
		obs_module_unload();
	}
	FakeObs::reset(&window, dir + "/fallback");
}

static void localization(const QString &dir, QMainWindow &window)
{
	FakeObs::reset(&window, dir + "/locale-cache");
	FakeObs::set_locale(true);
	CHECK(obs_module_load());
	auto *content = qobject_cast<DockWidget *>(FakeObs::dock()->widget());
	CHECK(content->windowTitle().contains(QString::fromUtf8("マーカー")));
	CHECK(FakeObs::hotkey_description(4).contains(QString::fromUtf8("フォーカス")));
	CHECK(memo::text("Unknown English fallback") == "Unknown English fallback");
	CHECK(QCoreApplication::translate("SettingsDialog", "Settings") == "Settings");
	CHECK(memo::text("JSON File") == "JSONファイル");
	const auto buttons = content->findChildren<QPushButton *>();
	for (const auto *label : {"マーカー1", "チャプター", "ハイライト", "カット / 編集", "エクスポート..."}) {
		CHECK(std::any_of(buttons.begin(), buttons.end(),
				  [label](auto *button) { return button->text().contains(QString::fromUtf8(label)); }));
	}
	CHECK(memo::text("Field '%1': expected %2; actual %3.").contains(QString::fromUtf8("実際の値")));
	CHECK(memo::text("Failed to write to:\n%1").contains(QString::fromUtf8("書き込めません")));
	PluginConfig config((dir + "/" + __func__ + ".ini").toStdString());
	SettingsDialog settings(config);
	CHECK(settings.windowTitle().contains(QString::fromUtf8("設定")));
	auto *table = content->findChild<QTableView *>();
	CHECK(table->model()->headerData(MarkerTableModel::Col_Comment, Qt::Horizontal).toString() ==
	      QString::fromUtf8("コメント / メモ"));
	FakeObs::start(dir + "/localized.mkv");
	CHECK(content->controller().trigger_quick_marker(0));
	CHECK(window.statusBar()->currentMessage().contains(QString::fromUtf8("記録しました")));
	CHECK(content->controller().session().get_markers().front().label == "マーカー1");
	FakeObs::stop();
	obs_module_unload();
	CHECK(QCoreApplication::translate("SettingsDialog", "Settings") == "Settings");
	FakeObs::reset(&window, dir + "/fallback");
}

static void worker_hotkeys_at_stop(const QString &dir, QMainWindow &window)
{
	FakeObs::reset(&window, dir + "/hotkey-cache");
	FakeObs::set_rate(60, 1);
	FakeObs::set_encoder(1, 1920, 1080);
	CHECK(obs_module_load());
	auto &controller = qobject_cast<DockWidget *>(FakeObs::dock()->widget())->controller();
	FakeObs::start(dir + "/worker-stop.mkv", 30);
	std::thread hotkeys([] {
		FakeObs::hotkey(1);
		FakeObs::hotkey(2);
	});
	hotkeys.join();
	FakeObs::stop();
	const auto stopped = controller.session().get_markers();
	FakeObs::start(dir + "/worker-next.mkv", 10);
	drain();
	FakeObs::stop();
	CHECK(!QFile::exists(dir + "/worker-next.json"));
	CHECK(stopped.size() == 2 && stopped[0].type_index == 1 && stopped[1].type_index == 2);
	CHECK(QFile::exists(dir + "/worker-stop.json"));
	std::thread idle([] { FakeObs::hotkey(0); });
	idle.join();
	FakeObs::start(dir + "/worker-idle.mkv", 20);
	drain();
	FakeObs::stop();
	CHECK(!QFile::exists(dir + "/worker-idle.json"));
	obs_module_unload();
}

static void clear_confirmation_race(const QString &dir, QMainWindow &window)
{
	FakeObs::reset(&window, dir + "/confirm-cache");
	CHECK(obs_module_load());
	auto *dock = qobject_cast<DockWidget *>(FakeObs::dock()->widget());
	auto &controller = dock->controller();
	FakeObs::start(dir + "/confirm.mkv", 30);
	CHECK(controller.trigger_quick_marker(0));
	QTimer::singleShot(0, [&] {
		auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
		CHECK(box);
		CHECK(controller.trigger_quick_marker(1, "new marker"));
		box->button(QMessageBox::Yes)->click();
	});
	CHECK(QMetaObject::invokeMethod(dock, "onClearClicked", Qt::DirectConnection));
	CHECK(controller.session().get_markers().size() == 2);
	CHECK(controller.session().get_markers().back().comment == "new marker");
	QTimer::singleShot(0, [] {
		auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
		CHECK(box);
		box->button(QMessageBox::Yes)->click();
	});
	CHECK(QMetaObject::invokeMethod(dock, "onClearClicked", Qt::DirectConnection));
	CHECK(controller.session().get_markers().empty());
	FakeObs::stop();
	CHECK(!QFile::exists(dir + "/confirm.json"));
	obs_module_unload();
}

static void late_recording_metadata(const QString &dir, QMainWindow &window)
{
	FakeObs::reset(&window, dir + "/late-video");
	FakeObs::set_rate(30, 1);
	FakeObs::set_encoder(1, 1280, 720);
	FakeObs::video_info_available(false);
	CHECK(obs_module_load());
	auto &controller = qobject_cast<DockWidget *>(FakeObs::dock()->widget())->controller();
	FakeObs::start(dir + "/late-video.mkv", 30);
	FakeObs::video_info_available(true);
	FakeObs::set_rate(0, 1);
	controller.check_recording_file_changed();
	FakeObs::set_rate(30, 1);
	CHECK(controller.trigger_quick_marker(1));
	CHECK(controller.session().get_markers().front().timestamp_ms == 1000);
	CHECK(controller.session().frame_rate().num == 30);
	// Refresh the encoder while the document already has a 30 fps frame grid.
	FakeObs::set_rate(60, 1);
	FakeObs::replace_encoder(1, 1280, 720);
	FakeObs::set_frames(120);
	CHECK(controller.trigger_quick_marker(2));
	CHECK(controller.session().get_markers().back().frame_index == 60);
	FakeObs::split(dir + "/late-video-next.mkv", 90);
	drain();
	CHECK(controller.session().frame_rate().num == 30);
	CHECK(controller.session().get_markers().size() == 1);
	CHECK(controller.session().get_markers().front().frame_index == 15);
	FakeObs::set_frames(180);
	CHECK(controller.trigger_quick_marker(0));
	FakeObs::stop();
	SessionStore reader;
	RecordingSession result;
	CHECK(reader.load((dir + "/late-video-next.json").toStdString(), result));
	CHECK(result.get_markers().size() == 2);
	CHECK(result.get_markers()[0].timestamp_ms == 500);
	CHECK(result.get_markers()[1].timestamp_ms == 1500);
	obs_module_unload();
}

int main(int argc, char **argv)
{
	QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
	QApplication app(argc, argv);
	// Native macOS styles expect Cocoa window handles; minimal has synthetic IDs.
	// A portable style keeps headless tests independent of the host window system.
	QApplication::setStyle("Fusion");
	std::cout << std::unitbuf;
	std::cerr << std::unitbuf;
	QTemporaryDir dir(QDir::currentPath() + "/regression-data-XXXXXX");
	if (!dir.isValid())
		return 1;
	QMainWindow window;
	FakeObs::reset(&window, dir.path() + "/fallback");
	try {
		worker_hotkeys_at_stop(dir.path(), window);
		clear_confirmation_race(dir.path(), window);
		late_recording_metadata(dir.path(), window);
		unsaved_menu_document_changes(dir.path(), window);
		notification_severity(dir.path());
		presentation_time(dir.path(), window);
		localization(dir.path(), window);
		edit_actions(dir.path(), window);
		global_hotkeys(dir.path(), window);
		timecodes();
		persistence(dir.path());
		journaling(dir.path());
		exports(dir.path());
		model_reentrancy();
		export_refresh(dir.path(), window);
		metadata_caching(dir.path(), window);
		lifecycle_and_ui(dir.path(), window);
		std::cout << "All regression groups passed\n";
		return 0;
	} catch (const std::exception &error) {
		std::cerr << error.what() << "\n";
		obs_module_unload();
		return 1;
	}
}
