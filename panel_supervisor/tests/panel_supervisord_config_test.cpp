#include "panel_supervisor/error_code.hpp"
#include "panel_supervisor/panel_supervisord_config.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace house_panel::supervisor {
namespace {

#define TEST_REQUIRE(condition)                                                                    \
	do {                                                                                       \
		if (!(condition)) {                                                                \
			std::cerr << __func__ << ": requirement failed: " #condition << '\n';      \
			return false;                                                              \
		}                                                                                  \
	} while (false)

std::map<std::string, std::string> complete_configuration()
{
	return {
		{"BHP_PANEL_SUPERVISOR_LATITUDE", "47.6062"},
		{"BHP_PANEL_SUPERVISOR_LONGITUDE", "-122.3321"},
		{"BHP_PANEL_SUPERVISOR_PRESENCE_GRACE_SECONDS", "15"},
		{"BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_PATH", "/dev/input/event7"},
		{"BHP_PANEL_SUPERVISOR_BACKLIGHT_PATH", "/sys/class/backlight/panel/brightness"},
		{"BHP_PANEL_SUPERVISOR_BACKLIGHT_MAX_PATH",
		 "/sys/class/backlight/panel/max_brightness"},
		{"BHP_PANEL_SUPERVISOR_MODE_SOCKET", "/run/beaglebone-house-panel/mode.sock"},
		{"BHP_PANEL_SUPERVISOR_PANEL_UI_UID", "1102"},
		{"BHP_PANEL_SUPERVISOR_PRESENTATION_TIMEOUT_MILLISECONDS", "750"},
		{"BHP_PANEL_SUPERVISOR_DAY_BRIGHTNESS", "88"},
		{"BHP_PANEL_SUPERVISOR_NIGHT_BRIGHTNESS", "24"},
		{"BHP_PANEL_SUPERVISOR_GRACE_DAY_BRIGHTNESS", "48"},
		{"BHP_PANEL_SUPERVISOR_GRACE_NIGHT_BRIGHTNESS", "12"},
		{"BHP_PANEL_SUPERVISOR_OFF_BRIGHTNESS", "0"},
		{"BHP_PANEL_SUPERVISOR_SUSPEND_MODE", "disabled"},
		{"BHP_PANEL_SUPERVISOR_POLL_INTERVAL_MILLISECONDS", "250"},
	};
}

bool complete_configuration_populates_every_runtime_value()
{
	const auto result = PanelSupervisordConfig::create(complete_configuration());
	TEST_REQUIRE(result.has_value());
	const auto &config = result.value();
	TEST_REQUIRE(config.latitude_degrees() == 47.6062);
	TEST_REQUIRE(config.longitude_degrees() == -122.3321);
	TEST_REQUIRE(config.presence_input_path() == "/dev/input/event7");
	TEST_REQUIRE(config.presence_input_name().empty());
	TEST_REQUIRE(config.backlight_path() == "/sys/class/backlight/panel/brightness");
	TEST_REQUIRE(config.backlight_maximum_path() ==
		     "/sys/class/backlight/panel/max_brightness");
	TEST_REQUIRE(config.mode_socket_path() == "/run/beaglebone-house-panel/mode.sock");
	TEST_REQUIRE(config.panel_ui_uid() == 1102U);
	TEST_REQUIRE(config.suspend_mode() == SuspendMode::Disabled);
	TEST_REQUIRE(config.power_state_path().empty());
	TEST_REQUIRE(config.poll_interval() == std::chrono::milliseconds(250));
	TEST_REQUIRE(config.suspend_retry_backoff() == std::chrono::milliseconds(0));
	TEST_REQUIRE(config.supervisor_config().grace_period() == std::chrono::seconds(15));
	TEST_REQUIRE(config.supervisor_config().presentation_timeout() ==
		     std::chrono::milliseconds(750));
	const auto &brightness = config.supervisor_config().brightness_levels();
	TEST_REQUIRE(brightness.present_day_percent == 88);
	TEST_REQUIRE(brightness.present_night_percent == 24);
	TEST_REQUIRE(brightness.grace_day_percent == 48);
	TEST_REQUIRE(brightness.grace_night_percent == 12);
	TEST_REQUIRE(brightness.suspended_percent == 0);
	return true;
}

bool missing_configuration_reports_all_required_fields_before_action()
{
	const auto result = PanelSupervisordConfig::create({});
	TEST_REQUIRE(!result.has_value());
	TEST_REQUIRE(result.error().code() == ErrorCode::DaemonConfigurationInvalid);
	const auto &context = result.error().context();
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_LATITUDE") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_LONGITUDE") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_PATH") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_NAME") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_BACKLIGHT_PATH") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_BACKLIGHT_MAX_PATH") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_MODE_SOCKET") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_PANEL_UI_UID") == 1);
	TEST_REQUIRE(context.count(
		     "BHP_PANEL_SUPERVISOR_PRESENTATION_TIMEOUT_MILLISECONDS") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_SUSPEND_MODE") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_POLL_INTERVAL_MILLISECONDS") == 1);
	return true;
}

