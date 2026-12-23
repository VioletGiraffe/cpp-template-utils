#pragma once

#include "container/chunked_deque.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

// Call it before the benchmarks that allocate.
// For about the first 1500 fills of a process, the Windows heap returns the freed memory to the system and every fill faults it
// back in: the growth of a chunked_deque reads up to 3x slower. The large fills settle it for the containers of 1'000'000 elements.
inline void settleHeap()
{
#ifdef _WIN32
	[[maybe_unused]] static const bool settled = [] {
		const auto fillRepeatedly = [](int times, size_t elementCount) {
			for (int i = 0; i < times; ++i)
			{
				chunked_deque<std::array<uint64_t, 8>> container;
				for (size_t element = 0; element < elementCount; ++element)
					container.push_back({ element });
			}
		};

		fillRepeatedly(3'000, 10'000);
		fillRepeatedly(60, 1'000'000);
		return true;
	}();
#endif
}
