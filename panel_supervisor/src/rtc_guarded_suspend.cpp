#include "panel_supervisor/rtc_guarded_suspend.hpp"

#include "exact_file_writer.hpp"
#include "panel_supervisor/error_code.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace house_panel::supervisor {
namespace {

constexpr std::size_t kMaximumReadBytes = 65536;
const std::string kTraceId = "panel-supervisord-rtc-guard";

SupervisorError guard_error(const ErrorCode code, const std::string &message,
                            std::map<std::string, std::string> context, const bool retryable = true)
{
	return SupervisorError(code, message, std::move(context), retryable);
}

std::string trim(std::string_view text)
{
	const auto is_space = [](const unsigned char character) {
		return character == ' ' || character == '\t' || character == '\r' || character == '\n';
	};
	while (!text.empty() && is_space(text.front())) text.remove_prefix(1);
	while (!text.empty() && is_space(text.back())) text.remove_suffix(1);
	return std::string(text);
}

std::optional<std::uint64_t> parse_unsigned(const std::string &text)
{
	std::uint64_t value = 0;
	const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
	if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) return std::nullopt;
	return value;
}

Result<std::string> read_text_file(const std::string &path)
{
	int flags = O_RDONLY;
#ifdef O_CLOEXEC
	flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
	flags |= O_NOFOLLOW;
#endif
	const int descriptor = ::open(path.c_str(), flags);
	if (descriptor < 0) {
		return Result<std::string>::failure(guard_error(
			ErrorCode::RtcAlarmRefused, "Failed to open an RTC or wake observation",
			{{"operation", "rtc_guard.open"}, {"path", path}, {"errno", std::to_string(errno)}}));
	}
	std::array<char, kMaximumReadBytes + 1> buffer{};
	std::size_t used = 0;
	while (used < buffer.size()) {
		const ssize_t count = ::read(descriptor, buffer.data() + used, buffer.size() - used);
		if (count < 0 && errno == EINTR) continue;
		if (count < 0) {
			const int error_number = errno;
			(void)::close(descriptor);
			return Result<std::string>::failure(guard_error(
				ErrorCode::RtcAlarmRefused, "Failed to read an RTC or wake observation",
				{{"operation", "rtc_guard.read"}, {"path", path},
				 {"errno", std::to_string(error_number)}}));
		}
		if (count == 0) break;
		used += static_cast<std::size_t>(count);
	}
	if (::close(descriptor) != 0) {
		return Result<std::string>::failure(guard_error(
			ErrorCode::RtcAlarmRefused, "Failed to close an RTC or wake observation",
			{{"operation", "rtc_guard.close"}, {"path", path}, {"errno", std::to_string(errno)}}));
	}
	if (used > kMaximumReadBytes) {
		return Result<std::string>::failure(guard_error(
			ErrorCode::RtcAlarmRefused, "RTC or wake observation exceeds its bound",
			{{"operation", "rtc_guard.read"}, {"path", path}}));
	}
	return Result<std::string>::success(std::string(buffer.data(), used));
}

Result<void> write_rtc_text(const std::string &path, const std::string &value)
{
	return detail::write_exact_file(path, value, ErrorCode::RtcAlarmRefused, "rtc_guard.write");
}

struct IrqObservation {
	std::uint64_t number = 0;
	std::uint64_t count = 0;
};

Result<IrqObservation> irq_observation(const RtcGuardedSuspendPorts &ports,
                                       const std::string &path, const std::string &label)
{
	auto read_result = ports.read_text(path);
	if (!read_result) return Result<IrqObservation>::failure(read_result.error());
	std::size_t matches = 0;
	IrqObservation observed;
	std::size_t start = 0;
	const std::string suffix = " " + label;
	const std::string &text = read_result.value();
	while (start <= text.size()) {
		const auto end = text.find('\n', start);
		const auto line = trim(std::string_view(text).substr(
			start, end == std::string::npos ? std::string::npos : end - start));
		start = end == std::string::npos ? text.size() + 1 : end + 1;
		if (line.size() < suffix.size() || line.compare(line.size() - suffix.size(), suffix.size(), suffix) != 0) {
			continue;
		}
		const auto colon = line.find(':');
		if (colon == std::string::npos) {
			return Result<IrqObservation>::failure(guard_error(
				ErrorCode::WakeAttributionFailed, "IRQ row has no numeric separator",
				{{"operation", "rtc_guard.parse_irq"}, {"label", label}}));
		}
		const auto number = parse_unsigned(trim(std::string_view(line).substr(0, colon)));
		if (!number) {
			return Result<IrqObservation>::failure(guard_error(
				ErrorCode::WakeAttributionFailed, "IRQ row has an invalid number",
				{{"operation", "rtc_guard.parse_irq"}, {"label", label}}));
		}
		std::uint64_t total = 0;
		std::size_t position = colon + 1;
		while (position < line.size()) {
			while (position < line.size() && line[position] == ' ') ++position;
			const auto token_end = line.find(' ', position);
			const auto token = line.substr(position, token_end == std::string::npos ? std::string::npos : token_end - position);
			const auto count = parse_unsigned(token);
			if (!count) break;
			total += *count;
			position = token_end == std::string::npos ? line.size() : token_end;
		}
		++matches;
		observed = IrqObservation{*number, total};
	}
	if (matches != 1) {
		return Result<IrqObservation>::failure(guard_error(
			ErrorCode::WakeAttributionFailed, "Expected exactly one IRQ with the configured label",
			{{"operation", "rtc_guard.parse_irq"}, {"label", label},
			 {"matches", std::to_string(matches)}}));
	}
	return Result<IrqObservation>::success(observed);
}

