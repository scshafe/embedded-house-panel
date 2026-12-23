#pragma once

#include "panel_supervisor/error_code.hpp"
#include "panel_supervisor/presence_source.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <utility>

namespace house_panel::supervisor {

// @canonical maintenance_held_presence -- root-controlled runtime hold; never an OS power setting.
class FileHeldPresenceSource final : public PresenceSource {
public:
	FileHeldPresenceSource(PresenceSource &inner, std::string hold_path,
	                       std::function<void(bool)> on_change = {})
	    : inner_(inner), hold_path_(std::move(hold_path)), on_change_(std::move(on_change))
	{
	}

	[[nodiscard]] Result<bool> presence_detected() override
	{
		std::error_code error;
		const bool exists = std::filesystem::exists(hold_path_, error);
		if (error) {
			return Result<bool>::failure(SupervisorError(
				ErrorCode::PresenceReadFailed, "Failed to inspect the maintenance presence hold",
				{{"operation", "file_held_presence.status"}}));
		}
		const bool held = exists && std::filesystem::is_regular_file(hold_path_, error);
		if (error) {
			return Result<bool>::failure(SupervisorError(
				ErrorCode::PresenceReadFailed, "Failed to classify the maintenance presence hold",
				{{"operation", "file_held_presence.regular_file"}}));
		}
		if (held != previous_hold_) {
			if (on_change_) on_change_(held);
			previous_hold_ = held;
		}
		if (held) return Result<bool>::success(true);
		return inner_.presence_detected();
	}

private:
	PresenceSource &inner_;
	std::string hold_path_;
	std::function<void(bool)> on_change_;
	bool previous_hold_ = false;
};

} // namespace house_panel::supervisor
