#pragma once

#include "panel_supervisor/activity_presence_source.hpp"
#include "panel_supervisor/suspend.hpp"

#include "bhp/structured_logger.h"

namespace house_panel::supervisor {

// @canonical activity_gate_suspend -- final userspace activity veto before the guarded power write.
class ActivityGateSuspend final : public Suspend {
public:
	ActivityGateSuspend(ActivityPresenceSource &activity, Suspend &inner,
	                    bhp::StructuredLogger &logger)
	    : activity_(activity), inner_(inner), logger_(logger)
	{
	}

	[[nodiscard]] Result<void> request_suspend() override
	{
		auto inactive = activity_.inactivity_expired();
		if (!inactive) return Result<void>::failure(inactive.error());
		if (!inactive.value()) {
			logger_.log(bhp::StructuredLogLevel::info, "activity_before_suspend",
			            "panel-supervisord-activity", {{"suspend", "vetoed"}});
			return Result<void>::success();
		}
		return inner_.request_suspend();
	}

private:
	ActivityPresenceSource &activity_;
	Suspend &inner_;
	bhp::StructuredLogger &logger_;
};

} // namespace house_panel::supervisor