Result<std::string> rtc_proc_value(const RtcGuardedSuspendPorts &ports,
                                   const std::string &path, const std::string &key)
{
	auto read_result = ports.read_text(path);
	if (!read_result) return Result<std::string>::failure(read_result.error());
	std::size_t start = 0;
	const std::string &text = read_result.value();
	while (start <= text.size()) {
		const auto end = text.find('\n', start);
		const auto line = std::string_view(text).substr(
			start, end == std::string::npos ? std::string::npos : end - start);
		start = end == std::string::npos ? text.size() + 1 : end + 1;
		const auto colon = line.find(':');
		if (colon == std::string::npos || trim(line.substr(0, colon)) != key) continue;
		return Result<std::string>::success(trim(line.substr(colon + 1)));
	}
	return Result<std::string>::failure(guard_error(
		ErrorCode::RtcAlarmRefused, "RTC proc observation is missing a required key",
		{{"operation", "rtc_guard.rtc_proc"}, {"key", key}}));
}

bool valid_label(const std::string &label)
{
	return !label.empty() && label.size() <= 128 &&
	       std::all_of(label.begin(), label.end(), [](const unsigned char character) {
		       return character >= 0x20U && character != 0x7fU;
	       });
}

} // namespace

Result<std::unique_ptr<RtcGuardedSuspend>> RtcGuardedSuspend::create(
	Suspend &inner, RtcGuardedSuspendConfig config, bhp::StructuredLogger &logger,
	RtcGuardedSuspendPorts ports, ActivityPresenceSource *final_activity)
{
	std::map<std::string, std::string> invalid;
	if (config.rtc_wakealarm_path != "/sys/class/rtc/rtc0/wakealarm") {
		invalid["rtc_wakealarm_path"] = "must_be_exactly_/sys/class/rtc/rtc0/wakealarm";
	}
	if (config.rtc_since_epoch_path != "/sys/class/rtc/rtc0/since_epoch") {
		invalid["rtc_since_epoch_path"] = "must_be_exactly_/sys/class/rtc/rtc0/since_epoch";
	}
	if (config.rtc_proc_path != "/proc/driver/rtc") {
		invalid["rtc_proc_path"] = "must_be_exactly_/proc/driver/rtc";
	}
	if (config.rtc_device_wake_path != "/sys/class/rtc/rtc0/device/power/wakeup") {
		invalid["rtc_device_wake_path"] = "must_be_exactly_/sys/class/rtc/rtc0/device/power/wakeup";
	}
	if (config.wake_irq_path != "/sys/power/pm_wakeup_irq") {
		invalid["wake_irq_path"] = "must_be_exactly_/sys/power/pm_wakeup_irq";
	}
	if (!config.wakeup_count_path.empty() && config.wakeup_count_path != "/sys/power/wakeup_count") {
		invalid["wakeup_count_path"] = "must_be_empty_or_exactly_/sys/power/wakeup_count";
	}
	if (config.interrupts_path != "/proc/interrupts") {
		invalid["interrupts_path"] = "must_be_exactly_/proc/interrupts";
	}
	if (!valid_label(config.pir_irq_label)) invalid["pir_irq_label"] = "invalid";
	if (!valid_label(config.rtc_irq_label)) invalid["rtc_irq_label"] = "invalid";
	if (config.pir_irq_label == config.rtc_irq_label) invalid["irq_labels"] = "must_differ";
	if (config.fallback_seconds < 30 || config.fallback_seconds > 3600) {
		invalid["fallback_seconds"] = "must_be_between_30_and_3600";
	}
	if (!invalid.empty()) {
		return Result<std::unique_ptr<RtcGuardedSuspend>>::failure(guard_error(
			ErrorCode::SuspendConfigurationInvalid, "RTC-guarded suspend configuration is invalid",
			std::move(invalid), false));
	}
	if (!ports.read_text) ports.read_text = read_text_file;
	if (!ports.write_text) ports.write_text = write_rtc_text;
	return Result<std::unique_ptr<RtcGuardedSuspend>>::success(
		std::unique_ptr<RtcGuardedSuspend>(new RtcGuardedSuspend(inner, std::move(config), logger,
		                                                        std::move(ports), final_activity)));
}

