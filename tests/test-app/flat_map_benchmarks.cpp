#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "container/flat_map.hpp"
#include "settle_heap.hpp"

#include <algorithm>
#include <assert.h>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// flat_map and flat_set against the node-based standard containers, and against a plain vector searched from the front.
// Every case is tagged [!benchmark] only, for the reason given in chunked_deque_benchmarks.cpp.
//
// The entry types, the same for the key and the mapped value:
//   int      - moved with memmove, compared in one instruction
//   string39 - past every SSO buffer, and the first 31 characters are the same in every key, so a comparison reads the heap buffer
//
// Keys are in random order everywhere, except where a case says otherwise: the branches of a search are hard to predict.
// Random choices are made outside every measured region.
// Consecutive lookups don't depend on each other, so the CPU overlaps them: the figures are throughput, not the latency of one lookup.
//
// Three groups of cases:
//   "flat: ..."      - what the containers cost at each size, from 2 entries up: where flat_map is the right choice
//   "flat bulk: ..." - operations on many entries at once, and the insertion paths that only some element types take
//   "flat keys: ..." - lookups in a flat_map by the kinds of keys that take different searches, against std::lower_bound, with int values
//
// Run as `tests -# "[#flat_map_benchmarks]" --benchmark-samples 15 --benchmark-no-analysis -r fastest`.
// A figure is for a whole run of the case: divide by lookupCount, coldLookupCount or replacementCount, or by the size in the name.
//
// Measurements: container/performance.md.

namespace {

// Entries in no order, searched from the front
template <typename Key, typename Mapped>
class linear_map
{
public:
	using key_type = Key;
	using mapped_type = Mapped;
	using value_type = std::pair<Key, Mapped>;

	linear_map() = default;

	// Requires unique keys
	template <typename Iterator>
	linear_map(Iterator first, Iterator last) : _entries(first, last) {}

	[[nodiscard]] size_t size() const noexcept { return _entries.size(); }
	[[nodiscard]] auto begin() const noexcept { return _entries.begin(); }
	[[nodiscard]] auto end() const noexcept { return _entries.end(); }

	[[nodiscard]] auto find(const Key& key) const
	{
		return std::find_if(_entries.begin(), _entries.end(), [&key](const value_type& entry) { return entry.first == key; });
	}

	void try_emplace(const Key& key, const Mapped& value)
	{
		if (find(key) == end())
			_entries.emplace_back(key, value);
	}

