#include "panel_supervisor/capture_closure.hpp"
#include "panel_supervisor/daemon_resume.hpp"
#include "panel_supervisor/daemon_startup_safety.hpp"
#include "panel_supervisor/daemon_stop_controller.hpp"
#include "panel_supervisor/error_code.hpp"
#include "panel_supervisor/activity_gate_suspend.hpp"
#include "panel_supervisor/activity_presence_source.hpp"
#include "panel_supervisor/evdev_presence_source.hpp"
#include "panel_supervisor/file_held_presence_source.hpp"
#include "panel_supervisor/offline_solar_calculator.hpp"
#include "panel_supervisor/panel_policy.hpp"
#include "panel_supervisor/panel_supervisor.hpp"
#include "panel_supervisor/panel_supervisord_config.hpp"
#include "panel_supervisor/rate_limited_stop_aware_suspend.hpp"
#include "panel_supervisor/rtc_guarded_suspend.hpp"
#include "panel_supervisor/suspend.hpp"
#include "panel_supervisor/sysfs_backlight.hpp"
#include "panel_supervisor/sysfs_suspend.hpp"
#include "panel_supervisor/system_clock.hpp"
#include "panel_supervisor/unix_socket_ui_mode_notifier.hpp"
#include "panel_supervisor/touch_held_presence_source.hpp"
#include "panel_supervisor/touch_observation_runtime.hpp"

#include "bhp/application_identity.h"

#include "bhp/structured_log_level.h"
#include "bhp/structured_logger.h"

