#pragma once

#include "panel_supervisor/result.hpp"

namespace house_panel::supervisor::detail {

struct ClockReadinessFlags {
	bool time_error{};
	bool unsynchronized{};
	bool clock_error{};
};

// @canonical system_clock_readiness -- converts kernel synchronization evidence to trust.
[[nodiscard]] Result<void> validate_system_clock_synchronization_observation(
	bool query_succeeded, ClockReadinessFlags flags, int query_error_number);

} // namespace house_panel::supervisor::detail