	void erase(const Key& key)
	{
		const auto position = find(key);
		if (position == end())
			return;

		const auto index = static_cast<size_t>(position - begin());
		if (index + 1 != _entries.size())
			_entries[index] = std::move(_entries.back());
		_entries.pop_back();
	}

private:
	std::vector<value_type> _entries;
};

template <typename Container> constexpr bool isLinear = false;
template <typename Key, typename Mapped> constexpr bool isLinear<linear_map<Key, Mapped>> = true;

template <typename Container>
concept Map = requires { typename Container::mapped_type; };

template <typename Container>
concept Reservable = requires(Container& container) { container.reserve(size_t{ 1 }); };

template <typename Container> struct entryOf { using type = typename Container::key_type; };
template <Map Container> struct entryOf<Container> { using type = std::pair<typename Container::key_type, typename Container::mapped_type>; };

// Not value_type: its key is const in the node-based maps, and could not be moved from
template <typename Container> using Entry = typename entryOf<Container>::type;

// Not a standard comparator for flat_map: every search is std::lower_bound and one more comparison
struct by_comparator : std::less<> {};

template <typename Container> struct containerLabel;
template <typename Key, typename Mapped> struct containerLabel<flat_map<Key, Mapped>> { static constexpr const char* name = "flat_map"; };
template <typename Key, typename Mapped> struct containerLabel<flat_map<Key, Mapped, by_comparator>> { static constexpr const char* name = "std::lower_bound"; };
template <typename Key, typename Mapped> struct containerLabel<std::map<Key, Mapped>> { static constexpr const char* name = "std::map"; };
template <typename Key, typename Mapped> struct containerLabel<std::unordered_map<Key, Mapped>> { static constexpr const char* name = "std::unordered_map"; };
template <typename Key, typename Mapped> struct containerLabel<linear_map<Key, Mapped>> { static constexpr const char* name = "linear vector"; };
template <typename Key> struct containerLabel<flat_set<Key>> { static constexpr const char* name = "flat_set"; };
template <typename Key> struct containerLabel<std::set<Key>> { static constexpr const char* name = "std::set"; };

template <typename T> struct typeLabel;
template <> struct typeLabel<int> { static constexpr const char* name = "int"; };
template <> struct typeLabel<std::string> { static constexpr const char* name = "string39"; };

// The keys of the "flat keys" cases, besides int and std::string
struct oneNumber
{
	int value;
	auto operator<=>(const oneNumber&) const = default;
};

struct twoNumbers
{
	int high;
	int low;
	auto operator<=>(const twoNumbers&) const = default;
};

template <> struct typeLabel<oneNumber> { static constexpr const char* name = "struct of 1 int"; };
template <> struct typeLabel<twoNumbers> { static constexpr const char* name = "struct of 2 int"; };
template <> struct typeLabel<std::shared_ptr<const int>> { static constexpr const char* name = "shared_ptr"; };
template <> struct typeLabel<std::string_view> { static constexpr const char* name = "string_view39"; };

template <typename Container>
[[nodiscard]] std::string caseName(size_t elementCount)
{
	return std::string{ containerLabel<Container>::name } + ", " + typeLabel<typename Container::key_type>::name + ", " + std::to_string(elementCount);
}

constexpr size_t elementCounts[] = { 2, 4, 8, 16, 32, 64, 128, 256, 1'000, 10'000 };

// The cases that fill a container per run hold all of them at once: with few entries, that is tens of thousands of containers
// Every size is in elementCounts too, so that the cases of both groups can be compared
constexpr size_t bulkElementCounts[] = { 16, 128, 1'000, 10'000 };

// Filling a linear vector by insertions is O(n^2), at the cost of a key comparison per step
template <typename Container>
constexpr size_t maxElementCount = isLinear<Container> ? 1'000 : 10'000;

// Too many for the CPU to learn the branches of the whole sequence, at the larger sizes at least
constexpr size_t lookupCount = 8192;
constexpr size_t replacementCount = 1024;

// The entries of all containers together: 4 MB of int keys and values at the least, several times what an L2 cache holds
constexpr size_t coldEntryCount = 500'000;
constexpr size_t coldElementCounts[] = { 4, 16, 64 };
// Enough for one run to go through several times the L2 cache, so that the next run doesn't find its containers there
constexpr size_t coldLookupCount = 131'072;

// The 32-bit finalizer of MurmurHash3: a bijection, so different indices give different keys
[[nodiscard]] constexpr uint32_t scrambled(size_t index) noexcept
{
	auto value = static_cast<uint32_t>(index);
	value ^= value >> 16;
	value *= 0x85ebca6bu;
	value ^= value >> 13;
	value *= 0xc2b2ae35u;
	value ^= value >> 16;
	return value;
}

template <typename T> [[nodiscard]] T makeValue(size_t index);
template <> int makeValue<int>(size_t index) { return static_cast<int>(scrambled(index)); }
template <> std::string makeValue<std::string>(size_t index)
{
	std::string value = "application/settings/interface/";
	const uint32_t bits = scrambled(index);
	for (int shift = 28; shift >= 0; shift -= 4)
		value += "0123456789abcdef"[(bits >> shift) & 0xF];

	return value;
}

template <> oneNumber makeValue<oneNumber>(size_t index) { return { static_cast<int>(scrambled(index)) }; }
// 4096 values of high: in the largest maps, many comparisons go on to low
template <> twoNumbers makeValue<twoNumbers>(size_t index) { return { static_cast<int>(scrambled(index) >> 20), static_cast<int>(scrambled(index) & 0xFFFFF) }; }

// Without an owner, so that copying a key changes no reference count
template <> std::shared_ptr<const int> makeValue<std::shared_ptr<const int>>(size_t index)
{
	static const std::vector<int> pointees(32'768);
	assert(index < pointees.size());
	// The multiplier is odd and the size is a power of two, so different indices give different pointers
	return { std::shared_ptr<const int>{}, pointees.data() + index * 20'021 % pointees.size() };
}

// Views into strings that never move
template <> std::string_view makeValue<std::string_view>(size_t index)
{
	static std::deque<std::string> strings;
	while (strings.size() <= index)
		strings.push_back(makeValue<std::string>(strings.size()));

	return strings[index];
}

[[nodiscard]] uint64_t valueOf(int item) noexcept { return static_cast<uint64_t>(item); }
// back(), not size(): reads through to the heap buffer instead of the string object
[[nodiscard]] uint64_t valueOf(const std::string& item) noexcept { return static_cast<uint64_t>(item.back()); }

template <typename Container>
[[nodiscard]] Entry<Container> makeEntry(size_t index)
{
	if constexpr (Map<Container>)
		return { makeValue<typename Container::key_type>(index), makeValue<typename Container::mapped_type>(index) };
	else
		return makeValue<typename Container::key_type>(index);
}

template <typename Container>
[[nodiscard]] std::vector<Entry<Container>> makeEntries(size_t firstIndex, size_t count)
{
	std::vector<Entry<Container>> entries;
	entries.reserve(count);
	for (size_t i = 0; i < count; ++i)
		entries.push_back(makeEntry<Container>(firstIndex + i));

	return entries;
}

template <typename Key>
[[nodiscard]] std::vector<Key> makeKeys(size_t firstIndex, size_t count)
{
	std::vector<Key> keys;
	keys.reserve(count);
	for (size_t i = 0; i < count; ++i)
		keys.push_back(makeValue<Key>(firstIndex + i));

	return keys;
}

template <typename Container>
[[nodiscard]] Container makeContainer(const std::vector<Entry<Container>>& entries)
{
	return Container(entries.begin(), entries.end());
}

// The keys are the ones makeKeys(0, elementCount) returns
template <typename Container>
[[nodiscard]] Container makeContainer(size_t elementCount) { return makeContainer<Container>(makeEntries<Container>(0, elementCount)); }

[[nodiscard]] std::vector<uint32_t> randomIndices(size_t count, size_t pastHighest)
{
	std::mt19937 rng{ 20261223u };
	std::vector<uint32_t> indices(count);
	for (uint32_t& index : indices)
		index = static_cast<uint32_t>(rng() % pastHighest);

	return indices;
}

template <typename Container>
void insertCopied(Container& container, const Entry<Container>& entry)
{
	if constexpr (Map<Container>)
		container.try_emplace(entry.first, entry.second);
	else
		container.insert(entry);
}

template <typename Container>
void insertMovedIn(Container& container, Entry<Container>&& entry)
{
	if constexpr (Map<Container>)
		container.try_emplace(std::move(entry.first), std::move(entry.second));
	else
		container.insert(std::move(entry));
}

template <typename Container>
[[nodiscard]] uint64_t valueIfFound(const Container& container, const typename Container::key_type& key)
{
	const auto position = container.find(key);
	if (position == container.end())
		return 0;

	if constexpr (Map<Container>)
		return valueOf(position->second);
	else
		return valueOf(*position);
}

// Runs the driver's body for every size that the container takes part in
template <typename Container, typename Body>
void forEachElementCount(Body body)
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount <= maxElementCount<Container>)
			body(elementCount);
	}
}

