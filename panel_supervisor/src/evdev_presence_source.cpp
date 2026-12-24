#include "panel_supervisor/evdev_presence_source.hpp"

#include "panel_supervisor/error_code.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <map>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <dirent.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#endif

namespace house_panel::supervisor {

struct EvdevPresenceEventQueue {
	int file_descriptor = -1;
	std::string path;

	~EvdevPresenceEventQueue()
	{
		if (file_descriptor >= 0) (void)::close(file_descriptor);
	}
};

namespace {

constexpr std::size_t kMaximumExactDeviceNameBytes = 255;

bool is_explicit_input_path(const std::string &path) noexcept
{
	return !path.empty() && path.front() == '/' &&
	       path.find("REPLACE_ME") == std::string::npos &&
	       path.find('\n') == std::string::npos && path.find('\r') == std::string::npos;
}

bool is_explicit_device_name(const std::string &name) noexcept
{
	if (name.empty() || name.size() > kMaximumExactDeviceNameBytes ||
	    name.find("REPLACE_ME") != std::string::npos) {
		return false;
	}
	return std::all_of(name.begin(), name.end(), [](const unsigned char character) {
		return character >= 0x20U && character != 0x7fU;
	});
}

#if defined(__linux__) && defined(SW_FRONT_PROXIMITY)
constexpr std::string_view kInputDirectory = "/dev/input";
constexpr std::size_t kMaximumEventCandidates = 256;
constexpr std::size_t kDeviceNameBufferBytes = kMaximumExactDeviceNameBytes + 1;
constexpr std::size_t kBitsPerWord = sizeof(unsigned long) * CHAR_BIT;
constexpr std::size_t kSwitchWordCount = (SW_MAX + kBitsPerWord) / kBitsPerWord;

SupervisorError evdev_error(const ErrorCode error_code, const std::string &message,
			    const std::string &path, const char *operation,
			    const int error_number, const bool retryable)
{
	return SupervisorError(error_code, message,
			       {{"errno", std::to_string(error_number)},
				{"operation", operation},
				{"path", path}},
			       retryable);
}

bool bit_is_set(const unsigned long *words, const unsigned int bit) noexcept
{
	return (words[bit / kBitsPerWord] & (1UL << (bit % kBitsPerWord))) != 0;
}

bool is_event_candidate_name(const std::string_view name) noexcept
{
	constexpr std::string_view prefix = "event";
	return name.size() > prefix.size() && name.substr(0, prefix.size()) == prefix &&
	       std::all_of(name.begin() + static_cast<std::ptrdiff_t>(prefix.size()), name.end(),
			   [](const unsigned char character) {
				   return character >= '0' && character <= '9';
			   });
}

Result<int> open_input_device(const std::string &path)
{
	int open_flags = O_RDONLY | O_NONBLOCK;
#ifdef O_CLOEXEC
	open_flags |= O_CLOEXEC;
#endif
	const int file_descriptor = ::open(path.c_str(), open_flags);
	if (file_descriptor < 0) {
		return Result<int>::failure(evdev_error(
			ErrorCode::EvdevDeviceOpenFailed,
			"Failed to open an evdev input device for exact state inspection", path,
			"evdev_presence_source.open", errno,
			errno == EINTR || errno == EAGAIN || errno == EBUSY));
	}
	return Result<int>::success(file_descriptor);
}

Result<void> close_input_device(const int file_descriptor, const std::string &path)
{
	if (::close(file_descriptor) != 0) {
		return Result<void>::failure(evdev_error(
			ErrorCode::EvdevDeviceCloseFailed,
			"Failed to close an evdev input device after exact state inspection", path,
			"evdev_presence_source.close", errno, false));
	}
	return Result<void>::success();
}

Result<std::string> query_device_name(const int file_descriptor, const std::string &path)
{
	std::array<char, kDeviceNameBufferBytes> name_buffer{};
	const int query_result =
		::ioctl(file_descriptor, EVIOCGNAME(name_buffer.size()), name_buffer.data());
	if (query_result < 0) {
		return Result<std::string>::failure(evdev_error(
			ErrorCode::EvdevDeviceNameQueryFailed,
			"Failed to query EVIOCGNAME while discovering the presence device", path,
			"evdev_presence_source.query_device_name", errno,
			errno == EINTR || errno == EAGAIN));
	}
	if (query_result == 0 || static_cast<std::size_t>(query_result) >= name_buffer.size()) {
		return Result<std::string>::failure(SupervisorError(
			ErrorCode::EvdevDeviceNameQueryFailed,
			"Failed to use a missing or truncated EVIOCGNAME discovery result",
			{{"maximum_name_bytes", std::to_string(kMaximumExactDeviceNameBytes)},
			 {"observed_name_bytes", std::to_string(query_result)},
			 {"operation", "evdev_presence_source.query_device_name"},
			 {"path", path}}));
	}
	const std::size_t name_length =
		std::char_traits<char>::length(name_buffer.data());
	return Result<std::string>::success(std::string(name_buffer.data(), name_length));
}

Result<bool> query_front_proximity_capability(const int file_descriptor,
					       const std::string &path)
{
	unsigned long capability_words[kSwitchWordCount]{};
	if (::ioctl(file_descriptor, EVIOCGBIT(EV_SW, sizeof(capability_words)),
		    capability_words) < 0) {
		return Result<bool>::failure(evdev_error(
			ErrorCode::EvdevCapabilityQueryFailed,
			"Failed to query EV_SW capabilities from an evdev device", path,
			"evdev_presence_source.query_capabilities", errno,
			errno == EINTR || errno == EAGAIN));
	}
	return Result<bool>::success(bit_is_set(capability_words, SW_FRONT_PROXIMITY));
}

Result<bool> query_front_proximity_state(const int file_descriptor, const std::string &path)
{
	unsigned long state_words[kSwitchWordCount]{};
	if (::ioctl(file_descriptor, EVIOCGSW(sizeof(state_words)), state_words) < 0) {
		return Result<bool>::failure(evdev_error(
			ErrorCode::EvdevStateQueryFailed,
			"Failed to query current EV_SW state from the selected evdev device", path,
			"evdev_presence_source.query_state", errno,
			errno == EINTR || errno == EAGAIN));
	}
	return Result<bool>::success(bit_is_set(state_words, SW_FRONT_PROXIMITY));
}

Result<bool> read_presence_from_explicit_path(const std::string &path)
{
	auto open_result = open_input_device(path);
	if (!open_result) {
		return Result<bool>::failure(open_result.error());
	}
	const int file_descriptor = open_result.value();
	const auto capability_result = query_front_proximity_capability(file_descriptor, path);
	if (!capability_result) {
		(void)::close(file_descriptor);
		return Result<bool>::failure(capability_result.error());
	}
	if (!capability_result.value()) {
		(void)::close(file_descriptor);
		return Result<bool>::failure(SupervisorError(
			ErrorCode::EvdevCapabilityMissing,
			"Failed to read presence because evdev device does not expose SW_FRONT_PROXIMITY",
			{{"event_code", "SW_FRONT_PROXIMITY"},
			 {"event_type", "EV_SW"},
			 {"operation", "evdev_presence_source.validate_capability"},
			 {"path", path}}));
	}
	const auto state_result = query_front_proximity_state(file_descriptor, path);
	if (!state_result) {
		(void)::close(file_descriptor);
		return Result<bool>::failure(state_result.error());
	}
	const auto close_result = close_input_device(file_descriptor, path);
	if (!close_result) {
		return Result<bool>::failure(close_result.error());
	}
	return state_result;
}

Result<std::vector<std::string>> list_event_candidate_paths()
{
	DIR *input_directory = ::opendir(kInputDirectory.data());
	if (input_directory == nullptr) {
		return Result<std::vector<std::string>>::failure(evdev_error(
			ErrorCode::EvdevDiscoveryDirectoryOpenFailed,
			"Failed to open /dev/input for exact-name presence discovery",
			std::string(kInputDirectory), "evdev_presence_source.opendir", errno,
			errno == EINTR || errno == EAGAIN));
	}

	std::vector<std::string> candidate_paths;
	errno = 0;
	while (dirent *entry = ::readdir(input_directory)) {
		const std::string_view entry_name(entry->d_name);
		if (!is_event_candidate_name(entry_name)) {
			continue;
		}
		candidate_paths.emplace_back(std::string(kInputDirectory) + "/" +
					     std::string(entry_name));
		if (candidate_paths.size() > kMaximumEventCandidates) {
			(void)::closedir(input_directory);
			return Result<std::vector<std::string>>::failure(SupervisorError(
				ErrorCode::EvdevDiscoveryDirectoryReadFailed,
				"Failed exact-name presence discovery because event candidate count exceeds its bound",
				{{"maximum_event_candidates",
				  std::to_string(kMaximumEventCandidates)},
				 {"operation", "evdev_presence_source.list_event_candidates"}}));
		}
	}
	const int read_error_number = errno;
	if (::closedir(input_directory) != 0 && read_error_number == 0) {
		return Result<std::vector<std::string>>::failure(evdev_error(
			ErrorCode::EvdevDiscoveryDirectoryReadFailed,
			"Failed to close /dev/input after exact-name presence discovery",
			std::string(kInputDirectory), "evdev_presence_source.closedir", errno,
			false));
	}
	if (read_error_number != 0) {
		return Result<std::vector<std::string>>::failure(evdev_error(
			ErrorCode::EvdevDiscoveryDirectoryReadFailed,
			"Failed while enumerating /dev/input for exact-name presence discovery",
			std::string(kInputDirectory), "evdev_presence_source.readdir",
			read_error_number, read_error_number == EINTR || read_error_number == EAGAIN));
	}
	std::sort(candidate_paths.begin(), candidate_paths.end());
	return Result<std::vector<std::string>>::success(std::move(candidate_paths));
}

struct OpenedEventQueue {
	int file_descriptor = -1;
	std::string path;
};

std::string event_name_from_path(const std::string &path)
{
	const auto separator = path.rfind('/');
	return separator == std::string::npos ? path : path.substr(separator + 1);
}

Result<std::string> read_small_text(const std::string &path, const char *operation)
{
	int flags = O_RDONLY;
#ifdef O_CLOEXEC
	flags |= O_CLOEXEC;
#endif
	const int descriptor = ::open(path.c_str(), flags);
	if (descriptor < 0) {
		return Result<std::string>::failure(evdev_error(
			ErrorCode::EvdevWakeCapabilityMissing, "Failed to open an input wake observation",
			path, operation, errno, errno == EINTR || errno == EAGAIN));
	}
	std::array<char, 65> buffer{};
	const ssize_t count = ::read(descriptor, buffer.data(), buffer.size() - 1);
	const int read_error = count < 0 ? errno : 0;
	const int close_result = ::close(descriptor);
	if (count < 0) {
		return Result<std::string>::failure(evdev_error(
			ErrorCode::EvdevWakeCapabilityMissing, "Failed to read an input wake observation",
			path, operation, read_error, read_error == EINTR || read_error == EAGAIN));
	}
	if (close_result != 0) {
		return Result<std::string>::failure(evdev_error(
			ErrorCode::EvdevWakeCapabilityMissing, "Failed to close an input wake observation",
			path, operation, errno, false));
	}
	std::string value(buffer.data(), static_cast<std::size_t>(count));
	while (!value.empty() && (value.back() == '\n' || value.back() == '\r' || value.back() == ' ')) {
		value.pop_back();
	}
	return Result<std::string>::success(std::move(value));
}

Result<void> verify_wake_at_event_name(const std::string &event_name)
{
	const std::string path = "/sys/class/input/" + event_name + "/device/device/power/wakeup";
	auto enabled = read_small_text(path, "evdev_presence_source.verify_wake");
	if (!enabled) return Result<void>::failure(enabled.error());
	if (enabled.value() != "enabled") {
		return Result<void>::failure(SupervisorError(
			ErrorCode::EvdevWakeCapabilityMissing,
			"Presence input does not have wake capability enabled",
			{{"operation", "evdev_presence_source.verify_wake"}, {"path", path}}));
	}
	return Result<void>::success();
}

Result<OpenedEventQueue> open_exact_event_queue(const std::string &exact_device_name)
{
	const auto candidates_result = list_event_candidate_paths();
	if (!candidates_result) return Result<OpenedEventQueue>::failure(candidates_result.error());
	std::size_t exact_name_matches = 0;
	std::size_t capable_matches = 0;
	OpenedEventQueue selected;
	for (const std::string &candidate_path : candidates_result.value()) {
		auto open_result = open_input_device(candidate_path);
		if (!open_result) return Result<OpenedEventQueue>::failure(open_result.error());
		const int descriptor = open_result.value();
		auto name_result = query_device_name(descriptor, candidate_path);
		if (!name_result) {
			(void)::close(descriptor);
			return Result<OpenedEventQueue>::failure(name_result.error());
		}
		if (name_result.value() != exact_device_name) {
			(void)::close(descriptor);
			continue;
		}
		++exact_name_matches;
		auto capability = query_front_proximity_capability(descriptor, candidate_path);
		if (!capability) {
			(void)::close(descriptor);
			return Result<OpenedEventQueue>::failure(capability.error());
		}
		if (!capability.value()) {
			(void)::close(descriptor);
			continue;
		}
		++capable_matches;
		if (capable_matches == 1) {
			selected = OpenedEventQueue{descriptor, candidate_path};
		} else {
			(void)::close(descriptor);
			(void)::close(selected.file_descriptor);
			selected.file_descriptor = -1;
		}
	}
	if (capable_matches == 1) return Result<OpenedEventQueue>::success(std::move(selected));
	if (selected.file_descriptor >= 0) (void)::close(selected.file_descriptor);
	if (capable_matches > 1) {
		return Result<OpenedEventQueue>::failure(SupervisorError(
			ErrorCode::EvdevDeviceAmbiguous, "Multiple capable presence inputs matched the exact name",
			{{"operation", "evdev_presence_source.open_event_queue"},
			 {"matching_device_count", std::to_string(capable_matches)}}));
	}
	if (exact_name_matches > 0) {
		return Result<OpenedEventQueue>::failure(SupervisorError(
			ErrorCode::EvdevCapabilityMissing, "The exact-name presence input lacks SW_FRONT_PROXIMITY",
			{{"operation", "evdev_presence_source.open_event_queue"}}));
	}
	return Result<OpenedEventQueue>::failure(SupervisorError(
		ErrorCode::EvdevDeviceNotFound, "No presence input matched the exact configured name",
		{{"operation", "evdev_presence_source.open_event_queue"}}));
}

Result<bool> discover_and_read_presence(const std::string &exact_device_name)
{
	const auto candidates_result = list_event_candidate_paths();
	if (!candidates_result) {
		return Result<bool>::failure(candidates_result.error());
	}
	std::size_t exact_name_match_count = 0;
	std::size_t capable_match_count = 0;
	bool matched_presence_state = false;
	for (const std::string &candidate_path : candidates_result.value()) {
		auto open_result = open_input_device(candidate_path);
		if (!open_result) {
			return Result<bool>::failure(open_result.error());
		}
		const int file_descriptor = open_result.value();
		const auto name_result = query_device_name(file_descriptor, candidate_path);
		if (!name_result) {
			(void)::close(file_descriptor);
			return Result<bool>::failure(name_result.error());
		}
		if (name_result.value() == exact_device_name) {
			++exact_name_match_count;
			const auto capability_result =
				query_front_proximity_capability(file_descriptor, candidate_path);
			if (!capability_result) {
				(void)::close(file_descriptor);
				return Result<bool>::failure(capability_result.error());
			}
			if (capability_result.value()) {
				++capable_match_count;
				const auto state_result =
					query_front_proximity_state(file_descriptor, candidate_path);
				if (!state_result) {
					(void)::close(file_descriptor);
					return Result<bool>::failure(state_result.error());
				}
				matched_presence_state = state_result.value();
			}
		}
		const auto close_result = close_input_device(file_descriptor, candidate_path);
		if (!close_result) {
			return Result<bool>::failure(close_result.error());
		}
	}

	if (capable_match_count > 1) {
		return Result<bool>::failure(SupervisorError(
			ErrorCode::EvdevDeviceAmbiguous,
			"Failed exact-name presence discovery because multiple capable devices matched",
			{{"matching_device_count", std::to_string(capable_match_count)},
			 {"operation", "evdev_presence_source.discover_by_exact_name"}}));
	}
	if (capable_match_count == 1) {
		return Result<bool>::success(matched_presence_state);
	}
	if (exact_name_match_count > 0) {
		return Result<bool>::failure(SupervisorError(
			ErrorCode::EvdevCapabilityMissing,
			"Failed exact-name presence discovery because matching devices lack SW_FRONT_PROXIMITY",
			{{"event_code", "SW_FRONT_PROXIMITY"},
			 {"event_type", "EV_SW"},
			 {"matching_name_count", std::to_string(exact_name_match_count)},
			 {"operation", "evdev_presence_source.discover_by_exact_name"}}));
	}
	return Result<bool>::failure(SupervisorError(
		ErrorCode::EvdevDeviceNotFound,
		"Failed exact-name presence discovery because no capable device matched",
		{{"operation", "evdev_presence_source.discover_by_exact_name"}}));
}
#endif

} // namespace

Result<EvdevPresenceSource> EvdevPresenceSource::create(std::string input_device_path,
                                                        bool require_wake_enabled,
                                                        bool queue_motion_events)
{
	if (!is_explicit_input_path(input_device_path)) {
		return Result<EvdevPresenceSource>::failure(SupervisorError(
			ErrorCode::EvdevConfigurationInvalid,
			"Failed to create evdev presence source because input path is not explicit",
			{{"input_device_path", "must_be_absolute_and_placeholder_free"}}));
	}
	return Result<EvdevPresenceSource>::success(EvdevPresenceSource(
		std::move(input_device_path), {}, require_wake_enabled, queue_motion_events));
}

Result<EvdevPresenceSource>
EvdevPresenceSource::create_from_exact_device_name(std::string exact_device_name,
                                                   bool require_wake_enabled,
                                                   bool queue_motion_events)
{
	if (!is_explicit_device_name(exact_device_name)) {
		return Result<EvdevPresenceSource>::failure(SupervisorError(
			ErrorCode::EvdevConfigurationInvalid,
			"Failed to create evdev presence source because exact device name is invalid",
			{{"exact_device_name",
			  "must_be_1_to_255_bytes_control_character_free_and_placeholder_free"}}));
	}
	return Result<EvdevPresenceSource>::success(EvdevPresenceSource(
		{}, std::move(exact_device_name), require_wake_enabled, queue_motion_events));
}

EvdevPresenceSource::EvdevPresenceSource(std::string input_device_path,
                                         std::string exact_device_name,
                                         const bool require_wake_enabled,
                                         const bool queue_motion_events)
    : input_device_path_(std::move(input_device_path)),
      exact_device_name_(std::move(exact_device_name)),
      require_wake_enabled_(require_wake_enabled), queue_motion_events_(queue_motion_events)
{
	if (queue_motion_events_) event_queue_ = std::make_shared<EvdevPresenceEventQueue>();
}

Result<void> EvdevPresenceSource::ensure_event_queue()
{
#if defined(__linux__) && defined(SW_FRONT_PROXIMITY)
	if (!queue_motion_events_) return Result<void>::success();
	if (event_queue_->file_descriptor >= 0) return Result<void>::success();
	if (exact_device_name_.empty()) {
		auto opened = open_input_device(input_device_path_);
		if (!opened) return Result<void>::failure(opened.error());
		event_queue_->file_descriptor = opened.value();
		event_queue_->path = input_device_path_;
		return Result<void>::success();
	}
	auto opened = open_exact_event_queue(exact_device_name_);
	if (!opened) return Result<void>::failure(opened.error());
	event_queue_->file_descriptor = opened.value().file_descriptor;
	event_queue_->path = opened.value().path;
	return Result<void>::success();
#else
	return Result<void>::failure(SupervisorError(
		ErrorCode::PlatformUnsupported, "Motion event queues require Linux evdev",
		{{"operation", "evdev_presence_source.ensure_event_queue"}}));
#endif
}

Result<void> EvdevPresenceSource::verify_wake_capability()
{
#if defined(__linux__) && defined(SW_FRONT_PROXIMITY)
	if (!require_wake_enabled_) return Result<void>::success();
	if (!exact_device_name_.empty() && (!event_queue_ || event_queue_->file_descriptor < 0)) {
		const auto candidates = list_event_candidate_paths();
		if (!candidates) return Result<void>::failure(candidates.error());
		std::size_t matches = 0;
		for (const auto &path : candidates.value()) {
			const auto event_name = event_name_from_path(path);
			auto name = read_small_text("/sys/class/input/" + event_name + "/device/name",
			                            "evdev_presence_source.read_wake_identity");
			if (!name) return Result<void>::failure(name.error());
			if (name.value() != exact_device_name_) continue;
			++matches;
			auto wake = verify_wake_at_event_name(event_name);
			if (!wake) return wake;
		}
		if (matches != 1) {
			return Result<void>::failure(SupervisorError(
				ErrorCode::EvdevDeviceAmbiguous,
				"Wake verification requires exactly one exact-name presence input",
				{{"operation", "evdev_presence_source.verify_wake"},
				 {"matches", std::to_string(matches)}}));
		}
		return Result<void>::success();
	}
	const std::string &path = exact_device_name_.empty() ? input_device_path_ : event_queue_->path;
	return verify_wake_at_event_name(event_name_from_path(path));
#else
	return Result<void>::failure(SupervisorError(
		ErrorCode::PlatformUnsupported, "Wake verification requires Linux evdev",
		{{"operation", "evdev_presence_source.verify_wake"}}));
#endif
}

Result<bool> EvdevPresenceSource::drain_motion_events()
{
#if defined(__linux__) && defined(SW_FRONT_PROXIMITY)
	if (!queue_motion_events_) return Result<bool>::success(false);
	bool asserted = false;
	for (std::size_t index = 0; index < 256; ++index) {
		input_event event{};
		const ssize_t count = ::read(event_queue_->file_descriptor, &event, sizeof(event));
		if (count < 0 && errno == EINTR) continue;
		if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			return Result<bool>::success(asserted);
		}
		if (count < 0) {
			return Result<bool>::failure(evdev_error(
				ErrorCode::EvdevEventReadFailed, "Failed to read a queued presence event",
				event_queue_->path, "evdev_presence_source.read_event", errno,
				errno == EINTR || errno == EAGAIN));
		}
		if (count == 0) return Result<bool>::success(asserted);
		if (count != static_cast<ssize_t>(sizeof(event))) {
			return Result<bool>::failure(SupervisorError(
				ErrorCode::EvdevEventReadFailed, "Presence event read returned a partial record",
				{{"operation", "evdev_presence_source.read_event"}, {"path", event_queue_->path}}));
		}
		if (event.type == EV_SYN && event.code == SYN_DROPPED) {
			return Result<bool>::failure(SupervisorError(
				ErrorCode::EvdevEventReadFailed, "Presence event queue reported SYN_DROPPED",
				{{"operation", "evdev_presence_source.read_event"}, {"path", event_queue_->path}}));
		}
		if (event.type != EV_SW || event.code != SW_FRONT_PROXIMITY) continue;
		if (event.value != 0 && event.value != 1) {
			return Result<bool>::failure(SupervisorError(
				ErrorCode::EvdevEventReadFailed, "Presence event has an invalid switch value",
				{{"operation", "evdev_presence_source.read_event"}, {"path", event_queue_->path}}));
		}
		if (event.value == 1) asserted = true;
	}
	return Result<bool>::failure(SupervisorError(
		ErrorCode::EvdevEventReadFailed, "Presence event work budget was exhausted",
		{{"operation", "evdev_presence_source.read_event"}, {"path", event_queue_->path}}));
#else
	return Result<bool>::failure(SupervisorError(
		ErrorCode::PlatformUnsupported, "Motion event queues require Linux evdev",
		{{"operation", "evdev_presence_source.drain_motion_events"}}));
#endif
}

