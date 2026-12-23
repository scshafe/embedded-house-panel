#include "fixtures/temporary_directory_fixture.hpp"

#include "panel_supervisor/activity_gate_suspend.hpp"
#include "panel_supervisor/error_code.hpp"
#include "panel_supervisor/panel_policy.hpp"

#include <array>
#include <chrono>
#include <iostream>
#include <optional>
#include <sstream>
#include <string_view>
#include <utility>

namespace house_panel::supervisor {
namespace {

#define TEST_REQUIRE(condition) \
	do { if (!(condition)) { std::cerr << __func__ << ": requirement failed: " #condition << '\n'; return false; } } while (false)

class FakePresence final : public PresenceSource {
public:
	Result<bool> presence_detected() override
	{
		++calls;
		if (fail) return Result<bool>::failure(SupervisorError(ErrorCode::PresenceReadFailed, "synthetic", {}));
		return Result<bool>::success(value);
	}

	bool value = false;
	bool fail = false;
	int calls = 0;
};

class FakeSuspend final : public Suspend {
public:
	Result<void> request_suspend() override
	{
		++calls;
		return Result<void>::success();
	}
	int calls = 0;
};

struct PolicyRun {
	PanelPolicy policy;
	SupervisorConfig config = SupervisorConfig::create(
		std::chrono::milliseconds(0), BrightnessLevels{70, 20, 60, 10, 0},
		std::chrono::milliseconds(100)).value();
	PanelState state;

	Result<PolicyDecision> evaluate(bool presence, int seconds)
	{
		auto decision = policy.evaluate(state, PolicyObservation{
			presence, SolarState::Day, std::chrono::system_clock::time_point(std::chrono::seconds(seconds)),
			SupervisorEvent::Poll}, config);
		if (decision) {
			state.presence_state = decision.value().presence_state;
			state.solar_state = decision.value().solar_state;
			state.system_state = decision.value().target_system_state;
			state.last_presence_detected_at = decision.value().last_presence_detected_at;
			state.policy_revision = decision.value().policy_revision;
		}
		return decision;
	}
};

bool one_deadline_covers_startup_touch_and_motion()
{
	FakePresence sensor;
	std::optional<ActivityPresenceSource::Clock::time_point> touch;
	ActivityPresenceSource::Clock::time_point now;
	ActivityPresenceSource source(sensor, [&] { return touch; }, std::chrono::seconds(300), "", {},
	                              [&] { return now; });
	auto observe = [&](const int seconds) {
		now = ActivityPresenceSource::Clock::time_point(std::chrono::seconds(seconds));
		return source.presence_detected().value();
	};
	PolicyRun run;
	auto initial = run.evaluate(observe(0), 0);
	TEST_REQUIRE(initial.has_value());
	TEST_REQUIRE(initial.value().target_system_state == SystemState::Active);
	auto before = run.evaluate(observe(299), 299);
	TEST_REQUIRE(before.has_value());
	TEST_REQUIRE(before.value().target_system_state == SystemState::Active);
	auto deadline = run.evaluate(observe(300), 300);
	TEST_REQUIRE(deadline.has_value());
	TEST_REQUIRE(deadline.value().target_system_state == SystemState::Suspended);
	TEST_REQUIRE(deadline.value().request_suspend);

	touch = ActivityPresenceSource::Clock::time_point(std::chrono::seconds(299));
	auto late_touch = run.evaluate(observe(300), 300);
	TEST_REQUIRE(late_touch.has_value());
	TEST_REQUIRE(late_touch.value().target_system_state == SystemState::Active);
	auto touch_deadline = run.evaluate(observe(599), 599);
	TEST_REQUIRE(touch_deadline.has_value());
	TEST_REQUIRE(touch_deadline.value().target_system_state == SystemState::Suspended);

	sensor.value = true;
	auto motion = run.evaluate(observe(600), 600);
	TEST_REQUIRE(motion.has_value());
	TEST_REQUIRE(motion.value().target_system_state == SystemState::Active);
	sensor.value = false;
	auto motion_deadline = run.evaluate(observe(900), 900);
	TEST_REQUIRE(motion_deadline.has_value());
	TEST_REQUIRE(motion_deadline.value().target_system_state == SystemState::Suspended);
	return true;
}

bool maintenance_drains_sensor_and_motion_restores_output()
{
	test_fixture::TemporaryDirectory directory;
	FakePresence sensor;
	std::optional<ActivityPresenceSource::Clock::time_point> touch;
	ActivityPresenceSource::Clock::time_point now;
	ActivityPresenceSource source(sensor, [&] { return touch; }, std::chrono::seconds(300),
	                              directory.child_path("maintenance-awake"), {}, [&] { return now; });
	auto observe = [&](const int seconds) {
		now = ActivityPresenceSource::Clock::time_point(std::chrono::seconds(seconds));
		return source.presence_detected().value();
	};
	PolicyRun run;
	TEST_REQUIRE(run.evaluate(observe(300), 300).value().target_system_state == SystemState::Suspended);
	directory.write_text("maintenance-awake", "hold\n");
	sensor.fail = true;
	auto failed = source.presence_detected();
	TEST_REQUIRE(!failed);
	TEST_REQUIRE(failed.error().code() == ErrorCode::PresenceReadFailed);
	sensor.fail = false;
	auto held = run.evaluate(observe(301), 301);
	TEST_REQUIRE(held.has_value());
	TEST_REQUIRE(held.value().target_system_state == SystemState::Active);
	TEST_REQUIRE(sensor.calls >= 3);
	std::filesystem::remove(directory.child_path("maintenance-awake"));
	auto unheld = run.evaluate(observe(302), 302);
	TEST_REQUIRE(unheld.has_value());
	TEST_REQUIRE(unheld.value().target_system_state == SystemState::Suspended);
	sensor.value = true;
	auto motion = run.evaluate(observe(303), 303);
	TEST_REQUIRE(motion.has_value());
	TEST_REQUIRE(motion.value().target_system_state == SystemState::Active);
	return true;
}

bool final_activity_gate_vetoes_a_late_touch()
{
	FakePresence sensor;
	std::optional<ActivityPresenceSource::Clock::time_point> touch;
	ActivityPresenceSource::Clock::time_point now;
	ActivityPresenceSource source(sensor, [&] { return touch; }, std::chrono::seconds(300), "", {},
	                              [&] { return now; });
	FakeSuspend inner;
	std::ostringstream output;
	bhp::StructuredLogger logger("test", output);
	ActivityGateSuspend gate(source, inner, logger);
	now = ActivityPresenceSource::Clock::time_point(std::chrono::seconds(301));
	auto initial = gate.request_suspend();
	TEST_REQUIRE(initial.has_value());
	TEST_REQUIRE(inner.calls == 1);
	touch = ActivityPresenceSource::Clock::now();
	auto late = gate.request_suspend();
	TEST_REQUIRE(!late);
	TEST_REQUIRE(late.error().code() == ErrorCode::SuspendRequestFailed);
	TEST_REQUIRE(inner.calls == 1);
	return true;
}

using TestFunction = bool (*)();

} // namespace
} // namespace house_panel::supervisor

int main()
{
	using namespace house_panel::supervisor;
	const std::array<std::pair<std::string_view, TestFunction>, 3> tests{{
		{"one activity deadline", one_deadline_covers_startup_touch_and_motion},
		{"maintenance and motion restore", maintenance_drains_sensor_and_motion_restores_output},
		{"final activity gate", final_activity_gate_vetoes_a_late_touch},
	}};
	for (const auto &[name, test] : tests) {
		if (!test()) {
			std::cerr << "FAILED: " << name << '\n';
			return 1;
		}
	}
	std::cout << "activity_presence_source_test: " << tests.size() << " passed\n";
	return 0;
}
