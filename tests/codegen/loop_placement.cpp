// How much the speed of the containers' loops depends on where their code starts within a cache line.
// Standalone, not part of the test program. The results are in container/performance.md, "Code placement of the hot loops".
//
// Every case is one function at 16 places, 4 bytes apart. Prints its time at each place, and the slowest place over the fastest.
//
// Requires Clang or GCC: MSVC has no inline assembly on x64. Build it in the root directory of the library:
//   clang++ -std=c++20 -O3 -DNDEBUG -falign-loops=1 -mllvm -inline-threshold=100000 -I. tests/codegen/loop_placement.cpp -o loop_placement
//   clang-cl /std:c++20 /EHsc /O2 /DNDEBUG /DWIN32_LEAN_AND_MEAN /DNOMINMAX /clang:-falign-loops=1 -mllvm -inline-threshold=100000 /I. tests\codegen\loop_placement.cpp
// GCC takes the first command without -mllvm -inline-threshold=100000.
// -falign-loops=1: by default, the compiler aligns loops to 16 bytes, which leaves only 4 of the places. A loop with ALIGN_LOOP still starts at a cache line.
// -inline-threshold: without it, Clang leaves the loops of erase_if() and insert_sorted() in functions of their own, which the padding does not move.
//
// Run: loop_placement [rounds, 200 by default], a few seconds. On Linux, pin it to one core with taskset.
#include "container/chunked_deque.hpp"
#include "container/flat_map.hpp"
#include "utility/performance_cores.hpp"
#include "utility/power_throttling.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <utility>
#include <vector>

// Everything is inlined into the function, so that its padding moves the loops of the container.
// Clang's flatten covers only the calls in the function itself: the calls inside them need -inline-threshold.
#define PLACED __attribute__((noinline, flatten, aligned(64)))

#if defined __aarch64__
#define NOPS(byteCount) __asm__ volatile(".rept %c0\n nop\n .endr" : : "i"((byteCount) / 4))
#else
#define NOPS(byteCount) __asm__ volatile(".nops %c0" : : "i"(byteCount))
#endif

namespace {

constexpr size_t placeCount = 16;
constexpr size_t elementCount = 1000;

volatile uint64_t sink;

template <int Padding>
__attribute__((always_inline)) inline void pad()
{
	// Without a side effect, the compiler can call the function at place 0 once and reuse the result for all runs
	__asm__ volatile("" : : : "memory");
	if constexpr (Padding != 0)
		NOPS(Padding);
}

struct payload64
{
	payload64() noexcept = default;
	explicit payload64(uint64_t v) noexcept : value{ v } {}

	uint64_t value = 0;
	uint64_t rest[7] = {};
};

[[nodiscard]] uint64_t valueOf(uint64_t item) noexcept { return item; }
[[nodiscard]] uint64_t valueOf(const payload64& item) noexcept { return item.value; }

[[nodiscard]] size_t scattered(size_t i) noexcept { return i * 2654435761u; }

template <typename T>
[[nodiscard]] chunked_deque<T> filledDeque(size_t count)
{
	chunked_deque<T> deque;
	for (size_t i = 0; i < count; ++i)
		deque.push_back(T{ static_cast<uint64_t>(i) });

	return deque;
}

template <typename T>
[[nodiscard]] chunked_deque<T> dequeWithRandomGaps(size_t count, unsigned keepOneIn, unsigned seed)
{
	chunked_deque<T> deque = filledDeque<T>(count);
	std::mt19937 rng{ seed };
	deque.remove_if([&](const T&) { return rng() % keepOneIn != 0; });
	return deque;
}

template <int Padding, typename T>
PLACED uint64_t sumByForEach(const chunked_deque<T>& deque)
{
	pad<Padding>();
	uint64_t sum = 0;
	deque.for_each([&sum](const T& item) { sum += valueOf(item); });
	return sum;
}

// A case: data() makes the argument, run() is measured at each place. A case that changes the argument gets a copy for every run.

template <typename T>
struct forEachWithoutGaps
{
	static constexpr bool changesData = false;
	static auto data() { return filledDeque<T>(elementCount); }
	template <int Padding> static uint64_t run(chunked_deque<T>& deque) { return sumByForEach<Padding>(deque); }
};

// The same container on every run: the CPU can learn how many elements each block has
template <typename T>
struct forEachWithGaps
{
	static constexpr bool changesData = false;
	static auto data() { return dequeWithRandomGaps<T>(elementCount, 4, 1); }
	template <int Padding> static uint64_t run(chunked_deque<T>& deque) { return sumByForEach<Padding>(deque); }
};

// Every block has the same number of elements: predictable without learning anything
struct forEachWithRegularGaps
{
	static constexpr bool changesData = false;

