#include "panel_supervisor/error_code.hpp"
#include "panel_supervisor/rtc_guarded_suspend.hpp"

#include <array>
#include <cstdint>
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
	std::vector<std::pair<std::string, std::string>> writes;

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
			if (path == kWakeIrq) return Result<std::string>::success(wake_irq);
			if (path == kRtcProc) {
				return Result<std::string>::success("alarm_IRQ : " + alarm_irq + "\nalrm_pending : " + alarm_pending + "\n");
			}
			return Result<std::string>::failure(SupervisorError(
				ErrorCode::RtcAlarmRefused, "unexpected read", {{"path", path}}));
		};
		result.write_text = [this](const std::string &path, const std::string &value) -> Result<void> {
			writes.emplace_back(path, value);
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
				return Result<void>::success();
			}
			const auto seconds = std::stoull(value.substr(1));
			wakealarm = std::to_string(epoch + seconds) + "\n";
			alarm_irq = "yes";
			return Result<void>::success();
		};
		return result;
	}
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
		return Result<void>::success();
	}

	int calls = 0;

private:
	World &world_;
};

RtcGuardedSuspendConfig config()
{
	return RtcGuardedSuspendConfig{kWakealarm, kEpoch, kRtcProc, kWakeIrq, kInterrupts,
	                               "pir-test", "rtc alarm", 120};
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
	TEST_REQUIRE(world.writes.size() == 2);
	TEST_REQUIRE(world.writes[0] == std::make_pair(std::string(kWakealarm), std::string("+120")));
	TEST_REQUIRE(world.writes[1] == std::make_pair(std::string(kWakealarm), std::string("0")));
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
	TEST_REQUIRE(world.writes.size() == 2);
	TEST_REQUIRE(world.writes.back().second == "0");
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
	const std::array<std::pair<std::string_view, TestFunction>, 5> tests{{
		{"existing alarm", existing_alarm_is_preserved_and_suspend_is_refused},
		{"PIR wake and cleanup", verified_pir_wake_cleans_only_the_owned_alarm},
		{"invalid arm readback", invalid_arm_readback_prevents_the_inner_suspend},
		{"RTC recovery hold", rtc_recovery_inhibits_resleep_until_new_motion},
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
