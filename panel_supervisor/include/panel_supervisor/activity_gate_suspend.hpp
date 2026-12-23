#pragma once

#include "panel_supervisor/activity_presence_source.hpp"
#include "panel_supervisor/rtc_guarded_suspend.hpp"
#include "panel_supervisor/suspend.hpp"

#include "bhp/structured_logger.h"

namespace house_panel::supervisor {

// @canonical activity_gate_suspend -- final userspace activity veto before the guarded power write.
class ActivityGateSuspend final : public Suspend {
public:
	ActivityGateSuspend(ActivityPresenceSource &activity, Suspend &inner,
	                    bhp::StructuredLogger &logger, RtcGuardedSuspend *rtc_guard = nullptr)
	    : activity_(activity), inner_(inner), logger_(logger), rtc_guard_(rtc_guard)
	{
	}

	[[nodiscard]] Result<void> request_suspend() override
	{
		if (rtc_guard_ != nullptr) {
			auto snapshot = rtc_guard_->capture_wakeup_count();
			if (!snapshot) return Result<void>::failure(snapshot.error());
			rtc_guard_->set_wakeup_count_snapshot(snapshot.value());
		}
		auto inactive = activity_.inactivity_expired();
		if (!inactive) return Result<void>::failure(inactive.error());
		if (!inactive.value()) {
			logger_.log(bhp::StructuredLogLevel::info, "activity_before_suspend",
			            "panel-supervisord-activity", {{"suspend", "vetoed"}});
			return Result<void>::failure(SupervisorError(
				ErrorCode::SuspendRequestFailed,
				"Activity arrived before the RTC or power write; no suspend was requested",
				{{"operation", "activity_gate.veto"}}, true));
		}
		return inner_.request_suspend();
	}

private:
	ActivityPresenceSource &activity_;
	Suspend &inner_;
	bhp::StructuredLogger &logger_;
	RtcGuardedSuspend *rtc_guard_ = nullptr;
};

} // namespace house_panel::supervisor
