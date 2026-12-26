#pragma once

#include "exporter-base.hpp"
#include "recording-session.hpp"

#include <functional>
#include <memory>
#include <vector>
#include <QButtonGroup>
#include <QDialog>
#include <QPushButton>

class ExporterRegistry;

class ExportDialog : public QDialog {
	Q_OBJECT

public:
	void set_snapshot(const RecordingSession &session);
	explicit ExportDialog(const RecordingSession &session, const ExporterRegistry &exporters,
			      std::function<bool(const std::string &)> reserved, QWidget *parent = nullptr);

private slots:
	void onExportClicked();
	void onCopyClicked();
	void onSelectionChanged(int id);

private:
	void setup_ui();

	std::function<bool(const std::string &)> reserved_;
	std::shared_ptr<const RecordingSession> session_;
	QButtonGroup *btn_group_ = nullptr;
	QPushButton *btn_copy_ = nullptr;
	std::vector<std::shared_ptr<IExporter>> exporters_;
};