template <typename Container, bool present>
void benchmarkFind()
{
	forEachElementCount<Container>([](size_t elementCount) {
		const auto container = makeContainer<Container>(elementCount);
		// Absent keys are spread over the same range as the present ones
		const auto keys = makeKeys<typename Container::key_type>(present ? 0 : elementCount, elementCount);
		const auto lookups = randomIndices(lookupCount, elementCount);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&] {
				uint64_t sum = 0;
				for (const uint32_t index : lookups)
					sum += valueIfFound(container, keys[index]);

				return sum;
			});
		};
	});
}

template <typename Container> void benchmarkFindPresent() { benchmarkFind<Container, true>(); }
template <typename Container> void benchmarkFindAbsent() { benchmarkFind<Container, false>(); }

// Every lookup goes to a random container, whose memory is mostly outside the L2 cache: small containers are usually many
// How much of it the L3 cache holds depends on the container's memory overhead: part of what this case measures
// Each container is filled in one go, so its nodes lie close together: the best case for the node-based ones
template <typename Container>
void benchmarkFindInOneOfMany()
{
	for (const size_t elementCount : coldElementCounts)
	{
		const size_t containerCount = coldEntryCount / elementCount;
		const auto entries = makeEntries<Container>(0, elementCount);
		std::vector<Container> containers;
		containers.reserve(containerCount);
		for (size_t i = 0; i < containerCount; ++i)
			containers.emplace_back(entries.begin(), entries.end());

		// All containers have the same keys, so the searched key itself is always in the cache
		const auto keys = makeKeys<typename Container::key_type>(0, elementCount);

		struct Lookup
		{
			uint32_t container;
			uint32_t key;
		};

		std::mt19937 rng{ 20261223u };
		std::vector<Lookup> lookups(coldLookupCount);
		for (Lookup& lookup : lookups)
		{
			lookup.container = static_cast<uint32_t>(rng() % containerCount);
			lookup.key = static_cast<uint32_t>(rng() % elementCount);
		}

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&] {
				uint64_t sum = 0;
				for (const Lookup& lookup : lookups)
					sum += valueIfFound(containers[lookup.container], keys[lookup.key]);

				return sum;
			});
		};
	}
}