#include <chrono>
#include <cstdint>
#include <algorithm>
#include <exception>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace house_panel::supervisor {
namespace {

class DisabledSuspend final : public Suspend {
public:
	Result<void> request_suspend() override { return Result<void>::success(); }
};

std::string error_chain(const SupervisorError &error)
{
	std::string chain(to_string(error.code()));
	auto cause = error.cause();
	while (cause != nullptr) {
		chain += " <- ";
		chain += to_string(cause->code());
		cause = cause->cause();
	}
	return chain;
}

void log_failure(bhp::StructuredLogger &logger, const std::string &message,
		 const std::string &trace_id, const SupervisorError &error)
{
	logger.log_error(message, trace_id, std::string(to_string(error.code())), error.message(),
			 error_chain(error), error.context());
}

void log_failure_best_effort(bhp::StructuredLogger &logger, const std::string &message,
			     const std::string &trace_id,
			     const SupervisorError &error) noexcept
{
	try {
		log_failure(logger, message, trace_id, error);
	} catch (...) {
		// Process termination remains a hard failure when its logging sink is unavailable.
	}
}

int fail_after_backlight_construction(bhp::StructuredLogger &logger, Backlight &backlight,
				     const std::string &message,
				     const std::string &trace_id,
				     const SupervisorError &primary_error,
				     const int exit_status = 1) noexcept
{
	try {
		const auto blank_result = force_backlight_off_for_safety(backlight);
		log_failure_best_effort(logger, message, trace_id, primary_error);

		if (blank_result) {
			try {
				logger.log(
					bhp::StructuredLogLevel::warn,
					"fatal_exit_backlight_forced_off", trace_id,
					{{"brightness_percent", "0"},
					 {"display_state", "off"},
					 {"primary_error_code",
					  std::string(to_string(primary_error.code()))},
					 {"primary_error_message", primary_error.message()},
					 {"primary_stack_trace", error_chain(primary_error)}});
			} catch (...) {
				// The nonzero exit remains the observable logging-failure result.
			}
			return exit_status;
		}

		try {
			const auto safety_error = make_fatal_exit_backlight_blank_error(
				primary_error, blank_result.error(), error_chain(primary_error));
			log_failure_best_effort(logger, "fatal_exit_backlight_blank_failed",
						trace_id, safety_error);
		} catch (...) {
			// Both failures still produce the requested nonzero process result.
		}
	} catch (...) {
		// Allocation failure cannot turn the already-attempted safety action into success.
		log_failure_best_effort(logger, message, trace_id, primary_error);
	}
	return exit_status;
}

Result<std::string> next_trace_id(std::uint64_t &sequence)
{
	if (sequence == std::numeric_limits<std::uint64_t>::max()) {
		return Result<std::string>::failure(
			SupervisorError(ErrorCode::RevisionOverflow,
					"Failed to run another daemon cycle because its trace "
					"sequence is exhausted",
					{{"operation", "panel_supervisord.next_trace_id"},
					 {"trace_sequence", std::to_string(sequence)}}));
	}
	++sequence;
	return Result<std::string>::success("panel-supervisord-" +
					    std::to_string(static_cast<long long>(::getpid())) +
					    "-" + std::to_string(sequence));
}

Result<void> resume_after_suspend_returns(PanelSupervisor &supervisor,
					  const PanelSupervisordConfig &config,
					  const Result<PanelState> &cycle_result,
					  std::uint64_t &trace_sequence,
					  bhp::StructuredLogger &logger,
					  DaemonStopController &stop_controller)
{
	if (!cycle_result) return Result<void>::failure(cycle_result.error());
	const auto suspend_mode = config.suspend_mode();
	if (suspend_mode == SuspendMode::Disabled) return Result<void>::success();
	while (supervisor.state().system_state == SystemState::Suspended) {
		const auto trace_id_result = next_trace_id(trace_sequence);
		if (!trace_id_result) {
			return Result<void>::failure(trace_id_result.error());
		}
		const std::string trace_id = trace_id_result.value();
		logger.log(bhp::StructuredLogLevel::info,
			   "suspend_write_returned_recomputing_resume", trace_id,
			   {{"suspend_mode", std::string(to_string(suspend_mode))}});
		auto resumed = resume_when_clock_ready(supervisor, trace_id, [&](const SupervisorError &error) {
			logger.log(bhp::StructuredLogLevel::warn, "daemon_resume_clock_not_ready_retrying",
				   trace_id, {{"display_state", "off"}, {"stack_trace", error_chain(error)},
					      {"retry_after_milliseconds", std::to_string(config.poll_interval().count())}});
			return stop_controller.wait_for(config.poll_interval());
		});
		if (!resumed) return resumed;
		if (stop_controller.stop_requested()) {
			logger.log(bhp::StructuredLogLevel::info,
				   "shutdown_prevented_resuspend_after_resume", trace_id,
				   {{"suspend_mode", std::string(to_string(suspend_mode))}});
			break;
		}
	}
	return Result<void>::success();
}

int run_daemon(bhp::StructuredLogger &logger)
{
	const auto config_result = PanelSupervisordConfig::from_environment();
	if (!config_result) {
		log_failure(logger, "daemon_configuration_rejected", "panel-supervisord-config",
			    config_result.error());
		return 2;
	}
	PanelSupervisordConfig config = config_result.value();

	auto stop_controller_result = DaemonStopController::create();
	if (!stop_controller_result) {
		log_failure(logger, "daemon_signal_setup_failed", "panel-supervisord-signals",
			    stop_controller_result.error());
		return 1;
	}
	std::unique_ptr<DaemonStopController> stop_controller =
		std::move(stop_controller_result).value();

	auto backlight_result =
		SysfsBacklight::create(config.backlight_path(), config.backlight_maximum_path());
	if (!backlight_result) {
		log_failure(logger, "backlight_adapter_creation_failed",
			    "panel-supervisord-startup", backlight_result.error());
		return 1;
	}
	SysfsBacklight backlight = std::move(backlight_result).value();
	try {
	const auto startup_blank_result = force_backlight_off_for_safety(backlight);
	if (!startup_blank_result) {
		return fail_after_backlight_construction(
			logger, backlight, "startup_backlight_blank_failed",
			"panel-supervisord-startup", startup_blank_result.error());
	}
	logger.log(bhp::StructuredLogLevel::info, "startup_backlight_forced_off",
		   "panel-supervisord-startup",
		   {{"brightness_percent", "0"}, {"display_state", "off"}});

	auto presence_result = config.presence_input_name().empty()
				       ? EvdevPresenceSource::create(config.presence_input_path(),
				                                    config.presence_require_wake(),
				                                    config.presence_event_queue())
				       : EvdevPresenceSource::create_from_exact_device_name(
						 config.presence_input_name(), config.presence_require_wake(),
						 config.presence_event_queue());
	if (!presence_result) {
		return fail_after_backlight_construction(
			logger, backlight, "presence_adapter_creation_failed",
			"panel-supervisord-startup", presence_result.error());
	}
	auto solar_result = OfflineSolarCalculator::create(config.latitude_degrees(),
							   config.longitude_degrees());
	if (!solar_result) {
		return fail_after_backlight_construction(
			logger, backlight, "solar_adapter_creation_failed",
			"panel-supervisord-startup", solar_result.error());
	}
	auto notifier_result = UnixSocketUiModeNotifier::create(
		config.mode_socket_path(), config.panel_ui_uid(),
		std::string(bhp::kApplianceReleaseId));
	if (!notifier_result) {
		return fail_after_backlight_construction(
			logger, backlight, "ui_socket_creation_failed",
			"panel-supervisord-startup", notifier_result.error());
	}

	std::unique_ptr<Suspend> suspend;
	if (config.suspend_mode() == SuspendMode::Disabled) {
		suspend = std::make_unique<DisabledSuspend>();
	} else {
		std::optional<MemSleepSelection> mem_sleep_selection;
		if (config.suspend_mode() == SuspendMode::Mem) {
			mem_sleep_selection =
				MemSleepSelection{config.mem_sleep_path(), config.mem_sleep_state()};
		}
		auto suspend_result = SysfsSuspend::create(
			config.power_state_path(), std::string(to_string(config.suspend_mode())),
			std::move(mem_sleep_selection));
		if (!suspend_result) {
			return fail_after_backlight_construction(
				logger, backlight, "suspend_adapter_creation_failed",
				"panel-supervisord-startup", suspend_result.error());
		}
		suspend = std::make_unique<SysfsSuspend>(std::move(suspend_result).value());
	}
	std::unique_ptr<RtcGuardedSuspend> rtc_guard;
	if (config.rtc_guard()) {
		auto guard_result = RtcGuardedSuspend::create(*suspend, *config.rtc_guard(), logger);
		if (!guard_result) {
			return fail_after_backlight_construction(
				logger, backlight, "rtc_guard_creation_failed", "panel-supervisord-startup",
				guard_result.error());
		}
		rtc_guard = std::move(guard_result).value();
	}
	Suspend &motion_suspend = rtc_guard ? static_cast<Suspend &>(*rtc_guard) : *suspend;
	std::unique_ptr<ActivityGateSuspend> activity_gate;
	std::unique_ptr<ProcfsCaptureClosureProbe> capture_probe;
	std::unique_ptr<UidScopedMediaTerminator> media_terminator;
	std::unique_ptr<CaptureClosureGatedSuspend> capture_gate;

	EvdevPresenceSource presence_source = std::move(presence_result).value();
	OfflineSolarCalculator solar_calculator = std::move(solar_result).value();
	std::unique_ptr<UnixSocketUiModeNotifier> ui_mode_notifier =
		std::move(notifier_result).value();
	std::unique_ptr<TouchObservationRuntime> touch_runtime;
	std::unique_ptr<MediaWindowEndpoint> media_window;
	if (!config.media_window_socket().empty()) {
		// The window and its claims ride on the touch authority; without touch there is none.
		auto window_result = config.touch_configuration()
			? MediaWindowEndpoint::listen(config.media_window_socket(), *config.media_broker_uid(),
				ui_mode_notifier->supervisor_session_id())
			: Result<std::unique_ptr<MediaWindowEndpoint>>::failure(SupervisorError(
				ErrorCode::MediaWindowUnavailable, "The media window needs the touch observer",
				{{"operation", "panel_supervisord.media_window"}}));
		if (window_result) media_window = std::move(window_result).value();
		else logger.log(bhp::StructuredLogLevel::warn, "media_window_disabled", "panel-supervisord-startup",
			{{"error_code", std::string(to_string(window_result.error().code()))},
			 {"error_message", window_result.error().message()}, {"degraded", "true"}});
	}
	if (config.touch_configuration()) {
		auto touch_result = TouchObservationRuntime::create(*config.touch_configuration(),
			config.panel_ui_uid(), *ui_mode_notifier, std::move(media_window));
		if (touch_result) touch_runtime = std::move(touch_result).value();
		else logger.log(bhp::StructuredLogLevel::warn, "touch_observer_disabled", "panel-supervisord-startup",
			{{"error_code", std::string(to_string(touch_result.error().code()))},
			 {"error_message", touch_result.error().message()}, {"degraded", "true"}});
	}
	// The bench uses a touch hold in simulated mode and the inactivity timeout in motion mode.
	std::optional<TouchHeldPresenceSource> touch_held_presence;
	if (config.touch_presence_hold() && touch_runtime) {
		touch_held_presence.emplace(presence_source,
			[&touch_runtime] { return touch_runtime->last_contact_started(); }, *config.touch_presence_hold());
	} else if (config.touch_presence_hold()) {
		logger.log(bhp::StructuredLogLevel::warn, "touch_presence_disabled", "panel-supervisord-startup",
			{{"reason", "touch_observer_unavailable"}, {"degraded", "true"}});
	}
	PresenceSource &policy_presence = touch_held_presence
		? static_cast<PresenceSource &>(*touch_held_presence) : static_cast<PresenceSource &>(presence_source);
	std::optional<ActivityPresenceSource> activity_presence;
	if (config.activity_deadline()) {
		activity_presence.emplace(policy_presence,
			[&touch_runtime] { return touch_runtime ? touch_runtime->last_touch_activity() : std::nullopt; },
			*config.activity_deadline(), config.maintenance_awake_path(),
			[&logger](const bool active) {
				logger.log(bhp::StructuredLogLevel::info, "maintenance_presence_hold_changed",
				           "panel-supervisord-maintenance", {{"active", active ? "true" : "false"}});
			},
			[] { return std::chrono::steady_clock::now(); },
			[&touch_runtime] {
				return touch_runtime ? touch_runtime->poll_observations() : Result<void>::success();
			});
	}
	std::optional<FileHeldPresenceSource> maintenance_presence;
	if (!activity_presence && !config.maintenance_awake_path().empty()) {
		maintenance_presence.emplace(policy_presence, config.maintenance_awake_path(),
			[&logger](const bool active) {
				logger.log(bhp::StructuredLogLevel::info, "maintenance_presence_hold_changed",
				           "panel-supervisord-maintenance",
				           {{"active", active ? "true" : "false"}});
			});
	}
	PresenceSource &effective_presence = activity_presence
		? static_cast<PresenceSource &>(*activity_presence)
		: maintenance_presence ? static_cast<PresenceSource &>(*maintenance_presence) : policy_presence;
	if (activity_presence) {
		if (rtc_guard) rtc_guard->set_final_activity(&*activity_presence);
		activity_gate = std::make_unique<ActivityGateSuspend>(*activity_presence, motion_suspend, logger,
		                                                      rtc_guard.get());
	}
	Suspend &activity_suspend = activity_gate ? static_cast<Suspend &>(*activity_gate) : motion_suspend;
	// Capture closure completes before the final activity and RTC checks. Only an exact,
	// non-root broker UID can be terminated.
	if (config.suspend_mode() != SuspendMode::Disabled) {
		const auto bounds_result = validate_capture_closure_bounds(CaptureClosureBounds{});
		if (!bounds_result) {
			return fail_after_backlight_construction(
				logger, backlight, "capture_closure_configuration_invalid",
				"panel-supervisord-startup", bounds_result.error());
		}
		capture_probe = std::make_unique<ProcfsCaptureClosureProbe>();
		if (config.media_broker_uid()) {
			media_terminator =
				std::make_unique<UidScopedMediaTerminator>(*config.media_broker_uid());
		}
		capture_gate = std::make_unique<CaptureClosureGatedSuspend>(
			activity_suspend, *capture_probe, media_terminator.get(), bounds_result.value());
	}
	Suspend &verified_suspend =
		capture_gate ? static_cast<Suspend &>(*capture_gate) : activity_suspend;
	UiModeNotifier &notifier = touch_runtime ? static_cast<UiModeNotifier &>(*touch_runtime)
		: static_cast<UiModeNotifier &>(*ui_mode_notifier);
	SystemClock clock;
	RateLimitedStopAwareSuspend stop_aware_suspend(
		verified_suspend, *stop_controller, config.suspend_retry_backoff());
	// A refused suspend (open capture, busy kernel) keeps the board awake and is
	// retried after the same backoff that spaces suspend writes.
	const std::optional<std::chrono::milliseconds> suspend_refusal_retry =
		config.suspend_mode() == SuspendMode::Disabled
			? std::nullopt
			: std::optional<std::chrono::milliseconds>(config.suspend_retry_backoff());
	PanelSupervisor supervisor(config.supervisor_config(), PanelPolicy{}, effective_presence,
				   clock, solar_calculator, backlight, notifier,
				   stop_aware_suspend, logger, suspend_refusal_retry);

	logger.log(bhp::StructuredLogLevel::info, "daemon_started", "panel-supervisord-startup",
		   {{"poll_interval_milliseconds", std::to_string(config.poll_interval().count())},
		    {"suspend_retry_backoff_milliseconds",
		     std::to_string(config.suspend_retry_backoff().count())},
		    {"suspend_mode", std::string(to_string(config.suspend_mode()))},
		    {"mem_sleep_state", config.suspend_mode() == SuspendMode::Mem
						? config.mem_sleep_state()
						: std::string("not_applicable")},
		    {"capture_closure_gate", capture_gate ? "enabled" : "not_applicable"},
		    {"rtc_guard", rtc_guard ? "enabled" : "not_applicable"},
		    {"presence_event_queue", config.presence_event_queue() ? "enabled" : "disabled"},
		    {"activity_deadline_seconds", config.activity_deadline()
			? std::to_string(config.activity_deadline()->count()) : std::string("legacy_presence_grace")},
		    {"presence_wake_required", config.presence_require_wake() ? "true" : "false"},
		    {"maintenance_hold", config.maintenance_awake_path().empty() ? "disabled" : "available"},
		    {"touch_presence_seconds", touch_held_presence
			? std::to_string(config.touch_presence_hold()->count()) : std::string("disabled")},
		    {"media_termination_path",
		     !capture_gate      ? "not_applicable"
		     : media_terminator ? "uid_scoped"
					: "unavailable_open_capture_refuses_suspend"}});

	std::uint64_t trace_sequence = 0;
	bool startup_cycle_completed = false;
	while (!stop_controller->stop_requested() && !startup_cycle_completed) {
		auto trace_id_result = next_trace_id(trace_sequence);
		if (!trace_id_result) {
			return fail_after_backlight_construction(
				logger, backlight, "daemon_trace_creation_failed",
				"panel-supervisord-startup", trace_id_result.error());
		}
		const std::string trace_id = trace_id_result.value();
		auto cycle_result = supervisor.start(trace_id);
		if (!cycle_result &&
		    is_retryable_clock_readiness_failure(cycle_result.error())) {
			logger.log(
				bhp::StructuredLogLevel::warn,
				"daemon_startup_clock_not_ready_retrying", trace_id,
				{{"display_state", "off"},
				 {"error_code", std::string(to_string(cycle_result.error().code()))},
				 {"error_message", cycle_result.error().message()},
				 {"retry_after_milliseconds",
				  std::to_string(config.poll_interval().count())},
				 {"retryable", "true"},
				 {"stack_trace", error_chain(cycle_result.error())}});
			const auto wait_result = stop_controller->wait_for(config.poll_interval());
			if (!wait_result) {
				return fail_after_backlight_construction(
					logger, backlight, "daemon_startup_retry_wait_failed",
					trace_id, wait_result.error());
			}
			continue;
		}
		auto completed = resume_after_suspend_returns(
			supervisor, config, cycle_result, trace_sequence,
			logger, *stop_controller);
		if (!completed) {
			return fail_after_backlight_construction(
				logger, backlight, "daemon_cycle_failed", trace_id,
				completed.error());
		}
		startup_cycle_completed = true;
	}

	while (!stop_controller->stop_requested()) {
		// Raw input is observed during the policy sleep, with fixed bounded work per
		// pass. Touch cannot extend the next policy deadline or suppress stop signals.
		auto wait_with_observations = [&]() -> Result<bool> {
			if (!touch_runtime) return stop_controller->wait_for(config.poll_interval());
			const auto deadline = std::chrono::steady_clock::now() + config.poll_interval();
			while (std::chrono::steady_clock::now() < deadline) {
				auto observed = touch_runtime->poll_observations();
				if (!observed) logger.log(bhp::StructuredLogLevel::warn, "touch_observation_degraded",
					"panel-supervisord-touch", {{"error_code", std::string(to_string(observed.error().code()))},
					{"error_message", observed.error().message()}, {"degraded", "true"}});
				const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
				if (remaining.count() <= 0) break;
				auto waited = stop_controller->wait_for(std::min(remaining, std::chrono::milliseconds(5)));
				if (!waited || waited.value()) return waited;
			}
			return Result<bool>::success(false);
		};
		const auto wait_result = wait_with_observations();
		if (!wait_result) {
			return fail_after_backlight_construction(
				logger, backlight, "daemon_poll_wait_failed",
				"panel-supervisord-run", wait_result.error());
		}
		if (wait_result.value()) {
			break;
		}
		auto trace_id_result = next_trace_id(trace_sequence);
		if (!trace_id_result) {
			return fail_after_backlight_construction(
				logger, backlight, "daemon_trace_creation_failed",
				"panel-supervisord-run", trace_id_result.error());
		}
		auto cycle_result = supervisor.poll(trace_id_result.value());
		auto completed = resume_after_suspend_returns(supervisor, config, cycle_result,
							     trace_sequence, logger, *stop_controller);
		if (!completed) {
			return fail_after_backlight_construction(
				logger, backlight, "daemon_cycle_failed", trace_id_result.value(),
				completed.error());
		}
	}

	const auto shutdown_blank_result = force_backlight_off_for_safety(backlight);
	if (!shutdown_blank_result) {
		return fail_after_backlight_construction(
			logger, backlight, "daemon_shutdown_backlight_blank_failed",
			"panel-supervisord-stop", shutdown_blank_result.error());
	}
	logger.log(bhp::StructuredLogLevel::info, "daemon_stopped", "panel-supervisord-stop",
		   {{"brightness_percent", "0"}, {"display_state", "off"}, {"reason", "signal"}});
	return 0;
	} catch (const std::exception &) {
		const SupervisorError primary_error(
			ErrorCode::AdapterUnavailable,
			"Failed to continue panel_supervisord after backlight construction because an unexpected standard exception escaped",
			{{"exception_kind", "standard_exception"},
			 {"operation", "panel_supervisord.run_after_backlight_construction"}});
		return fail_after_backlight_construction(
			logger, backlight, "daemon_unhandled_exception_after_backlight_construction",
			"panel-supervisord-unhandled", primary_error);
	} catch (...) {
		const SupervisorError primary_error(
			ErrorCode::AdapterUnavailable,
			"Failed to continue panel_supervisord after backlight construction because an unexpected non-standard exception escaped",
			{{"exception_kind", "non_standard_exception"},
			 {"operation", "panel_supervisord.run_after_backlight_construction"}});
		return fail_after_backlight_construction(
			logger, backlight, "daemon_unhandled_exception_after_backlight_construction",
			"panel-supervisord-unhandled", primary_error);
	}
}

} // namespace
} // namespace house_panel::supervisor