RtcGuardedSuspend::RtcGuardedSuspend(Suspend &inner, RtcGuardedSuspendConfig config,
                                     bhp::StructuredLogger &logger, RtcGuardedSuspendPorts ports,
                                     ActivityPresenceSource *final_activity)
    : inner_(inner), config_(std::move(config)), logger_(logger), ports_(std::move(ports)),
      final_activity_(final_activity)
{
}

Result<void> RtcGuardedSuspend::clear_owned_alarm() noexcept
{
	auto fail = [this](const ErrorCode code, const std::string &message,
	                   std::map<std::string, std::string> context) {
		alarm_armed_ = false;
		owned_expiry_.reset();
		return Result<void>::failure(guard_error(code, message, std::move(context)));
	};
	try {
		auto current_result = ports_.read_text(config_.rtc_wakealarm_path);
		if (!current_result) {
			return fail(ErrorCode::RtcAlarmVerificationFailed,
			            "Cannot verify the owned RTC alarm before cleanup; no clear was attempted",
			            {{"operation", "rtc_guard.clear_read"}});
		}
		const auto current_text = trim(current_result.value());
		if (current_text.empty()) {
			alarm_armed_ = false;
			owned_expiry_.reset();
			return Result<void>::success();
		}
		if (!owned_expiry_) {
			return fail(ErrorCode::RtcAlarmVerificationFailed,
			            "No owned RTC expiry exists; no clear was attempted",
			            {{"operation", "rtc_guard.clear_owned_alarm"}});
		}
		const auto current = parse_unsigned(current_text);
		if (!current || *current != *owned_expiry_) {
			return fail(ErrorCode::RtcAlarmVerificationFailed,
			            "RTC alarm changed to a different expiry; the different alarm was preserved",
			            {{"operation", "rtc_guard.clear_compare"}});
		}
		auto write_result = ports_.write_text(config_.rtc_wakealarm_path, "0");
		if (!write_result) {
			alarm_armed_ = false;
			owned_expiry_.reset();
			return write_result;
		}
		auto readback = ports_.read_text(config_.rtc_wakealarm_path);
		if (!readback) {
			return fail(ErrorCode::RtcAlarmVerificationFailed,
			            "Owned RTC alarm clear could not be confirmed; no retry was attempted",
			            {{"operation", "rtc_guard.clear_confirm"}});
		}
		if (!trim(readback.value()).empty()) {
			return fail(ErrorCode::RtcAlarmVerificationFailed,
			            "Owned RTC alarm did not clear; no retry was attempted",
			            {{"operation", "rtc_guard.clear_confirm"}});
		}
		alarm_armed_ = false;
		owned_expiry_.reset();
		return Result<void>::success();
	} catch (...) {
		return fail(ErrorCode::RtcAlarmVerificationFailed, "Unexpected owned RTC alarm cleanup failure",
		            {{"operation", "rtc_guard.clear_owned_alarm"}});
	}
}

Result<void> RtcGuardedSuspend::refuse_recovery_hold()
{
	auto pir = irq_observation(ports_, config_.interrupts_path, config_.pir_irq_label);
	if (!pir) return Result<void>::failure(pir.error());
	if (recovery_hold_ && pir.value().count <= recovery_pir_irq_count_) {
		return Result<void>::failure(guard_error(
			ErrorCode::WakeRecoveryOccurred,
			"Suspend remains inhibited after an RTC or unattributed wake until new motion is observed",
			{{"operation", "rtc_guard.recovery_hold"}, {"wake_source", "motion_required"}}));
	}
	if (recovery_hold_) {
		logger_.log(bhp::StructuredLogLevel::info, "rtc_guard_recovery_hold_cleared", kTraceId,
		            {{"reason", "new_motion_observed"}});
		recovery_hold_ = false;
	}
	return Result<void>::success();
}

Result<std::string> RtcGuardedSuspend::capture_wakeup_count()
{
	if (config_.wakeup_count_path.empty()) return Result<std::string>::success({});
	auto count = ports_.read_text(config_.wakeup_count_path);
	if (!count) return Result<std::string>::failure(count.error());
	return Result<std::string>::success(trim(count.value()));
}

