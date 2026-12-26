#pragma once
#include "recording-session.hpp"
#include <QJsonObject>
#include <optional>

class QIODevice;
class QFile;

namespace SessionJournal {
QJsonObject header(const RecordingSession &session);
QJsonObject add(const MemoMarker &marker, std::optional<size_t> row = {});
bool write(QIODevice &file, const QJsonObject &operation);
bool read(QFile &file, RecordingSession &document, QString &error);
} // namespace SessionJournal