int main(const int argument_count, char **argument_values)
{
	using namespace house_panel::supervisor;

	bhp::StructuredLogger logger("panel_supervisord", std::cout);
	if (argument_count == 2 && std::string_view(argument_values[1]) == "--help") {
		logger.log(bhp::StructuredLogLevel::info, "daemon_usage", "panel-supervisord-help",
			   {{"usage", "panel_supervisord (configured only by documented "
				      "BHP_PANEL_SUPERVISOR_* environment variables)"}});
		return 0;
	}
	if (argument_count != 1) {
		logger.log_error("daemon_argument_validation_failed", "panel-supervisord-arguments",
				 std::string(to_string(ErrorCode::DaemonConfigurationInvalid)),
				 "panel_supervisord accepts no arguments except --help",
				 "not_available_explicit_validation_failure",
				 {{"argument_content", "redacted"},
				  {"argument_count", std::to_string(argument_count > 0
									 ? argument_count - 1
									 : 0)}});
		return 2;
	}

	try {
		return run_daemon(logger);
	} catch (const std::exception &) {
		logger.log_error(
			"daemon_unhandled_exception", "panel-supervisord-unhandled",
			std::string(to_string(ErrorCode::AdapterUnavailable)),
			"An unexpected standard exception escaped the daemon result boundary",
			"standard_exception_redacted");
	} catch (...) {
		logger.log_error(
			"daemon_unhandled_exception", "panel-supervisord-unhandled",
			std::string(to_string(ErrorCode::AdapterUnavailable)),
			"An unexpected non-standard exception escaped the daemon result boundary",
			"non_standard_exception_redacted");
	}
	return 1;
}