Result<void> RtcGuardedSuspend::check_readiness()
{
	if (auto hold = refuse_recovery_hold(); !hold) return hold;
	auto pir = irq_observation(ports_, config_.interrupts_path, config_.pir_irq_label);
	if (!pir) return Result<void>::failure(pir.error());
	auto rtc = irq_observation(ports_, config_.interrupts_path, config_.rtc_irq_label);
	if (!rtc) return Result<void>::failure(rtc.error());
	auto rtc_wake = ports_.read_text(config_.rtc_device_wake_path);
	if (!rtc_wake) return Result<void>::failure(rtc_wake.error());
	if (trim(rtc_wake.value()) != "enabled") {
		return Result<void>::failure(guard_error(
			ErrorCode::RtcAlarmRefused, "RTC0 device wake is not enabled; suspend is refused",
			{{"operation", "rtc_guard.device_wake"}}));
	}
	auto existing = ports_.read_text(config_.rtc_wakealarm_path);
	if (!existing) return Result<void>::failure(existing.error());
	auto alarm_irq = rtc_proc_value(ports_, config_.rtc_proc_path, "alarm_IRQ");
	auto alarm_pending = rtc_proc_value(ports_, config_.rtc_proc_path, "alrm_pending");
	if (!alarm_irq) return Result<void>::failure(alarm_irq.error());
	if (!alarm_pending) return Result<void>::failure(alarm_pending.error());
	if (!trim(existing.value()).empty() || alarm_irq.value() != "no" || alarm_pending.value() != "no") {
		return Result<void>::failure(guard_error(
			ErrorCode::RtcAlarmRefused, "Refusing to overwrite or inherit a pre-existing RTC alarm",
			{{"operation", "rtc_guard.preflight"}, {"alarm_present", "true"}}));
	}
	auto epoch_text = ports_.read_text(config_.rtc_since_epoch_path);
	if (!epoch_text) return Result<void>::failure(epoch_text.error());
	if (!parse_unsigned(trim(epoch_text.value()))) {
		return Result<void>::failure(guard_error(
			ErrorCode::RtcAlarmRefused, "RTC epoch is not readable as an unsigned value",
			{{"operation", "rtc_guard.preflight_epoch"}}));
	}
	return Result<void>::success();
}