// For a few entries, the figure includes Catch2's own cost of a run, which is not small next to the iteration
template <typename Container>
void benchmarkIteration()
{
	forEachElementCount<Container>([](size_t elementCount) {
		const auto container = makeContainer<Container>(elementCount);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&container] {
				uint64_t sum = 0;
				for (const auto& entry : container)
				{
					if constexpr (Map<Container>)
						sum += valueOf(entry.first) + valueOf(entry.second);
					else
						sum += valueOf(entry);
				}

				return sum;
			});
		};
	});
}

// Destruction is inside the measured region of the filling and the copying cases: a container of short life pays for both
template <typename Container>
void benchmarkFillByInsertions()
{
	forEachElementCount<Container>([](size_t elementCount) {
		const auto entries = makeEntries<Container>(0, elementCount);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&entries] {
				Container container;
				for (const auto& entry : entries)
					insertCopied(container, entry);

				return container.size();
			});
		};
	});
}

template <typename Container>
void benchmarkFillFromRange()
{
	forEachElementCount<Container>([](size_t elementCount) {
		const auto entries = makeEntries<Container>(0, elementCount);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&entries] { return makeContainer<Container>(entries).size(); });
		};
	});
}

template <typename Container>
void benchmarkCopyConstruction()
{
	forEachElementCount<Container>([](size_t elementCount) {
		const auto container = makeContainer<Container>(elementCount);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&container] {
				const Container copy = container;
				return copy.size();
			});
		};
	});
}

// Steady state: every step erases a random entry and inserts it again
template <typename Container>
void benchmarkReplacement()
{
	forEachElementCount<Container>([](size_t elementCount) {
		auto container = makeContainer<Container>(elementCount);
		const auto entries = makeEntries<Container>(0, elementCount);
		const auto keys = makeKeys<typename Container::key_type>(0, elementCount);
		const auto replacements = randomIndices(replacementCount, elementCount);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&] {
				for (const uint32_t index : replacements)
				{
					container.erase(keys[index]);
					insertCopied(container, entries[index]);
				}

				return container.size();
			});
		};
	});
}

// One prepared object per run, outside the measured region: the cases using it consume the object
template <typename T>
[[nodiscard]] std::vector<T> copyPerRun(const Catch::Benchmark::Chronometer& meter, const T& original)
{
	return std::vector<T>(static_cast<size_t>(meter.runs()), original);
}

