#include "panel_supervisor/error_code.hpp"
#include "panel_supervisor/evdev_presence_source.hpp"
#include "panel_supervisor/rtc_guarded_suspend.hpp"

#include <iostream>
#include <string>

namespace house_panel::supervisor {
namespace {

class NoPowerSuspend final : public Suspend {
public:
	Result<void> request_suspend() override
	{
		return Result<void>::failure(SupervisorError(
			ErrorCode::SuspendRequestFailed, "Read-only probe must never reach the power write", {}, false));
	}
};

int fail(const std::string &stage, const SupervisorError &error)
{
	std::cerr << "{\"result\":\"read_only_probe_failed\",\"stage\":\"" << stage
	          << "\",\"code\":\"" << to_string(error.code()) << "\"}\n";
	return 1;
}

} // namespace
} // namespace house_panel::supervisor

int main()
{
	using namespace house_panel::supervisor;
	NoPowerSuspend no_power;
	std::cerr.setf(std::ios::unitbuf);
	bhp::StructuredLogger logger("rtc_motion_readiness_probe", std::cerr);
	auto presence_result = EvdevPresenceSource::create_from_exact_device_name(
		"bhp-frdm-pir-gpio-keys", true, true);
	if (!presence_result) return fail("presence_create", presence_result.error());
	auto presence = std::move(presence_result).value();
	auto state = presence.presence_detected();
	if (!state) return fail("presence_read", state.error());
	const RtcGuardedSuspendConfig config{
		"/sys/class/rtc/rtc0/wakealarm", "/sys/class/rtc/rtc0/since_epoch",
		"/proc/driver/rtc", "/sys/class/rtc/rtc0/device/power/wakeup",
		"/sys/power/pm_wakeup_irq", "/sys/power/wakeup_count", "/proc/interrupts",
		"bhp-frdm-pir-presence-switch", "rtc alarm", 3600};
	auto guard = RtcGuardedSuspend::create(no_power, config, logger);
	if (!guard) return fail("guard_create", guard.error());
	auto readiness = guard.value()->check_readiness();
	if (!readiness) return fail("guard_readiness", readiness.error());
	auto snapshot = guard.value()->capture_wakeup_count();
	if (!snapshot) return fail("wakeup_count_snapshot", snapshot.error());
	std::cout << "{\"result\":\"read_only_motion_rtc_readiness_pass\"}\n";
	return 0;
}
