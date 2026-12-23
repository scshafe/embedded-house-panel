#include "fixtures/temporary_directory_fixture.hpp"

#include "panel_supervisor/error_code.hpp"
#include "panel_supervisor/file_held_presence_source.hpp"

#include <array>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <utility>
#include <vector>

namespace house_panel::supervisor {
namespace {

#define TEST_REQUIRE(condition) \
	do { if (!(condition)) { std::cerr << __func__ << ": requirement failed: " #condition << '\n'; return false; } } while (false)

class FakePresence final : public PresenceSource {
public:
	Result<bool> presence_detected() override
	{
		++calls;
		if (fail) {
			return Result<bool>::failure(SupervisorError(
				ErrorCode::PresenceReadFailed, "synthetic presence failure", {}));
		}
		return Result<bool>::success(value);
	}

	bool value = false;
	bool fail = false;
	int calls = 0;
};

bool maintenance_hold_keeps_awake_and_restores_sensor_policy()
{
	test_fixture::TemporaryDirectory directory;
	const auto hold = directory.child_path("maintenance-awake");
	FakePresence inner;
	std::vector<bool> changes;
	FileHeldPresenceSource source(inner, hold, [&](const bool active) { changes.push_back(active); });
	auto initial = source.presence_detected();
	TEST_REQUIRE(initial.has_value() && !initial.value());
	TEST_REQUIRE(inner.calls == 1);
	directory.write_text("maintenance-awake", "held\n");
	inner.fail = true;
	auto held = source.presence_detected();
	TEST_REQUIRE(held.has_value() && held.value());
	TEST_REQUIRE(inner.calls == 1);
	std::filesystem::remove(hold);
	auto restored = source.presence_detected();
	TEST_REQUIRE(!restored);
	TEST_REQUIRE(restored.error().code() == ErrorCode::PresenceReadFailed);
	TEST_REQUIRE(inner.calls == 2);
	TEST_REQUIRE(changes.size() == 2 && changes[0] && !changes[1]);
	return true;
}

using TestFunction = bool (*)();

} // namespace
} // namespace house_panel::supervisor

int main()
{
	using namespace house_panel::supervisor;
	const std::array<std::pair<std::string_view, TestFunction>, 1> tests{{
		{"maintenance hold", maintenance_hold_keeps_awake_and_restores_sensor_policy},
	}};
	for (const auto &[name, test] : tests) {
		if (!test()) {
			std::cerr << "FAILED: " << name << '\n';
			return 1;
		}
	}
	std::cout << "file_held_presence_source_test: " << tests.size() << " passed\n";
	return 0;
}