bool enabled_suspend_requires_an_explicit_power_state_path()
{
	auto fields = complete_configuration();
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_MODE"] = "freeze";
	const auto missing_path_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!missing_path_result.has_value());
	TEST_REQUIRE(missing_path_result.error().code() == ErrorCode::DaemonConfigurationInvalid);
	TEST_REQUIRE(missing_path_result.error().context().count(
			     "BHP_PANEL_SUPERVISOR_POWER_STATE_PATH") == 1);
	TEST_REQUIRE(missing_path_result.error().context().count(
			     "BHP_PANEL_SUPERVISOR_SUSPEND_RETRY_BACKOFF_MILLISECONDS") == 1);

	fields["BHP_PANEL_SUPERVISOR_POWER_STATE_PATH"] = "/sys/power/state";
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_RETRY_BACKOFF_MILLISECONDS"] = "5000";
	const auto enabled_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(enabled_result.has_value());
	TEST_REQUIRE(enabled_result.value().suspend_mode() == SuspendMode::Freeze);
	TEST_REQUIRE(enabled_result.value().power_state_path() == "/sys/power/state");
	TEST_REQUIRE(enabled_result.value().suspend_retry_backoff() ==
		     std::chrono::milliseconds(5000));
	return true;
}

bool exact_name_presence_selection_is_mutually_exclusive_with_path()
{
	auto fields = complete_configuration();
	fields.erase("BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_PATH");
	fields["BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_NAME"] = "verified-front-proximity";
	const auto name_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(name_result.has_value());
	TEST_REQUIRE(name_result.value().presence_input_path().empty());
	TEST_REQUIRE(name_result.value().presence_input_name() == "verified-front-proximity");

	fields["BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_PATH"] = "/dev/input/event7";
	const auto both_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!both_result.has_value());
	TEST_REQUIRE(both_result.error().context().count(
			     "BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_PATH") == 1);
	TEST_REQUIRE(both_result.error().context().count(
			     "BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_NAME") == 1);
	return true;
}

bool polling_and_suspend_backoff_are_independently_bounded()
{
	auto fields = complete_configuration();
	fields["BHP_PANEL_SUPERVISOR_POLL_INTERVAL_MILLISECONDS"] = "49";
	const auto short_poll_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!short_poll_result.has_value());
	TEST_REQUIRE(short_poll_result.error().context().count(
			     "BHP_PANEL_SUPERVISOR_POLL_INTERVAL_MILLISECONDS") == 1);

	fields["BHP_PANEL_SUPERVISOR_POLL_INTERVAL_MILLISECONDS"] = "5001";
	const auto long_poll_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!long_poll_result.has_value());

	fields["BHP_PANEL_SUPERVISOR_POLL_INTERVAL_MILLISECONDS"] = "250";
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_MODE"] = "mem";
	fields["BHP_PANEL_SUPERVISOR_POWER_STATE_PATH"] = "/sys/power/state";
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_RETRY_BACKOFF_MILLISECONDS"] = "999";
	const auto short_backoff_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!short_backoff_result.has_value());
	TEST_REQUIRE(short_backoff_result.error().context().count(
			     "BHP_PANEL_SUPERVISOR_SUSPEND_RETRY_BACKOFF_MILLISECONDS") == 1);
	return true;
}