	static auto data()
	{
		auto deque = filledDeque<uint64_t>(elementCount);
		deque.remove_if([](uint64_t item) { return item % 4 != 0; });
		return deque;
	}

	template <int Padding> static uint64_t run(chunked_deque<uint64_t>& deque) { return sumByForEach<Padding>(deque); }
};

// Another container on every run, 8000 blocks in all: too many to learn
struct forEachWithFreshGaps
{
	static constexpr bool changesData = false;

	struct containers
	{
		std::vector<chunked_deque<uint64_t>> all;
		size_t next = 0;
	};

	static auto data()
	{
		containers result;
		for (unsigned seed = 0; seed < 512; ++seed)
			result.all.push_back(dequeWithRandomGaps<uint64_t>(elementCount, 4, seed));

		return result;
	}

	template <int Padding> static uint64_t run(containers& deques) { return sumByForEach<Padding>(deques.all[deques.next++ % deques.all.size()]); }
};

template <typename T>
struct removeNothing
{
	static constexpr bool changesData = false;
	static auto data() { return filledDeque<T>(elementCount); }

	template <int Padding>
	PLACED static uint64_t run(chunked_deque<T>& deque)
	{
		pad<Padding>();
		return deque.remove_if([](const T& item) { return valueOf(item) == ~uint64_t{ 0 }; });
	}
};

struct removeHalf
{
	static constexpr bool changesData = true;
	static auto data() { return filledDeque<uint64_t>(elementCount); }

	template <int Padding>
	PLACED static uint64_t run(chunked_deque<uint64_t>& deque)
	{
		pad<Padding>();
		return deque.remove_if([](uint64_t item) { return ((item * 0x9E3779B97F4A7C15u) >> 63) != 0; });
	}
};

// KeepOneIn == 1: a single gap, and full blocks to count
template <size_t Count, unsigned KeepOneIn>
struct readByIndex
{
	static constexpr bool changesData = false;

	static auto data()
	{
		auto deque = dequeWithRandomGaps<uint64_t>(Count, KeepOneIn, 1);
		deque.erase(deque.nth(deque.size() / 2));
		return deque;
	}

	template <int Padding>
	PLACED static uint64_t run(chunked_deque<uint64_t>& deque)
	{
		pad<Padding>();
		uint64_t sum = 0;
		for (size_t i = 0; i < 16; ++i)
			sum += deque[scattered(i) % deque.size()];

		return sum;
	}
};

using intMap = flat_map<int, int>;

[[nodiscard]] intMap filledMap(size_t count)
{
	intMap map;
	for (int i = 0; i < static_cast<int>(count); ++i)
		map.try_emplace(i * 3, i);

	return map;
}

template <size_t Count>
struct findInt
{
	static constexpr bool changesData = false;
	static auto data() { return filledMap(Count); }

	template <int Padding>
	PLACED static uint64_t run(intMap& map)
	{
		pad<Padding>();
		uint64_t sum = 0;
		for (size_t i = 0; i < 64; ++i)
			sum += static_cast<uint64_t>(map.find(static_cast<int>(scattered(i) % Count) * 3).value());

		return sum;
	}
};

struct lowerBoundInt
{
	static constexpr bool changesData = false;
	static auto data() { return filledMap(elementCount); }

	template <int Padding>
	PLACED static uint64_t run(intMap& map)
	{
		pad<Padding>();
		uint64_t sum = 0;
		for (size_t i = 0; i < 64; ++i)
			sum += static_cast<uint64_t>(map.lower_bound(static_cast<int>(scattered(i) % elementCount) * 3 + 1) - map.begin());

		return sum;
	}
};

struct findString
{
	static constexpr bool changesData = false;

	struct mapAndKeys
	{
		flat_map<std::string, int> map;
		std::vector<std::string> keys;
	};

	static auto data()
	{
		mapAndKeys result;
		for (size_t i = 0; i < 100; ++i)
		{
			result.keys.push_back(std::to_string(10'000'000 + scattered(i) % 1'000'000));
			result.map.try_emplace(result.keys.back(), static_cast<int>(i));
		}

		return result;
	}

	template <int Padding>
	PLACED static uint64_t run(mapAndKeys& strings)
	{
		pad<Padding>();
		uint64_t sum = 0;
		for (const std::string& key : strings.keys)
			sum += static_cast<uint64_t>(strings.map.find(key).value());

		return sum;
	}
};

struct eraseHalf
{
	static constexpr bool changesData = true;
	static auto data() { return filledMap(elementCount); }

