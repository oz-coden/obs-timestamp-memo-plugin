#include "unsaved-documents.hpp"
#include "session-store.hpp"
#include <QFileInfo>
#include <algorithm>

const UnsavedDocument *UnsavedDocuments::find_by_path(const std::string &path) const
{
	for (const auto &entry : entries_)
		if (SessionStore::same_file(entry.recovery_path, path) ||
		    SessionStore::same_file(entry.journal_path, path))
			return &entry;
	return nullptr;
}

void UnsavedDocuments::release(uint64_t id)
{
	// The controller adopted this journal. Only the new owner may remove it.
	std::erase_if(entries_, [id](const auto &entry) { return entry.id == id; });
}

void UnsavedDocuments::discover()
{
	for (const auto &path : store_.recovery_copies()) {
		if (std::any_of(entries_.begin(), entries_.end(),
				[&path](const auto &entry) { return entry.recovery_path == path; }))
			continue;
		RecordingSession document;
		SessionStore reader;
		const auto title =
			reader.load(path, document)
				? QFileInfo(QString::fromStdString(document.video_path())).fileName().toStdString()
				: QFileInfo(QString::fromStdString(path)).fileName().toStdString();
		entries_.push_back({next_id_++, title, path, {}, std::nullopt});
	}
}

size_t UnsavedDocuments::memory_count() const
{
	return static_cast<size_t>(std::count_if(entries_.begin(), entries_.end(),
						 [](const auto &entry) { return entry.memory.has_value(); }));
}

bool UnsavedDocuments::retain(const RecordingSession &session, bool split_partition)
{
	UnsavedDocument document;
	document.title = QFileInfo(QString::fromStdString(session.video_path())).fileName().toStdString();
	if (document.title.empty())
		document.title = session.session_id().substr(0, 8);
	document.journal_path = store_.cache_path();
	if (store_.journal_healthy() && QFile::exists(QString::fromStdString(document.journal_path)))
		document.recovery_path = document.journal_path;
	else
		document.recovery_path = store_.create_recovery_copy(session);
	if (document.recovery_path.empty()) {
		// A late split partitions markers we already hold. Keep both halves
		// even at the limit, then let the controller suspend new stamps.
		if (!split_partition && memory_count() >= memory_limit)
			return false;
		document.memory = session;
	}
	document.id = next_id_++;
	entries_.push_back(std::move(document));
	return true;
}

bool UnsavedDocuments::read(uint64_t id, RecordingSession &document) const
{
	for (const auto &entry : entries_) {
		if (entry.id != id)
			continue;
		if (entry.memory) {
			document = *entry.memory;
			return true;
		}
		SessionStore reader;
		return QString::fromStdString(entry.recovery_path).endsWith(".tmp.jsonl")
			       ? reader.recover(entry.recovery_path, document)
			       : reader.load(entry.recovery_path, document);
	}
	return false;
}

void UnsavedDocuments::acknowledge_saved(uint64_t id, const std::string &path)
{
	auto it = std::find_if(entries_.begin(), entries_.end(), [id](const auto &entry) { return entry.id == id; });
	if (it == entries_.end())
		return;
	for (const auto &cache : {it->recovery_path, it->journal_path})
		if (!cache.empty() && !SessionStore::same_file(cache, path))
			QFile::remove(QString::fromStdString(cache));
	entries_.erase(it);
}

bool UnsavedDocuments::discard(uint64_t id)
{
	auto entry = std::find_if(entries_.begin(), entries_.end(), [id](const auto &item) { return item.id == id; });
	if (entry == entries_.end())
		return false;
	// Keep the authoritative recovery copy until ancillary journal removal succeeds.
	for (const auto &path : {entry->journal_path, entry->recovery_path})
		if (!path.empty() && QFile::exists(QString::fromStdString(path)) &&
		    !QFile::remove(QString::fromStdString(path))) {
			return false;
		}
	entries_.erase(entry);

	return true;
}

bool UnsavedDocuments::persist()
{
	bool durable = true;
	for (auto &entry : entries_) {
		RecordingSession document;
		if (!entry.memory && !QString::fromStdString(entry.recovery_path).endsWith(".tmp.jsonl"))
			continue;
		if (!read(entry.id, document))
			continue;
		const auto copy = store_.create_recovery_copy(document);
		if (!copy.empty()) {
			for (auto *path : {&entry.journal_path, &entry.recovery_path})
				if (!path->empty() && QFile::remove(QString::fromStdString(*path)))
					path->clear();
			entry.recovery_path = copy;
			entry.memory.reset();
		} else if (entry.memory)
			durable = false;
	}
	return durable;
}