bool off_brightness_must_be_exactly_zero()
{
	auto fields = complete_configuration();
	fields["BHP_PANEL_SUPERVISOR_OFF_BRIGHTNESS"] = "1";
	const auto result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!result.has_value());
	TEST_REQUIRE(result.error().code() == ErrorCode::DaemonConfigurationInvalid);
	TEST_REQUIRE(result.error().context().at("BHP_PANEL_SUPERVISOR_OFF_BRIGHTNESS") ==
		     "must_be_exactly_0_for_boot_and_suspend_safety");
	return true;
}

bool malformed_values_are_aggregated_without_logging_location_values()
{
	auto fields = complete_configuration();
	const std::string private_location_text = "47.6062-not-a-number";
	fields["BHP_PANEL_SUPERVISOR_LATITUDE"] = private_location_text;
	fields["BHP_PANEL_SUPERVISOR_DAY_BRIGHTNESS"] = "101";
	fields["BHP_PANEL_SUPERVISOR_POLL_INTERVAL_MILLISECONDS"] = "0";
	fields["BHP_PANEL_SUPERVISOR_BACKLIGHT_PATH"] = "REPLACE_ME/brightness";
	const auto result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!result.has_value());
	TEST_REQUIRE(result.error().code() == ErrorCode::DaemonConfigurationInvalid);
	const auto &context = result.error().context();
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_LATITUDE") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_DAY_BRIGHTNESS") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_POLL_INTERVAL_MILLISECONDS") == 1);
	TEST_REQUIRE(context.count("BHP_PANEL_SUPERVISOR_BACKLIGHT_PATH") == 1);
	for (const auto &[key, value] : context) {
		(void)key;
		TEST_REQUIRE(value.find(private_location_text) == std::string::npos);
	}
	return true;
}

bool mem_suspend_requires_an_explicit_mem_sleep_variant()
{
	auto fields = complete_configuration();
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_MODE"] = "mem";
	fields["BHP_PANEL_SUPERVISOR_POWER_STATE_PATH"] = "/sys/power/state";
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_RETRY_BACKOFF_MILLISECONDS"] = "5000";
	const auto missing_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!missing_result.has_value());
	TEST_REQUIRE(missing_result.error().context().at("BHP_PANEL_SUPERVISOR_MEM_SLEEP_PATH") ==
		     "required_when_suspend_mode_is_mem");
	TEST_REQUIRE(missing_result.error().context().at("BHP_PANEL_SUPERVISOR_MEM_SLEEP_STATE") ==
		     "required_when_suspend_mode_is_mem");

	fields["BHP_PANEL_SUPERVISOR_MEM_SLEEP_PATH"] = "/sys/power/mem_sleep";
	fields["BHP_PANEL_SUPERVISOR_MEM_SLEEP_STATE"] = "REPLACE_ME_UNMEASURED_FRDM-GATE-SUSPEND";
	const auto placeholder_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!placeholder_result.has_value());
	TEST_REQUIRE(placeholder_result.error().context().at(
			     "BHP_PANEL_SUPERVISOR_MEM_SLEEP_STATE") ==
		     "must_be_exactly_s2idle_shallow_or_deep");

	fields["BHP_PANEL_SUPERVISOR_MEM_SLEEP_STATE"] = "deep";
	const auto enabled_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(enabled_result.has_value());
	TEST_REQUIRE(enabled_result.value().suspend_mode() == SuspendMode::Mem);
	TEST_REQUIRE(enabled_result.value().mem_sleep_path() == "/sys/power/mem_sleep");
	TEST_REQUIRE(enabled_result.value().mem_sleep_state() == "deep");

	fields["BHP_PANEL_SUPERVISOR_MEM_SLEEP_PATH"] = "/sys/power/state";
	const auto wrong_path_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!wrong_path_result.has_value());
	TEST_REQUIRE(wrong_path_result.error().context().count("mem_sleep_path") == 1);

	fields["BHP_PANEL_SUPERVISOR_MEM_SLEEP_PATH"] = "/sys/power/mem_sleep";
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_MODE"] = "freeze";
	const auto freeze_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!freeze_result.has_value());
	TEST_REQUIRE(freeze_result.error().context().at("BHP_PANEL_SUPERVISOR_MEM_SLEEP_STATE") ==
		     "only_valid_when_suspend_mode_is_mem");

	fields["BHP_PANEL_SUPERVISOR_SUSPEND_MODE"] = "disabled";
	const auto disabled_result = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!disabled_result.has_value());
	TEST_REQUIRE(disabled_result.error().context().at("BHP_PANEL_SUPERVISOR_MEM_SLEEP_PATH") ==
		     "only_valid_when_suspend_mode_is_mem");
	return true;
}