	template <int Padding>
	PLACED static uint64_t run(intMap& map)
	{
		pad<Padding>();
		return erase_if(map, [](const auto& entry) { return ((static_cast<uint32_t>(entry.second) * 2654435761u) >> 31) != 0; });
	}
};

struct insertSorted
{
	static constexpr bool changesData = true;

	struct mapAndEntries
	{
		intMap map;
		std::vector<std::pair<int, int>> entries;
	};

	static auto data()
	{
		mapAndEntries result{ filledMap(elementCount), {} };
		for (int i = 0; i < static_cast<int>(elementCount); ++i)
			result.entries.emplace_back(i * 3 + 1, i);

		return result;
	}

	template <int Padding>
	PLACED static uint64_t run(mapAndEntries& target)
	{
		pad<Padding>();
		target.map.insert_sorted(target.entries.begin(), target.entries.end());
		return target.map.size();
	}
};

template <typename Case>
void measure(const char* name, int rounds)
{
	using clock = std::chrono::steady_clock;
	using data = decltype(Case::data());

	data original = Case::data();
	std::vector<data> copies;

	// Nanoseconds per run
	const auto timeOf = [&](uint64_t (*run)(data&), size_t runCount) {
		if constexpr (Case::changesData)
			copies.assign(runCount, original);

		const auto start = clock::now();
		for (size_t i = 0; i < runCount; ++i)
		{
			if constexpr (Case::changesData)
				sink = run(copies[i]);
			else
				sink = run(original);
		}

		return std::chrono::duration<double, std::nano>(clock::now() - start).count() / static_cast<double>(runCount);
	};

	const auto places = []<int... Place>(std::integer_sequence<int, Place...>) {
		return std::array<uint64_t (*)(data&), placeCount>{ &Case::template run<Place * 4>... };
	}(std::make_integer_sequence<int, static_cast<int>(placeCount)>{});

	// A sample takes tens of microseconds: far above the clock's step, 0.1 us on Windows
	const size_t runCount = static_cast<size_t>(std::clamp(50'000 / timeOf(places[0], 16), 1.0, 1024.0));

	std::array<double, placeCount> fastest;
	fastest.fill(1e12);
	for (int round = 0; round <= rounds; ++round)
	{
		for (size_t place = 0; place < placeCount; ++place)
		{
			const double time = timeOf(places[place], runCount);
			// Round 0 does not count: the runs that set runCount have trained the branch predictor for place 0 alone, and its copies get unused memory
			if (round != 0)
				fastest[place] = std::min(fastest[place], time);
		}
	}

	const auto [best, worst] = std::minmax_element(fastest.begin(), fastest.end());
	printf("%-42s %5.2f |", name, *worst / *best);
	for (const double time : fastest)
		printf(" %.4g", time);

	printf("\n");
}

}

int main(int argc, char* argv[])
{
	disablePowerThrottling();
	pinToPerformanceCores();

	const int rounds = argc > 1 ? std::max(1, atoi(argv[1])) : 200;
	printf("%-42s worst | ns per run at each place\n", "case");

	measure<forEachWithoutGaps<uint64_t>>("for_each, no gaps, uint64_t", rounds);
	measure<forEachWithoutGaps<payload64>>("for_each, no gaps, payload64", rounds);
	measure<forEachWithGaps<uint64_t>>("for_each, gaps, uint64_t", rounds);
	measure<forEachWithGaps<payload64>>("for_each, gaps, payload64", rounds);
	measure<forEachWithRegularGaps>("for_each, equal blocks with gaps, uint64_t", rounds);
	measure<forEachWithFreshGaps>("for_each, fresh gaps, uint64_t", rounds);
	measure<removeNothing<uint64_t>>("remove_if, no matches, uint64_t", rounds);
	measure<removeNothing<payload64>>("remove_if, no matches, payload64", rounds);
	measure<removeHalf>("remove_if, half, uint64_t", rounds);
	measure<readByIndex<100'000, 1>>("operator[], one gap, 100000", rounds);
	measure<readByIndex<100'000, 4>>("operator[], many gaps, 100000", rounds);
	measure<readByIndex<elementCount, 2>>("operator[], many gaps, 1000", rounds);
	measure<findInt<16>>("flat_map find, int, 16", rounds);
	measure<findInt<elementCount>>("flat_map find, int, 1000", rounds);
	measure<lowerBoundInt>("flat_map lower_bound, int, 1000", rounds);
	measure<findString>("flat_map find, string, 100", rounds);
	measure<eraseHalf>("flat_map erase_if, half, int, 1000", rounds);
	measure<insertSorted>("flat_map insert_sorted, int, 1000 each", rounds);
}
