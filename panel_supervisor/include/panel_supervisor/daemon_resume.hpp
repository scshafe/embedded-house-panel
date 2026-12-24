#pragma once

#include "panel_supervisor/daemon_startup_safety.hpp"
#include "panel_supervisor/panel_supervisor.hpp"

namespace house_panel::supervisor {

// The successful suspend already blanked the panel and completed RTC cleanup.
// Retry only the resume acquisition, not the preceding suspend or a new start.
template <typename Wait>
[[nodiscard]] Result<void> resume_when_clock_ready(PanelSupervisor &supervisor,
						  const std::string &trace_id, Wait wait)
{
	for (;;) {
		auto resumed = supervisor.resume(trace_id);
		if (resumed) return Result<void>::success();
		if (!is_retryable_clock_readiness_failure(resumed.error())) {
			return Result<void>::failure(resumed.error());
		}
		auto stopped = wait(resumed.error());
		if (!stopped) return Result<void>::failure(stopped.error());
		if (stopped.value()) return Result<void>::success(); // Proceed directly to shutdown.
	}
}

} // namespace house_panel::supervisor