bool media_broker_uid_is_optional_exact_and_distinct()
{
	auto fields = complete_configuration();
	const auto absent = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(absent.has_value());
	TEST_REQUIRE(!absent.value().media_broker_uid().has_value());

	fields["BHP_PANEL_SUPERVISOR_MEDIA_BROKER_UID"] = "1103";
	const auto present = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(present.has_value());
	TEST_REQUIRE(present.value().media_broker_uid() == std::optional<std::uint32_t>(1103U));

	for (const char *invalid : {"0", "-1", "1103 ", "0x44f", "4294967296", "REPLACE_ME"}) {
		fields["BHP_PANEL_SUPERVISOR_MEDIA_BROKER_UID"] = invalid;
		const auto rejected = PanelSupervisordConfig::create(fields);
		TEST_REQUIRE(!rejected.has_value());
		TEST_REQUIRE(rejected.error().context().at("BHP_PANEL_SUPERVISOR_MEDIA_BROKER_UID") ==
			     "when_present_must_be_decimal_uid_between_1_and_4294967295");
	}
	fields["BHP_PANEL_SUPERVISOR_MEDIA_BROKER_UID"] = "1102";
	const auto shared = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!shared.has_value());
	TEST_REQUIRE(shared.error().context().at("BHP_PANEL_SUPERVISOR_MEDIA_BROKER_UID") ==
		     "must_differ_from_the_panel_ui_uid");

	fields.erase("BHP_PANEL_SUPERVISOR_MEDIA_BROKER_UID");
	fields["BHP_PANEL_SUPERVISOR_MEDIA_WINDOW_SOCKET"] = "/run/bhp/media/window.sock";
	const auto without_uid = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!without_uid.has_value());
	TEST_REQUIRE(without_uid.error().context().at("BHP_PANEL_SUPERVISOR_MEDIA_WINDOW_SOCKET") ==
		     "requires_the_media_broker_uid");
	fields["BHP_PANEL_SUPERVISOR_MEDIA_BROKER_UID"] = "1103";
	const auto window = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(window.has_value());
	TEST_REQUIRE(window.value().media_window_socket() == "/run/bhp/media/window.sock");
	fields["BHP_PANEL_SUPERVISOR_MEDIA_WINDOW_SOCKET"] = "relative/window.sock";
	TEST_REQUIRE(!PanelSupervisordConfig::create(fields).has_value());
	fields.erase("BHP_PANEL_SUPERVISOR_MEDIA_WINDOW_SOCKET");
	TEST_REQUIRE(PanelSupervisordConfig::create(fields).value().media_window_socket().empty());
	return true;
}

