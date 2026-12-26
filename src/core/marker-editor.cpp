#include "marker-editor.hpp"
#include <algorithm>
#include <utility>

namespace {
bool valid_type(int type)
{
	return type >= 0 && static_cast<size_t>(type) < std::tuple_size_v<MarkerTypes>;
}
} // namespace

MarkerEditor::Result MarkerEditor::record(MarkerEditHistory::Change change)
{
	const auto operation = !change.before ? Operation::Insert
					      : (change.after ? Operation::Update : Operation::Remove);
	const Change delta{operation, change.row, change.after ? change.after->id : change.before->id};
	MarkerEditHistory::Command command;
	command.push_back(std::move(change));
	const bool retained = history_.record(std::move(command));
	return {retained ? Status::Applied : Status::HistoryLimit, {delta}};
}

MarkerEditor::Result MarkerEditor::stamp(uint64_t frame, int type, const std::string &comment, bool paused,
					 std::string created_at, const MarkerTypes &types)
{
	if (!valid_type(type))
		type = 0;
	const auto &slot = types[type];
	const auto row = document_.get_markers().size();
	auto marker = document_.add_marker_at_frame(frame, type, slot.label, slot.color, comment, paused,
						    std::move(created_at));
	if (!marker.id)
		return {Status::IdExhausted, {}};
	return record({row, std::nullopt, std::move(marker)});
}

size_t MarkerEditor::find_row(uint32_t id) const
{
	const auto &markers = document_.get_markers();
	const auto it =
		std::find_if(markers.begin(), markers.end(), [id](const auto &marker) { return marker.id == id; });
	return static_cast<size_t>(it - markers.begin());
}

MarkerEditor::Result MarkerEditor::update_type(uint32_t id, int type, const MarkerTypes &types)
{
	const auto row = find_row(id);
	if (row == document_.get_markers().size())
		return {};
	if (!valid_type(type))
		type = 0;
	auto marker = document_.get_markers()[row];
	if (valid_type(marker.type_index) && marker.label == types[marker.type_index].label)
		marker.label = types[type].label;
	marker.type_index = type;
	marker.color = types[type].color;
	return update(row, std::move(marker));
}

MarkerEditor::Result MarkerEditor::update_data(uint32_t id, const std::string &label, const std::string &color,
					       const std::string &comment)
{
	const auto row = find_row(id);
	if (row == document_.get_markers().size())
		return {};
	auto marker = document_.get_markers()[row];
	marker.label = label;
	marker.comment = comment;
	if (!color.empty())
		marker.color = color;
	return update(row, std::move(marker));
}

MarkerEditor::Result MarkerEditor::update(size_t row, MemoMarker marker)
{
	auto before = document_.get_markers()[row];
	if (!document_.update_marker(marker.id, marker.label, marker.color, marker.comment, marker.type_index))
		return {};
	return record({row, std::move(before), std::move(marker)});
}

MarkerEditor::Result MarkerEditor::remove(uint32_t id)
{
	const auto row = find_row(id);
	if (row == document_.get_markers().size())
		return {};
	auto before = document_.get_markers()[row];
	document_.delete_marker(id);
	return record({row, std::move(before), std::nullopt});
}

MarkerEditor::Result MarkerEditor::clear()
{
	const auto &markers = document_.get_markers();
	if (markers.empty())
		return {};
	MarkerEditHistory::Command command;
	command.reserve(markers.size());
	for (size_t row = 0; row < markers.size(); ++row)
		command.push_back({row, markers[row], std::nullopt});
	document_.clear_markers();
	const bool retained = history_.record(std::move(command));
	return {retained ? Status::Applied : Status::HistoryLimit, {{Operation::Clear}}};
}

MarkerEditor::Result MarkerEditor::undo()
{
	return replay(false);
}

MarkerEditor::Result MarkerEditor::redo()
{
	return replay(true);
}

MarkerEditor::Result MarkerEditor::replay(bool forward)
{
	const auto *command = forward ? history_.redo_command() : history_.undo_command();
	if (!command)
		return {};

	// Apply on a copy so a conflict leaves both the document and cursor intact.
	auto next = document_;
	Result result{Status::Applied, {}};
	result.changes.reserve(command->size());
	for (const auto &change : *command) {
		const auto &from = forward ? change.before : change.after;
		const auto &to = forward ? change.after : change.before;
		if (from && to) {
			if (change.row >= next.get_markers().size() || next.get_markers()[change.row].id != to->id ||
			    !next.update_marker(to->id, to->label, to->color, to->comment, to->type_index))
				return {Status::HistoryConflict, {}};
			result.changes.push_back({Operation::Update, change.row, to->id});
		} else if (to) {
			if (!next.insert_marker(change.row, *to))
				return {Status::HistoryConflict, {}};
			result.changes.push_back({Operation::Insert, change.row, to->id});
		} else {
			if (!next.delete_marker(from->id))
				return {Status::HistoryConflict, {}};
			result.changes.push_back({Operation::Remove, change.row, from->id});
		}
	}
	document_ = std::move(next);
	if (forward)
		history_.did_redo();
	else
		history_.did_undo();
	return result;
}
