#pragma once

#include "panel_supervisor/error_code.hpp"
#include "panel_supervisor/presence_source.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace house_panel::supervisor {

// @canonical activity_deadline_presence -- one monotonic deadline shared by motion and touch.
class ActivityPresenceSource final : public PresenceSource {
public:
	using Clock = std::chrono::steady_clock;

	ActivityPresenceSource(PresenceSource &inner,
	                       std::function<std::optional<Clock::time_point>()> last_touch,
	                       std::chrono::seconds inactivity,
	                       std::string maintenance_path = {},
	                       std::function<void(bool)> on_maintenance_change = {},
	                       std::function<Clock::time_point()> now = [] { return Clock::now(); },
	                       std::function<Result<void>()> poll_touch = {})
	    : inner_(inner), last_touch_(std::move(last_touch)), inactivity_(inactivity),
	      maintenance_path_(std::move(maintenance_path)),
	      on_maintenance_change_(std::move(on_maintenance_change)), now_(std::move(now)),
	      poll_touch_(std::move(poll_touch)), last_activity_(now_())
	{
	}

	[[nodiscard]] Result<bool> presence_detected() override
	{
		// Maintenance never masks a sensor error or leaves its event queue undrained.
		auto sensor = inner_.presence_detected();
		if (!sensor) return sensor;
		const auto now = now_();
		if (const auto touch = last_touch_(); touch && *touch > last_activity_) last_activity_ = *touch;
		if (sensor.value()) last_activity_ = now;
		auto maintenance = maintenance_active();
		if (!maintenance) return Result<bool>::failure(maintenance.error());
		if (maintenance.value()) return Result<bool>::success(true);
		return Result<bool>::success(now - last_activity_ < inactivity_);
	}

	[[nodiscard]] Result<bool> inactivity_expired()
	{
		if (poll_touch_) {
			auto touched = poll_touch_();
			if (!touched) return Result<bool>::failure(touched.error());
		}
		auto present = presence_detected();
		if (!present) return Result<bool>::failure(present.error());
		return Result<bool>::success(!present.value());
	}

	[[nodiscard]] Clock::time_point last_activity() const noexcept { return last_activity_; }

private:
	[[nodiscard]] Result<bool> maintenance_active()
	{
		if (maintenance_path_.empty()) return Result<bool>::success(false);
		std::error_code error;
		const bool exists = std::filesystem::exists(maintenance_path_, error);
		if (error) {
			return Result<bool>::failure(SupervisorError(
				ErrorCode::PresenceReadFailed, "Failed to inspect the maintenance activity hold",
				{{"operation", "activity_presence.maintenance"}}));
		}
		const bool active = exists && std::filesystem::is_regular_file(maintenance_path_, error);
		if (error) {
			return Result<bool>::failure(SupervisorError(
				ErrorCode::PresenceReadFailed, "Failed to classify the maintenance activity hold",
				{{"operation", "activity_presence.maintenance_regular"}}));
		}
		if (active != previous_maintenance_) {
			if (on_maintenance_change_) on_maintenance_change_(active);
			previous_maintenance_ = active;
		}
		return Result<bool>::success(active);
	}

	PresenceSource &inner_;
	std::function<std::optional<Clock::time_point>()> last_touch_;
	std::chrono::seconds inactivity_;
	std::string maintenance_path_;
	std::function<void(bool)> on_maintenance_change_;
	std::function<Clock::time_point()> now_;
	std::function<Result<void>()> poll_touch_;
	Clock::time_point last_activity_;
	bool previous_maintenance_ = false;
};

} // namespace house_panel::supervisor