bool touch_presence_is_optional_bounded_and_needs_the_touch_observer()
{
	auto fields = complete_configuration();
	TEST_REQUIRE(!PanelSupervisordConfig::create(fields).value().touch_presence_hold().has_value());
	fields["BHP_PANEL_SUPERVISOR_TOUCH_PRESENCE_SECONDS"] = "300";
	const auto without_touch = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(!without_touch.has_value());
	TEST_REQUIRE(without_touch.error().context().at("BHP_PANEL_SUPERVISOR_TOUCH_PRESENCE_SECONDS") ==
		     "requires_the_touch_observer");
	const std::array<const char *, 13> touch{"/dev/input/event5", "Goodix Capacitive TouchScreen", "type_b",
		"0", "799", "0", "479", "0", "10", "/run/house-panel/touch/observations.sock", "1500", "4000", "128"};
	for (std::size_t i = 0; i < touch.size(); ++i) fields[kTouchRuntimeEnvironmentFields[i]] = touch[i];
	const auto with_touch = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(with_touch.has_value());
	TEST_REQUIRE(with_touch.value().touch_presence_hold() == std::optional<std::chrono::seconds>(300));
	for (const char *invalid : {"0", "-5", "3601", "5m", "REPLACE_ME"}) {
		fields["BHP_PANEL_SUPERVISOR_TOUCH_PRESENCE_SECONDS"] = invalid;
		const auto rejected = PanelSupervisordConfig::create(fields);
		TEST_REQUIRE(!rejected.has_value());
		TEST_REQUIRE(rejected.error().context().at("BHP_PANEL_SUPERVISOR_TOUCH_PRESENCE_SECONDS") ==
			     "when_present_must_be_decimal_seconds_between_1_and_3600");
	}
	return true;
}

bool activity_deadline_requires_zero_grace_and_touch()
{
	auto fields = complete_configuration();
	fields["BHP_PANEL_SUPERVISOR_ACTIVITY_DEADLINE_SECONDS"] = "300";
	TEST_REQUIRE(!PanelSupervisordConfig::create(fields).has_value());
	fields["BHP_PANEL_SUPERVISOR_PRESENCE_GRACE_SECONDS"] = "0";
	TEST_REQUIRE(!PanelSupervisordConfig::create(fields).has_value());
	const std::array<const char *, 13> touch{"/dev/input/event5", "Goodix Capacitive TouchScreen", "type_b",
		"0", "799", "0", "479", "0", "10", "/run/house-panel/touch/observations.sock", "1500", "4000", "128"};
	for (std::size_t i = 0; i < touch.size(); ++i) fields[kTouchRuntimeEnvironmentFields[i]] = touch[i];
	auto enabled = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(enabled.has_value());
	TEST_REQUIRE(enabled.value().activity_deadline() == std::optional<std::chrono::seconds>(300));
	fields["BHP_PANEL_SUPERVISOR_TOUCH_PRESENCE_SECONDS"] = "300";
	TEST_REQUIRE(!PanelSupervisordConfig::create(fields).has_value());
	return true;
}