Result<void> RtcGuardedSuspend::request_suspend()
{
	auto readiness = check_readiness();
	if (!readiness) return readiness;
	auto pir_before = irq_observation(ports_, config_.interrupts_path, config_.pir_irq_label);
	if (!pir_before) return Result<void>::failure(pir_before.error());
	auto rtc_before = irq_observation(ports_, config_.interrupts_path, config_.rtc_irq_label);
	if (!rtc_before) return Result<void>::failure(rtc_before.error());
	auto alarm_irq = rtc_proc_value(ports_, config_.rtc_proc_path, "alarm_IRQ");
	auto alarm_pending = rtc_proc_value(ports_, config_.rtc_proc_path, "alrm_pending");
	auto arm = ports_.write_text(config_.rtc_wakealarm_path, "+" + std::to_string(config_.fallback_seconds));
	if (!arm) return arm;
	alarm_armed_ = true;
	struct Cleanup {
		RtcGuardedSuspend &self;
		~Cleanup() { if (self.alarm_armed_) (void)self.clear_owned_alarm(); }
	} cleanup{*this};
	auto due_text = ports_.read_text(config_.rtc_wakealarm_path);
	auto epoch_now_text = ports_.read_text(config_.rtc_since_epoch_path);
	alarm_irq = rtc_proc_value(ports_, config_.rtc_proc_path, "alarm_IRQ");
	alarm_pending = rtc_proc_value(ports_, config_.rtc_proc_path, "alrm_pending");
	if (!due_text) return Result<void>::failure(due_text.error());
	if (!epoch_now_text) return Result<void>::failure(epoch_now_text.error());
	if (!alarm_irq) return Result<void>::failure(alarm_irq.error());
	if (!alarm_pending) return Result<void>::failure(alarm_pending.error());
	const auto due = parse_unsigned(trim(due_text.value()));
	const auto epoch_now = parse_unsigned(trim(epoch_now_text.value()));
	const auto minimum_remaining = static_cast<std::uint64_t>(config_.fallback_seconds) - 2;
	if (!due || !epoch_now || *due < *epoch_now || *due - *epoch_now < minimum_remaining ||
	    *due - *epoch_now > config_.fallback_seconds || alarm_irq.value() != "yes" ||
	    alarm_pending.value() != "no") {
		return Result<void>::failure(guard_error(
			ErrorCode::RtcAlarmVerificationFailed,
			"Fresh RTC alarm readback is invalid; the inner suspend was not requested",
			{{"operation", "rtc_guard.arm_readback"}}));
	}
	owned_expiry_ = *due;
	if (final_activity_ != nullptr) {
		auto inactive = final_activity_->inactivity_expired();
		if (!inactive) return Result<void>::failure(inactive.error());
		if (!inactive.value()) {
			return Result<void>::failure(guard_error(
				ErrorCode::SuspendRequestFailed,
				"Activity or maintenance arrived after RTC arming; the power write was vetoed",
				{{"operation", "rtc_guard.final_activity_veto"}}));
		}
	}
	logger_.log(bhp::StructuredLogLevel::info, "rtc_guard_alarm_armed", kTraceId,
	            {{"fallback_seconds", std::to_string(config_.fallback_seconds)},
	             {"readback", "verified"}});
	if (!config_.wakeup_count_path.empty()) {
		auto count = prepared_wakeup_count_.has_value()
			? Result<std::string>::success(*prepared_wakeup_count_)
			: capture_wakeup_count();
		if (!count) return Result<void>::failure(count.error());
		auto handshake = ports_.write_text(config_.wakeup_count_path, count.value());
		prepared_wakeup_count_.reset();
		if (!handshake) return handshake;
		logger_.log(bhp::StructuredLogLevel::info, "rtc_guard_wakeup_count_armed", kTraceId,
		            {{"handshake", "accepted"}});
	} else {
		logger_.log(bhp::StructuredLogLevel::warn, "rtc_guard_wakeup_count_unavailable", kTraceId,
		            {{"limitation", "userspace_activity_race_remains"}});
	}
	auto suspend_result = inner_.request_suspend();
	auto cleanup_result = clear_owned_alarm();
	if (!suspend_result) {
		if (!cleanup_result) {
			logger_.log(bhp::StructuredLogLevel::error, "rtc_guard_cleanup_after_refusal_failed", kTraceId,
			            {{"error_code", std::string(to_string(cleanup_result.error().code()))}});
		}
		return suspend_result;
	}
	if (!cleanup_result) {
		recovery_hold_ = true;
		recovery_pir_irq_count_ = pir_before.value().count;
		return cleanup_result;
	}
	auto pir_after = irq_observation(ports_, config_.interrupts_path, config_.pir_irq_label);
	auto rtc_after = irq_observation(ports_, config_.interrupts_path, config_.rtc_irq_label);
	auto wake_text = ports_.read_text(config_.wake_irq_path);
	auto fail_resume = [this, &pir_before, &pir_after](const SupervisorError &error) {
		recovery_hold_ = true;
		recovery_pir_irq_count_ = pir_after ? pir_after.value().count : pir_before.value().count;
		return Result<void>::failure(error);
	};
	if (!pir_after) return fail_resume(pir_after.error());
	if (!rtc_after) return fail_resume(rtc_after.error());
	if (!wake_text) return fail_resume(wake_text.error());
	const auto wake_irq = parse_unsigned(trim(wake_text.value()));
	if (wake_irq && *wake_irq == pir_before.value().number && pir_after.value().count > pir_before.value().count) {
		logger_.log(bhp::StructuredLogLevel::info, "rtc_guard_wake_observed", kTraceId,
		            {{"wake_source", "pir"}, {"irq_delta", std::to_string(pir_after.value().count - pir_before.value().count)}});
		return Result<void>::success();
	}
	recovery_hold_ = true;
	recovery_pir_irq_count_ = pir_after.value().count;
	const bool rtc_recovery = wake_irq && *wake_irq == rtc_before.value().number &&
	                          rtc_after.value().count > rtc_before.value().count;
	logger_.log(bhp::StructuredLogLevel::warn, "rtc_guard_recovery_wake", kTraceId,
	            {{"wake_source", rtc_recovery ? "rtc" : "unattributed"},
	             {"new_suspend", "inhibited_until_motion"}});
	return Result<void>::failure(guard_error(
		rtc_recovery ? ErrorCode::WakeRecoveryOccurred : ErrorCode::WakeAttributionFailed,
		rtc_recovery ? "RTC safety alarm resumed the board without a PIR wake" :
		               "Resume could not be attributed to the configured PIR IRQ",
		{{"operation", "rtc_guard.wake_attribution"},
		 {"wake_source", rtc_recovery ? "rtc" : "unattributed"}}));
}

} // namespace house_panel::supervisor