// For the element types that a move makes cheaper: compare with the rows of the case that copies the entries
template <typename Container>
void benchmarkFillByMovingIn()
{
	for (const size_t elementCount : bulkElementCounts)
	{
		const auto entries = makeEntries<Container>(0, elementCount);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			auto entriesPerRun = copyPerRun(meter, entries);

			meter.measure([&entriesPerRun](int run) {
				Container container;
				for (auto& entry : entriesPerRun[static_cast<size_t>(run)])
					insertMovedIn(container, std::move(entry));

				return container.size();
			});
		};
	}
}

// A quarter as many entries as the container has, in random order: the existing entries have to make room for them
template <typename Container>
void benchmarkRangeIntoFilled()
{
	for (const size_t elementCount : bulkElementCounts)
	{
		const auto original = makeContainer<Container>(elementCount);
		const auto added = makeEntries<Container>(elementCount, elementCount / 4);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			auto containers = copyPerRun(meter, original);

			meter.measure([&containers, &added](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				container.insert(added.begin(), added.end());
				return container.size();
			});
		};
	}
}

template <typename Container, auto makePredicate>
void benchmarkEraseIf()
{
	for (const size_t elementCount : bulkElementCounts)
	{
		const auto original = makeContainer<Container>(elementCount);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			auto containers = copyPerRun(meter, original);

			meter.measure([&containers](int run) {
				return erase_if(containers[static_cast<size_t>(run)], makePredicate());
			});
		};
	}
}

// Every run erases the same entries, so the CPU may learn which ones, at the smaller sizes
[[nodiscard]] auto keyIsOdd()
{
	return [](const auto& entry) {
		// The lowest bit of a key is random
		if constexpr (requires { entry.first; })
			return (valueOf(entry.first) & 1) != 0;
		else
			return (valueOf(entry) & 1) != 0;
	};
}

// A regular pattern, which the CPU predicts
[[nodiscard]] auto everyEighth()
{
	return [position = size_t{ 0 }](const auto&) mutable { return position++ % 8 == 0; };
}

template <typename Container> void benchmarkEraseRandomHalf() { benchmarkEraseIf<Container, keyIsOdd>(); }
template <typename Container> void benchmarkEraseEveryEighth() { benchmarkEraseIf<Container, everyEighth>(); }

template <typename Container>
[[nodiscard]] std::vector<Entry<Container>> makeSortedEntries(size_t count)
{
	auto entries = makeEntries<Container>(0, count);
	std::sort(entries.begin(), entries.end()); // The keys are unique, so the mapped values are never compared
	return entries;
}

// The container grows from empty by ranges of ten entries, each past the last key
template <typename Container>
void benchmarkSmallRangesAtEnd()
{
	static constexpr size_t rangeSize = 10;

	for (const size_t elementCount : bulkElementCounts)
	{
		const auto entries = makeSortedEntries<Container>(elementCount);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&entries] {
				Container container;
				for (size_t start = 0; start < entries.size(); start += rangeSize)
				{
					const auto first = entries.begin() + static_cast<std::ptrdiff_t>(start);
					container.insert(first, first + static_cast<std::ptrdiff_t>(std::min(rangeSize, entries.size() - start)));
				}

				return container.size();
			});
		};
	}
}

// The container has capacity reserved for everything, times capacityFactor. Each round merges a container of eight entries into it, then inserts an entry
// at the end, which reallocates if the merge has lost the reserved capacity.
template <typename Container, size_t capacityFactor>
void benchmarkMerges()
{
	constexpr size_t roundCount = 8;
	constexpr size_t mergedSize = 8;

	for (const size_t elementCount : bulkElementCounts)
	{
		const size_t totalCount = elementCount + roundCount * (mergedSize + 1);

		// First the container's own entries, then the ones to merge, both in random order, then the ones past all other keys
		auto entries = makeSortedEntries<Container>(totalCount);
		const auto appendedBegin = entries.end() - static_cast<std::ptrdiff_t>(roundCount);
		std::shuffle(entries.begin(), appendedBegin, std::mt19937{ 20261223u });
		const auto mergedBegin = entries.begin() + static_cast<std::ptrdiff_t>(elementCount);

		std::vector<Container> mergedOriginals;
		for (size_t round = 0; round < roundCount; ++round)
		{
			const auto first = mergedBegin + static_cast<std::ptrdiff_t>(round * mergedSize);
			mergedOriginals.emplace_back(first, first + static_cast<std::ptrdiff_t>(mergedSize));
		}

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			// Not copyPerRun: a copy would not have the reserved capacity
			std::vector<Container> containers(static_cast<size_t>(meter.runs()));
			for (Container& container : containers)
			{
				if constexpr (Reservable<Container>)
					container.reserve(totalCount * capacityFactor);
				container.insert(entries.begin(), mergedBegin);
			}
			auto mergedPerRun = copyPerRun(meter, mergedOriginals);

			meter.measure([&](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				auto appended = appendedBegin;
				for (Container& merged : mergedPerRun[static_cast<size_t>(run)])
				{
					container.merge(std::move(merged));
					insertCopied(container, *appended++);
				}

				return container.size();
			});
		};
	}
}