bool motion_guard_configuration_is_explicit_and_complete()
{
	auto fields = complete_configuration();
	TEST_REQUIRE(!PanelSupervisordConfig::create(fields).value().rtc_guard().has_value());
	fields.erase("BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_PATH");
	fields["BHP_PANEL_SUPERVISOR_PRESENCE_INPUT_NAME"] = "verified-front-proximity";
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_MODE"] = "mem";
	fields["BHP_PANEL_SUPERVISOR_POWER_STATE_PATH"] = "/sys/power/state";
	fields["BHP_PANEL_SUPERVISOR_MEM_SLEEP_PATH"] = "/sys/power/mem_sleep";
	fields["BHP_PANEL_SUPERVISOR_MEM_SLEEP_STATE"] = "deep";
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_RETRY_BACKOFF_MILLISECONDS"] = "60000";
	fields["BHP_PANEL_SUPERVISOR_PRESENCE_REQUIRE_WAKE"] = "1";
	fields["BHP_PANEL_SUPERVISOR_PRESENCE_EVENT_QUEUE"] = "1";
	fields["BHP_PANEL_SUPERVISOR_MAINTENANCE_AWAKE_PATH"] = "/run/house-panel/maintenance-awake";
	fields["BHP_PANEL_SUPERVISOR_RTC_WAKEALARM_PATH"] = "/sys/class/rtc/rtc0/wakealarm";
	fields["BHP_PANEL_SUPERVISOR_RTC_SINCE_EPOCH_PATH"] = "/sys/class/rtc/rtc0/since_epoch";
	fields["BHP_PANEL_SUPERVISOR_RTC_PROC_PATH"] = "/proc/driver/rtc";
	fields["BHP_PANEL_SUPERVISOR_RTC_DEVICE_WAKE_PATH"] = "/sys/class/rtc/rtc0/device/power/wakeup";
	fields["BHP_PANEL_SUPERVISOR_WAKE_IRQ_PATH"] = "/sys/power/pm_wakeup_irq";
	fields["BHP_PANEL_SUPERVISOR_WAKEUP_COUNT_PATH"] = "/sys/power/wakeup_count";
	fields["BHP_PANEL_SUPERVISOR_INTERRUPTS_PATH"] = "/proc/interrupts";
	fields["BHP_PANEL_SUPERVISOR_PIR_IRQ_LABEL"] = "verified-pir-irq";
	fields["BHP_PANEL_SUPERVISOR_RTC_IRQ_LABEL"] = "rtc alarm";
	fields["BHP_PANEL_SUPERVISOR_RTC_FALLBACK_SECONDS"] = "120";
	auto enabled = PanelSupervisordConfig::create(fields);
	TEST_REQUIRE(enabled.has_value());
	TEST_REQUIRE(enabled.value().rtc_guard().has_value());
	TEST_REQUIRE(enabled.value().rtc_guard()->fallback_seconds == 120);
	TEST_REQUIRE(enabled.value().presence_require_wake());
	TEST_REQUIRE(enabled.value().presence_event_queue());
	TEST_REQUIRE(enabled.value().maintenance_awake_path() == "/run/house-panel/maintenance-awake");
	fields.erase("BHP_PANEL_SUPERVISOR_RTC_WAKEALARM_PATH");
	TEST_REQUIRE(!PanelSupervisordConfig::create(fields).has_value());
	fields["BHP_PANEL_SUPERVISOR_RTC_WAKEALARM_PATH"] = "/sys/class/rtc/rtc0/wakealarm";
	fields["BHP_PANEL_SUPERVISOR_RTC_FALLBACK_SECONDS"] = "10";
	TEST_REQUIRE(!PanelSupervisordConfig::create(fields).has_value());
	fields["BHP_PANEL_SUPERVISOR_RTC_FALLBACK_SECONDS"] = "120";
	fields["BHP_PANEL_SUPERVISOR_SUSPEND_MODE"] = "disabled";
	TEST_REQUIRE(!PanelSupervisordConfig::create(fields).has_value());
	return true;
}

using TestFunction = bool (*)();

} // namespace
} // namespace house_panel::supervisor

int main()
{
	using namespace house_panel::supervisor;
	const std::array<std::pair<std::string_view, TestFunction>, 12> tests{{
		{"complete configuration", complete_configuration_populates_every_runtime_value},
		{"missing configuration",
		 missing_configuration_reports_all_required_fields_before_action},
		{"enabled suspend path", enabled_suspend_requires_an_explicit_power_state_path},
		{"presence selector",
		 exact_name_presence_selection_is_mutually_exclusive_with_path},
		{"bounded cadences", polling_and_suspend_backoff_are_independently_bounded},
		{"off brightness", off_brightness_must_be_exactly_zero},
		{"malformed aggregation",
		 malformed_values_are_aggregated_without_logging_location_values},
		{"mem_sleep variant", mem_suspend_requires_an_explicit_mem_sleep_variant},
		{"media broker uid", media_broker_uid_is_optional_exact_and_distinct},
		{"touch presence", touch_presence_is_optional_bounded_and_needs_the_touch_observer},
		{"activity deadline configuration", activity_deadline_requires_zero_grace_and_touch},
		{"motion guard configuration", motion_guard_configuration_is_explicit_and_complete},
	}};
	for (const auto &[name, test] : tests) {
		if (!test()) {
			std::cerr << "FAILED: " << name << '\n';
			return 1;
		}
	}
	std::cout << "panel_supervisord_config_test: " << tests.size() << " passed\n";
	return 0;
}
