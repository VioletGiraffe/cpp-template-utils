#pragma once

#include <cstdint>

#ifdef _WIN32
#include <Windows.h>

namespace power_throttling_detail {

inline void exempt(HANDLE process) noexcept
{
	PROCESS_POWER_THROTTLING_STATE throttling{};
	throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
	throttling.StateMask = 0; // control bit set with state bit clear means explicitly never throttled
	::SetProcessInformation(process, ProcessPowerThrottling, &throttling, sizeof(throttling));
}

} // namespace power_throttling_detail
#endif

// Exempts the process from Windows power throttling, which moves an unfocused process to efficiency cores
// Call once at the start of main(); does nothing outside Windows
inline void disablePowerThrottling() noexcept
{
#ifdef _WIN32
	power_throttling_detail::exempt(::GetCurrentProcess());
#endif
}

// The same for another process, such as a child: Windows documents the affinity as inherited by child processes, the exemption not
inline void disablePowerThrottling([[maybe_unused]] uint64_t processId) noexcept
{
#ifdef _WIN32
	if (const HANDLE process = ::OpenProcess(PROCESS_SET_INFORMATION, FALSE, static_cast<DWORD>(processId)))
	{
		power_throttling_detail::exempt(process);
		::CloseHandle(process);
	}
#endif
}