template <typename Container> void benchmarkMergesIntoReserved() { benchmarkMerges<Container, 1>(); }
// Shows what it costs that a merge allocates the reserved capacity again
template <typename Container> void benchmarkMergesIntoHuge() { benchmarkMerges<Container, 100>(); }

enum class MergedKeys { New, NewWithSpareCapacity, Present };

// The merged container is as large as the other one. New keys: each belongs between two existing ones.
template <typename Container, MergedKeys mergedKeys>
void benchmarkMergeOfEqualSize()
{
	for (const size_t elementCount : bulkElementCounts)
	{
		const auto sortedEntries = makeSortedEntries<Container>(2 * elementCount);
		std::vector<Entry<Container>> existing;
		std::vector<Entry<Container>> other;
		for (size_t i = 0; i < sortedEntries.size(); i += 2)
		{
			existing.push_back(sortedEntries[i]);
			other.push_back(sortedEntries[mergedKeys == MergedKeys::Present ? i : i + 1]);
		}
		const auto original = makeContainer<Container>(existing);
		const auto mergedOriginal = makeContainer<Container>(other);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			auto containers = copyPerRun(meter, original);
			auto mergedPerRun = copyPerRun(meter, mergedOriginal);
			if constexpr (mergedKeys == MergedKeys::NewWithSpareCapacity && Reservable<Container>)
			{
				for (Container& container : containers)
					container.reserve(2 * elementCount);
			}

			meter.measure([&](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				container.merge(std::move(mergedPerRun[static_cast<size_t>(run)]));
				return container.size();
			});
		};
	}
}

template <typename Container> void benchmarkMergeNew() { benchmarkMergeOfEqualSize<Container, MergedKeys::New>(); }
template <typename Container> void benchmarkMergeNewReserved() { benchmarkMergeOfEqualSize<Container, MergedKeys::NewWithSpareCapacity>(); }
template <typename Container> void benchmarkMergePresent() { benchmarkMergeOfEqualSize<Container, MergedKeys::Present>(); }

// Reading an element of this range builds the entry anew every time
template <typename Container>
void benchmarkComputedRange()
{
	for (const size_t elementCount : bulkElementCounts)
	{
		// Not size_t indices: the distance between them is a 128-bit integer class under MSVC
		const auto entries = std::views::iota(uint32_t{ 0 }, static_cast<uint32_t>(elementCount)) | std::views::transform(&makeEntry<Container>);

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&entries] {
				Container container;
				container.insert(entries.begin(), entries.end());
				return container.size();
			});
		};
	}
}

}

// The containers of a case, for one element type
#define FLAT_AND_TREE_MAPS(driver, T) driver<flat_map<T, T>>(); driver<std::map<T, T>>()
#define MAPS(driver, T) FLAT_AND_TREE_MAPS(driver, T); driver<std::unordered_map<T, T>>()
#define MAPS_AND_LINEAR(driver, T) MAPS(driver, T); driver<linear_map<T, T>>()
#define SETS(driver, T) driver<flat_set<T>>(); driver<std::set<T>>()

#define RUN_FOR_EVERY_TYPE(containers, driver) \
	settleHeap(); \
	containers(driver, int); \
	containers(driver, std::string)

