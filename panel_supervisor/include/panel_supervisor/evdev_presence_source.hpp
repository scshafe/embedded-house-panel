#pragma once

#include "panel_supervisor/presence_source.hpp"

#include <memory>
#include <string>

namespace house_panel::supervisor {

struct EvdevPresenceEventQueue;

// @canonical evdev_presence_source -- Linux EV_SW/SW_FRONT_PROXIMITY current-state adapter.
class EvdevPresenceSource final : public PresenceSource {
public:
	/**
	 * Validates and constructs an evdev presence adapter for an explicit path.
	 *
	 * `input_device_path` must be absolute and contain no placeholder marker.
	 * Invalid input returns PANEL_SUPERVISOR.EVDEV_CONFIGURATION_INVALID.
	 */
	[[nodiscard]] static Result<EvdevPresenceSource>
	create(std::string input_device_path, bool require_wake_enabled = false,
	       bool queue_motion_events = false);

	/**
	 * Constructs exact-name discovery against Linux `/dev/input/event*` nodes.
	 *
	 * Each read requires exactly one device whose `EVIOCGNAME` value exactly
	 * matches and which exposes EV_SW/SW_FRONT_PROXIMITY. Zero or multiple matches
	 * are typed failures; discovery never selects the first candidate.
	 */
	[[nodiscard]] static Result<EvdevPresenceSource>
	create_from_exact_device_name(std::string exact_device_name, bool require_wake_enabled = false,
	                              bool queue_motion_events = false);

	/**
	 * Opens the configured device and queries EV_SW capability and state via ioctl.
	 *
	 * Missing SW_FRONT_PROXIMITY capability, open/ioctl/close failure, or a
	 * non-Linux build returns a specific typed error. Absence is returned only
	 * after a successful state query.
	 */
	[[nodiscard]] Result<bool> presence_detected() override;

	[[nodiscard]] const std::string &input_device_path() const noexcept;
	[[nodiscard]] const std::string &exact_device_name() const noexcept;

private:
	EvdevPresenceSource(std::string input_device_path, std::string exact_device_name,
	                    bool require_wake_enabled, bool queue_motion_events);

	[[nodiscard]] Result<void> ensure_event_queue();
	[[nodiscard]] Result<void> verify_wake_capability();
	[[nodiscard]] Result<bool> drain_motion_events();

	std::string input_device_path_;
	std::string exact_device_name_;
	bool require_wake_enabled_ = false;
	bool queue_motion_events_ = false;
	std::shared_ptr<EvdevPresenceEventQueue> event_queue_;
};

} // namespace house_panel::supervisor
