#pragma once
#include "recording-session.hpp"
#include <optional>
#include <vector>

class SessionStore;

struct UnsavedDocument {
	uint64_t id = 0;
	std::string title, recovery_path, journal_path;
	std::optional<RecordingSession> memory;
};

// Retains detached recordings, preferring a durable journal or snapshot over RAM.
// The active document and recording transitions belong to the controller.
class UnsavedDocuments {
public:
	explicit UnsavedDocuments(SessionStore &store) : store_(store) {}
	void discover();
	const UnsavedDocument *find_by_path(const std::string &path) const;
	void release(uint64_t id);
	bool retain(const RecordingSession &session, bool split_partition);
	bool read(uint64_t id, RecordingSession &document) const;
	void acknowledge_saved(uint64_t id, const std::string &path);
	bool discard(uint64_t id);
	bool persist();
	bool over_limit() const { return memory_count() > memory_limit; }
	const std::vector<UnsavedDocument> &entries() const { return entries_; }

private:
	static constexpr size_t memory_limit = 8;
	size_t memory_count() const;
	SessionStore &store_;
	std::vector<UnsavedDocument> entries_;
	uint64_t next_id_ = 1;
};
