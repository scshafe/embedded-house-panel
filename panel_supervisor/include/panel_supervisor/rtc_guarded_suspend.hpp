#pragma once

#include "panel_supervisor/activity_presence_source.hpp"
#include "panel_supervisor/suspend.hpp"

#include "bhp/structured_logger.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace house_panel::supervisor {

// @canonical rtc_guarded_suspend -- RTC-protected, wake-attributing suspend decorator.
struct RtcGuardedSuspendConfig {
	std::string rtc_wakealarm_path;
	std::string rtc_since_epoch_path;
	std::string rtc_proc_path;
	std::string rtc_device_wake_path;
	std::string wake_irq_path;
	std::string wakeup_count_path;
	std::string interrupts_path;
	std::string pir_irq_label;
	std::string rtc_irq_label;
	std::uint32_t fallback_seconds = 0;
};

struct RtcGuardedSuspendPorts {
	std::function<Result<std::string>(const std::string &path)> read_text;
	std::function<Result<void>(const std::string &path, const std::string &value)> write_text;
};

class RtcGuardedSuspend final : public Suspend {
public:
	[[nodiscard]] static Result<std::unique_ptr<RtcGuardedSuspend>>
	create(Suspend &inner, RtcGuardedSuspendConfig config, bhp::StructuredLogger &logger,
	       RtcGuardedSuspendPorts ports = {}, ActivityPresenceSource *final_activity = nullptr);

	/** Performs IRQ, RTC wake, alarm and epoch reads only. */
	[[nodiscard]] Result<void> check_readiness();
	/** Captures, but does not write, the current kernel wakeup_count value. */
	[[nodiscard]] Result<std::string> capture_wakeup_count();
	void set_wakeup_count_snapshot(std::string snapshot) { prepared_wakeup_count_ = std::move(snapshot); }
	void set_final_activity(ActivityPresenceSource *activity) { final_activity_ = activity; }
	[[nodiscard]] Result<void> request_suspend() override;

private:
	RtcGuardedSuspend(Suspend &inner, RtcGuardedSuspendConfig config,
	                  bhp::StructuredLogger &logger, RtcGuardedSuspendPorts ports,
	                  ActivityPresenceSource *final_activity);

	Result<void> clear_owned_alarm() noexcept;
	Result<void> refuse_recovery_hold();

	Suspend &inner_;
	RtcGuardedSuspendConfig config_;
	bhp::StructuredLogger &logger_;
	RtcGuardedSuspendPorts ports_;
	ActivityPresenceSource *final_activity_ = nullptr;
	std::optional<std::string> prepared_wakeup_count_;
	bool alarm_armed_ = false;
	std::optional<std::uint64_t> owned_expiry_;
	bool recovery_hold_ = false;
	std::uint64_t recovery_pir_irq_count_ = 0;
};

} // namespace house_panel::supervisor
