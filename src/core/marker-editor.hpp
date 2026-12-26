#pragma once
#include "marker-edit-history.hpp"
#include "plugin-settings.hpp"
#include "recording-session.hpp"

// Edits one document. The caller supplies the recording clock and handles
// persistence and presentation after the entire command has succeeded.
class MarkerEditor {
public:
	explicit MarkerEditor(RecordingSession &document) : document_(document) {}
	MarkerEditor(const MarkerEditor &) = delete;
	MarkerEditor &operator=(const MarkerEditor &) = delete;

	enum class Operation { Insert, Update, Remove, Clear };
	struct Change {
		Operation operation;
		size_t row = 0;
		uint32_t id = 0;
	};
	enum class Status { Unchanged, Applied, HistoryLimit, IdExhausted, HistoryConflict };
	struct Result {
		Status status = Status::Unchanged;
		// Insert/update rows refer to the committed document. Removals carry
		// the original row and ID. No references into the undo stack escape.
		std::vector<Change> changes;
	};

	Result stamp(uint64_t frame, int type, const std::string &comment, bool paused, std::string created_at,
		     const MarkerTypes &types);
	Result update_type(uint32_t id, int type, const MarkerTypes &types);
	Result update_data(uint32_t id, const std::string &label, const std::string &color, const std::string &comment);
	Result remove(uint32_t id);
	Result clear();
	Result undo();
	Result redo();
	bool can_undo() const { return history_.undo_command() != nullptr; }
	bool can_redo() const { return history_.redo_command() != nullptr; }
	// Call after replacing or discarding the document, including on a split.
	void reset_history() { history_.clear(); }

private:
	RecordingSession &document_;
	MarkerEditHistory history_;
	size_t find_row(uint32_t id) const;
	Result update(size_t row, MemoMarker marker);
	Result record(MarkerEditHistory::Change change);
	Result replay(bool forward);
};
