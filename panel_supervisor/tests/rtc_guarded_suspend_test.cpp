#include "panel_supervisor/activity_gate_suspend.hpp"
#include "panel_supervisor/error_code.hpp"
#include "panel_supervisor/rtc_guarded_suspend.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace house_panel::supervisor {
namespace {

#define TEST_REQUIRE(condition) \
	do { if (!(condition)) { std::cerr << __func__ << ": requirement failed: " #condition << '\n'; return false; } } while (false)

constexpr const char *kWakealarm = "/sys/class/rtc/rtc0/wakealarm";
constexpr const char *kEpoch = "/sys/class/rtc/rtc0/since_epoch";
constexpr const char *kRtcProc = "/proc/driver/rtc";
constexpr const char *kWakeIrq = "/sys/power/pm_wakeup_irq";
constexpr const char *kWakeupCount = "/sys/power/wakeup_count";
constexpr const char *kRtcDeviceWake = "/sys/class/rtc/rtc0/device/power/wakeup";
constexpr const char *kInterrupts = "/proc/interrupts";

enum class Source { pir, rtc, other };

struct World {
	std::uint64_t epoch = 1000;
	std::uint64_t pir_count = 10;
	std::uint64_t rtc_count = 0;
	std::uint64_t pir_irq = 42;
	std::uint64_t rtc_irq = 25;
	Source source = Source::pir;
	std::string wakealarm;
	std::string wake_irq;
	std::string alarm_irq = "no";
	std::string alarm_pending = "no";
	bool invalid_arm_readback = false;
	bool alarm_changed_on_request = false;
	bool fail_wakeup_count_write = false;
	bool fail_wake_irq_read = false;
	std::string rtc_wake = "enabled";
	std::function<void()> on_arm = [] {};
	std::vector<std::pair<std::string, std::string>> writes;

	std::vector<std::string> alarm_writes() const
	{
		std::vector<std::string> values;
		for (const auto &[path, value] : writes) {
			if (path == kWakealarm) values.push_back(value);
		}
		return values;
	}

	std::string interrupts() const
	{
		return " " + std::to_string(pir_irq) + ": " + std::to_string(pir_count) +
		       " 0 0 gpio-mxc 1 Edge pir-test\n " + std::to_string(rtc_irq) + ": " +
		       std::to_string(rtc_count) + " 0 0 GICv3 51 Level rtc alarm\n";
	}

	RtcGuardedSuspendPorts ports()
	{
		RtcGuardedSuspendPorts result;
		result.read_text = [this](const std::string &path) -> Result<std::string> {
			if (path == kWakealarm) return Result<std::string>::success(wakealarm);
			if (path == kEpoch) return Result<std::string>::success(std::to_string(epoch) + "\n");
			if (path == kInterrupts) return Result<std::string>::success(interrupts());
			if (path == kWakeIrq) {
				if (fail_wake_irq_read) {
					return Result<std::string>::failure(SupervisorError(
						ErrorCode::RtcAlarmRefused, "synthetic wake IRQ read failure", {}));
				}
				return Result<std::string>::success(wake_irq);
			}
			if (path == kWakeupCount) return Result<std::string>::success("0\n");
			if (path == kRtcDeviceWake) return Result<std::string>::success(rtc_wake + "\n");
			if (path == kRtcProc) {
				return Result<std::string>::success("alarm_IRQ : " + alarm_irq + "\nalrm_pending : " + alarm_pending + "\n");
			}
			return Result<std::string>::failure(SupervisorError(
				ErrorCode::RtcAlarmRefused, "unexpected read", {{"path", path}}));
		};
		result.write_text = [this](const std::string &path, const std::string &value) -> Result<void> {
			writes.emplace_back(path, value);
			if (path == kWakeupCount) {
				if (fail_wakeup_count_write) {
					return Result<void>::failure(SupervisorError(
						ErrorCode::RtcAlarmRefused, "synthetic wakeup_count refusal", {}));
				}
				return Result<void>::success();
			}
			if (path != kWakealarm) {
				return Result<void>::failure(SupervisorError(
					ErrorCode::RtcAlarmRefused, "unexpected write", {{"path", path}}));
			}
			if (value == "0") {
				wakealarm.clear();
				alarm_irq = "no";
				return Result<void>::success();
			}
			if (invalid_arm_readback) {
				wakealarm = "invalid";
				on_arm();
				return Result<void>::success();
			}
			on_arm();
			const auto seconds = std::stoull(value.substr(1));
			wakealarm = std::to_string(epoch + seconds) + "\n";
			alarm_irq = "yes";
			return Result<void>::success();
		};
		return result;
	}
};

class FakePresence final : public PresenceSource {
public:
	Result<bool> presence_detected() override { return Result<bool>::success(value); }
	bool value = false;
};

class FakeSuspend final : public Suspend {
public:
	explicit FakeSuspend(World &world) : world_(world) {}

	Result<void> request_suspend() override
	{
		++calls;
		switch (world_.source) {
		case Source::pir:
			++world_.pir_count;
			world_.wake_irq = std::to_string(world_.pir_irq);
			break;
		case Source::rtc:
			++world_.rtc_count;
			world_.wake_irq = std::to_string(world_.rtc_irq);
			break;
		case Source::other:
			world_.wake_irq = "99";
			break;
		}
		if (world_.alarm_changed_on_request) world_.wakealarm = "999999";
		return Result<void>::success();
	}

	int calls = 0;

private:
	World &world_;
};

RtcGuardedSuspendConfig config()
{
	return RtcGuardedSuspendConfig{kWakealarm, kEpoch, kRtcProc, kRtcDeviceWake,
	                               kWakeIrq, kWakeupCount, kInterrupts, "pir-test", "rtc alarm", 120};
}

bool existing_alarm_is_preserved_and_suspend_is_refused()
{
	World world;
	world.wakealarm = "1234";
	FakeSuspend inner(world);
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	auto guard = RtcGuardedSuspend::create(inner, config(), logger, world.ports());
	TEST_REQUIRE(guard.has_value());
	auto result = guard.value()->request_suspend();
	TEST_REQUIRE(!result);
	TEST_REQUIRE(result.error().code() == ErrorCode::RtcAlarmRefused);
	TEST_REQUIRE(inner.calls == 0);
	TEST_REQUIRE(world.writes.empty());
	TEST_REQUIRE(world.wakealarm == "1234");
	return true;
}

bool verified_pir_wake_cleans_only_the_owned_alarm()
{
	World world;
	FakeSuspend inner(world);
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	auto guard = RtcGuardedSuspend::create(inner, config(), logger, world.ports());
	TEST_REQUIRE(guard.has_value());
	TEST_REQUIRE(guard.value()->request_suspend().has_value());
	TEST_REQUIRE(inner.calls == 1);
	const auto alarm_writes = world.alarm_writes();
	TEST_REQUIRE(alarm_writes.size() == 2);
	TEST_REQUIRE(alarm_writes[0] == "+120");
	TEST_REQUIRE(alarm_writes[1] == "0");
	TEST_REQUIRE(world.wakealarm.empty());
	TEST_REQUIRE(world.alarm_irq == "no");
	TEST_REQUIRE(output.str().find("rtc_guard_wake_observed") != std::string::npos);
	return true;
}

bool invalid_arm_readback_prevents_the_inner_suspend()
{
	World world;
	world.invalid_arm_readback = true;
	FakeSuspend inner(world);
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	auto guard = RtcGuardedSuspend::create(inner, config(), logger, world.ports());
	TEST_REQUIRE(guard.has_value());
	auto result = guard.value()->request_suspend();
	TEST_REQUIRE(!result);
	TEST_REQUIRE(result.error().code() == ErrorCode::RtcAlarmVerificationFailed);
	TEST_REQUIRE(inner.calls == 0);
	TEST_REQUIRE(world.alarm_writes() == std::vector<std::string>{"+120"});
	return true;
}

bool rtc_recovery_inhibits_resleep_until_new_motion()
{
	World world;
	world.source = Source::rtc;
	FakeSuspend inner(world);
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	auto guard = RtcGuardedSuspend::create(inner, config(), logger, world.ports());
	TEST_REQUIRE(guard.has_value());
	auto first = guard.value()->request_suspend();
	TEST_REQUIRE(!first);
	TEST_REQUIRE(first.error().code() == ErrorCode::WakeRecoveryOccurred);
	TEST_REQUIRE(inner.calls == 1);
	const auto writes_after_first = world.writes.size();
	auto held = guard.value()->request_suspend();
	TEST_REQUIRE(!held);
	TEST_REQUIRE(held.error().code() == ErrorCode::WakeRecoveryOccurred);
	TEST_REQUIRE(inner.calls == 1);
	TEST_REQUIRE(world.writes.size() == writes_after_first);
	++world.pir_count;
	world.source = Source::pir;
	TEST_REQUIRE(guard.value()->request_suspend().has_value());
	TEST_REQUIRE(inner.calls == 2);
	return true;
}

bool changed_alarm_expiry_is_preserved_without_a_clear_or_retry()
{
	World world;
	world.alarm_changed_on_request = true;
	FakeSuspend inner(world);
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	auto guard = RtcGuardedSuspend::create(inner, config(), logger, world.ports());
	TEST_REQUIRE(guard.has_value());
	auto result = guard.value()->request_suspend();
	TEST_REQUIRE(!result);
	TEST_REQUIRE(result.error().code() == ErrorCode::RtcAlarmVerificationFailed);
	TEST_REQUIRE(inner.calls == 1);
	TEST_REQUIRE(world.alarm_writes() == std::vector<std::string>{"+120"});
	TEST_REQUIRE(world.wakealarm == "999999");
	return true;
}

bool wakeup_count_refusal_prevents_the_inner_suspend()
{
	World world;
	world.fail_wakeup_count_write = true;
	FakeSuspend inner(world);
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	auto guard = RtcGuardedSuspend::create(inner, config(), logger, world.ports());
	TEST_REQUIRE(guard.has_value());
	auto result = guard.value()->request_suspend();
	TEST_REQUIRE(!result);
	TEST_REQUIRE(inner.calls == 0);
	TEST_REQUIRE(world.alarm_writes() == std::vector<std::string>({"+120", "0"}));
	return true;
}

bool disabled_rtc_wake_and_post_resume_read_failure_inhibit_retry()
{
	World world;
	world.rtc_wake = "disabled";
	FakeSuspend inner(world);
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	auto guard = RtcGuardedSuspend::create(inner, config(), logger, world.ports());
	TEST_REQUIRE(guard.has_value());
	auto disabled = guard.value()->request_suspend();
	TEST_REQUIRE(!disabled);
	TEST_REQUIRE(inner.calls == 0);
	world.rtc_wake = "enabled";
	world.fail_wake_irq_read = true;
	auto failed = guard.value()->request_suspend();
	TEST_REQUIRE(!failed);
	TEST_REQUIRE(inner.calls == 1);
	const auto writes = world.writes.size();
	auto held = guard.value()->request_suspend();
	TEST_REQUIRE(!held);
	TEST_REQUIRE(inner.calls == 1);
	TEST_REQUIRE(world.writes.size() == writes);
	return true;
}

bool activity_injected_after_rtc_arm_vetoes_without_power_write()
{
	World world;
	FakePresence sensor;
	std::optional<ActivityPresenceSource::Clock::time_point> touch;
	ActivityPresenceSource::Clock::time_point now;
	int touch_polls = 0;
	ActivityPresenceSource activity(sensor, [&] { return touch; }, std::chrono::seconds(300), "", {},
	                                [&] { return now; }, [&] {
		                                ++touch_polls;
		                                return Result<void>::success();
	                                });
	FakeSuspend inner(world);
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	auto guard = RtcGuardedSuspend::create(inner, config(), logger, world.ports(), &activity);
	TEST_REQUIRE(guard.has_value());
	ActivityGateSuspend gate(activity, *guard.value(), logger, guard.value().get());
	world.on_arm = [&] { touch = now; };
	now = ActivityPresenceSource::Clock::time_point(std::chrono::seconds(301));
	auto result = gate.request_suspend();
	TEST_REQUIRE(!result);
	TEST_REQUIRE(result.error().code() == ErrorCode::SuspendRequestFailed);
	TEST_REQUIRE(inner.calls == 0);
	TEST_REQUIRE(world.alarm_writes() == std::vector<std::string>({"+120", "0"}));
	for (const auto &[path, value] : world.writes) {
		TEST_REQUIRE(path != kWakeupCount);
	}
	TEST_REQUIRE(touch_polls >= 1);
	auto present = activity.presence_detected();
	TEST_REQUIRE(present.has_value() && present.value());
	return true;
}

bool invalid_configuration_is_rejected_before_any_io()
{
	World world;
	FakeSuspend inner(world);
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	auto invalid = config();
	invalid.fallback_seconds = 10;
	auto guard = RtcGuardedSuspend::create(inner, invalid, logger, world.ports());
	TEST_REQUIRE(!guard);
	TEST_REQUIRE(guard.error().code() == ErrorCode::SuspendConfigurationInvalid);
	TEST_REQUIRE(inner.calls == 0);
	TEST_REQUIRE(world.writes.empty());
	return true;
}

using TestFunction = bool (*)();

} // namespace
} // namespace house_panel::supervisor

int main()
{
	using namespace house_panel::supervisor;
	const std::array<std::pair<std::string_view, TestFunction>, 9> tests{{
		{"existing alarm", existing_alarm_is_preserved_and_suspend_is_refused},
		{"PIR wake and cleanup", verified_pir_wake_cleans_only_the_owned_alarm},
		{"invalid arm readback", invalid_arm_readback_prevents_the_inner_suspend},
		{"RTC recovery hold", rtc_recovery_inhibits_resleep_until_new_motion},
		{"changed alarm expiry", changed_alarm_expiry_is_preserved_without_a_clear_or_retry},
		{"wakeup_count refusal", wakeup_count_refusal_prevents_the_inner_suspend},
		{"RTC wake and resume failures", disabled_rtc_wake_and_post_resume_read_failure_inhibit_retry},
		{"activity after RTC arm", activity_injected_after_rtc_arm_vetoes_without_power_write},
		{"invalid configuration", invalid_configuration_is_rejected_before_any_io},
	}};
	for (const auto &[name, test] : tests) {
		if (!test()) {
			std::cerr << "FAILED: " << name << '\n';
			return 1;
		}
	}
	std::cout << "rtc_guarded_suspend_test: " << tests.size() << " passed\n";
	return 0;
}
