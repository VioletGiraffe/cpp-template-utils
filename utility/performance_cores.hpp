#pragma once

#ifdef _WIN32
#include <Windows.h>
#include <powrprof.h>

#include <bit>
#include <cstdint>
#include <cstdio>
#include <span>
#include <vector>

#pragma comment(lib, "PowrProf.lib")

namespace performance_cores_detail {

// Threads pinned to parked cores stall until the cores unpark
inline void warnIfCoreParkingAllowed(bool hybrid)
{
	GUID* scheme = nullptr;
	if (::PowerGetActiveScheme(nullptr, &scheme) != ERROR_SUCCESS)
		return;

	SYSTEM_POWER_STATUS powerStatus{};
	const bool onBattery = ::GetSystemPowerStatus(&powerStatus) && powerStatus.ACLineStatus == 0;
	const auto readPercent = onBattery ? &::PowerReadDCValueIndex : &::PowerReadACValueIndex;

	// winnt.h's GUID_PROCESSOR_SETTINGS_SUBGROUP and GUID_PROCESSOR_CORE_PARKING_MIN_CORES(_1): DEFINE_GUID without INITGUID only declares them
	static constexpr GUID processorSettings{ 0x54533251, 0x82be, 0x4824, { 0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00 } };
	struct MinCoresSetting {
		const char* name;
		GUID guid;
	};
	static constexpr MinCoresSetting minCoresSettings[]{
		{ "CPMINCORES", { 0x0cc5b647, 0xc1df, 0x4637, { 0x89, 0x1a, 0xde, 0xc3, 0x5c, 0x31, 0x85, 0x83 } } },
		{ "CPMINCORES1", { 0x0cc5b647, 0xc1df, 0x4637, { 0x89, 0x1a, 0xde, 0xc3, 0x5c, 0x31, 0x85, 0x84 } } }, // for efficiency class 1, which only hybrid CPUs have
	};

	// Core parking is off only at 100%
	for (const MinCoresSetting& setting : std::span{ minCoresSettings }.first(hybrid ? 2 : 1))
	{
		DWORD percent = 100;
		if (readPercent(nullptr, scheme, &processorSettings, &setting.guid, &percent) == ERROR_SUCCESS && percent < 100)
			std::fprintf(stderr, "Warning: core parking is on (%s is %lu%% on %s power in the active power plan): pinned threads may stall on parked cores. "
				"To turn it off: powercfg /set%svalueindex SCHEME_CURRENT SUB_PROCESSOR %s 100, then powercfg /setactive SCHEME_CURRENT\n",
				setting.name, percent, onBattery ? "battery" : "AC", onBattery ? "dc" : "ac", setting.name);
	}

	::LocalFree(scheme);
}

} // namespace performance_cores_detail
#endif

enum class CoreType {
	Performance, // The fastest cores: every core of a CPU that is not hybrid
	Efficiency // All the other cores: none on a CPU that is not hybrid, where the process stays unpinned
};

// Restricts the process to the cores of this type, out of those it may run on: a process pinned to one type cannot be moved to the other.
// Returns how many logical processors it now runs on, for sizing worker pools; 0 when this changed nothing.
// Once pinned, warns on stderr when the active power plan allows core parking.
// Windows only, processor group 0 only; returns 0 elsewhere.
inline int pinToCores([[maybe_unused]] CoreType type)
{
#ifdef _WIN32
	const HANDLE process = ::GetCurrentProcess();
	ULONG length = 0;
	::GetSystemCpuSetInformation(nullptr, 0, &length, process, 0);
	std::vector<char> buffer(length);
	if (length == 0 || !::GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()), length, &length, process, 0))
		return 0;

	// Entries vary in size: each states its own
	const auto forEachCpuSet = [&](auto&& visit) {
		for (ULONG offset = 0; offset < length;)
		{
			const auto& info = *reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.data() + offset);
			if (info.Type == CpuSetInformation && info.CpuSet.Group == 0)
				visit(info.CpuSet);
			offset += info.Size;
		}
	};

	// A higher efficiency class is faster
	BYTE fastestClass = 0;
	forEachCpuSet([&](const auto& cpuSet) {
		if (cpuSet.EfficiencyClass > fastestClass)
			fastestClass = cpuSet.EfficiencyClass;
	});

	DWORD_PTR mask = 0;
	forEachCpuSet([&](const auto& cpuSet) {
		if ((cpuSet.EfficiencyClass == fastestClass) == (type == CoreType::Performance))
			mask |= DWORD_PTR{ 1 } << cpuSet.LogicalProcessorIndex;
	});

	// Never widened: a job object or the launcher may already restrict the process
	DWORD_PTR processMask = 0, systemMask = 0;
	if (!::GetProcessAffinityMask(process, &processMask, &systemMask))
		return 0;
	mask &= processMask;
	if (mask == 0 || !::SetProcessAffinityMask(process, mask))
		return 0;

	performance_cores_detail::warnIfCoreParkingAllowed(fastestClass > 0);
	return std::popcount(static_cast<uint64_t>(mask));
#else
	return 0;
#endif
}

// See pinToCores()
inline int pinToPerformanceCores()
{
	return pinToCores(CoreType::Performance);
}