Result<bool> EvdevPresenceSource::presence_detected()
{
#if defined(__linux__) && defined(SW_FRONT_PROXIMITY)
	auto queue_ready = ensure_event_queue();
	if (!queue_ready) return Result<bool>::failure(queue_ready.error());
	auto state = exact_device_name_.empty() ? read_presence_from_explicit_path(input_device_path_)
	                                       : discover_and_read_presence(exact_device_name_);
	if (!state) return state;
	auto wake = verify_wake_capability();
	if (!wake) return Result<bool>::failure(wake.error());
	auto asserted = drain_motion_events();
	if (!asserted) return Result<bool>::failure(asserted.error());
	return Result<bool>::success(state.value() || asserted.value());
#else
	return Result<bool>::failure(SupervisorError(
		ErrorCode::PlatformUnsupported,
		"Failed to read EV_SW presence because this build has no Linux SW_FRONT_PROXIMITY ABI",
		{{"operation", "evdev_presence_source.presence_detected"},
		 {"selection_mode", exact_device_name_.empty() ? "explicit_path" : "exact_name"}}));
#endif
}

const std::string &EvdevPresenceSource::input_device_path() const noexcept
{
	return input_device_path_;
}

const std::string &EvdevPresenceSource::exact_device_name() const noexcept
{
	return exact_device_name_;
}

} // namespace house_panel::supervisor