TEST_CASE("Benchmark - flat: find a present key", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS_AND_LINEAR, benchmarkFindPresent);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkFindPresent);
}

TEST_CASE("Benchmark - flat: find an absent key", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS_AND_LINEAR, benchmarkFindAbsent);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkFindAbsent);
}

TEST_CASE("Benchmark - flat: find in one of many", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS_AND_LINEAR, benchmarkFindInOneOfMany);
}

#define SEARCHES(driver, Key) driver<flat_map<Key, int, by_comparator>>(); driver<flat_map<Key, int>>()
#define RUN_FOR_EVERY_KEY(driver) \
	settleHeap(); \
	SEARCHES(driver, int); \
	SEARCHES(driver, oneNumber); \
	SEARCHES(driver, twoNumbers); \
	SEARCHES(driver, std::shared_ptr<const int>); \
	SEARCHES(driver, std::string_view); \
	SEARCHES(driver, std::string)

TEST_CASE("Benchmark - flat keys: find a present key", "[!benchmark]")
{
	RUN_FOR_EVERY_KEY(benchmarkFindPresent);
}

TEST_CASE("Benchmark - flat keys: find an absent key", "[!benchmark]")
{
	RUN_FOR_EVERY_KEY(benchmarkFindAbsent);
}

TEST_CASE("Benchmark - flat: iteration", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS_AND_LINEAR, benchmarkIteration);
}

TEST_CASE("Benchmark - flat: fill by insertions", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS_AND_LINEAR, benchmarkFillByInsertions);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkFillByInsertions);
}

// Not the linear vector: it does not look for duplicates in a range
TEST_CASE("Benchmark - flat: fill from a range", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS, benchmarkFillFromRange);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkFillFromRange);
}

TEST_CASE("Benchmark - flat: erase and insert", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS_AND_LINEAR, benchmarkReplacement);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkReplacement);
}

TEST_CASE("Benchmark - flat: copy construction", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS_AND_LINEAR, benchmarkCopyConstruction);
}

TEST_CASE("Benchmark - flat bulk: fill by moving in", "[!benchmark]")
{
	settleHeap();
	MAPS(benchmarkFillByMovingIn, std::string);
	SETS(benchmarkFillByMovingIn, std::string);
}

TEST_CASE("Benchmark - flat bulk: random range into filled", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS, benchmarkRangeIntoFilled);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkRangeIntoFilled);
}

TEST_CASE("Benchmark - flat bulk: erase_if random half", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS, benchmarkEraseRandomHalf);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkEraseRandomHalf);
}

TEST_CASE("Benchmark - flat bulk: erase_if every 8th", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(MAPS, benchmarkEraseEveryEighth);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkEraseEveryEighth);
}

TEST_CASE("Benchmark - flat bulk: small ranges at the end", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(FLAT_AND_TREE_MAPS, benchmarkSmallRangesAtEnd);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkSmallRangesAtEnd);
}

TEST_CASE("Benchmark - flat bulk: merges into reserved", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(FLAT_AND_TREE_MAPS, benchmarkMergesIntoReserved);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkMergesIntoReserved);
}

TEST_CASE("Benchmark - flat bulk: merges into 100x reserved", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(FLAT_AND_TREE_MAPS, benchmarkMergesIntoHuge);
}

TEST_CASE("Benchmark - flat bulk: merge as many new keys", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(FLAT_AND_TREE_MAPS, benchmarkMergeNew);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkMergeNew);
}

TEST_CASE("Benchmark - flat bulk: merge as many new keys into reserved", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(FLAT_AND_TREE_MAPS, benchmarkMergeNewReserved);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkMergeNewReserved);
}

TEST_CASE("Benchmark - flat bulk: merge the same keys", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(FLAT_AND_TREE_MAPS, benchmarkMergePresent);
	RUN_FOR_EVERY_TYPE(SETS, benchmarkMergePresent);
}

// Not the sets: flat_set reads every element of a range once
TEST_CASE("Benchmark - flat bulk: computed range", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(FLAT_AND_TREE_MAPS, benchmarkComputedRange);
}
