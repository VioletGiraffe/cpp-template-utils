#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "container/chunked_deque.hpp"
#include "settle_heap.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <iterator>
#include <random>
#include <string>
#include <utility>
#include <vector>

// chunked_deque against std::deque, and against std::vector where its interface fits the case.
// Every case is tagged [!benchmark], which Catch2 treats as hidden: the binary with no arguments runs the tests only,
// `tests "[!benchmark]"` runs these.
// [!benchmark] is their only tag: a spec naming any tag of a hidden case runs that case.
//
// The element types. MSVC's std::deque derives its block size from sizeof(T) and drops to a single element per heap block
// above 8 bytes:
//   uint64_t  - two elements per block, the least bad of the four for std::deque
//   payload64 - one block per element, and 64 bytes to move on every shift
//   string100 - one block per element, plus an allocation inside the element; cheap to move
//   function  - one block per element; a std::function with its target stored inline, so a move is an indirect call under MSVC and libc++
// libstdc++'s std::deque holds 512-byte nodes instead, which makes it a far stronger opponent for the small types.
//
// Random positions are drawn outside every measured region: these cases measure the container, not the RNG.
//
// Run as `tests -# "[#chunked_deque_benchmarks]" --benchmark-samples 15 --benchmark-no-analysis -r fastest`: about 80 seconds.
// The warmup time defaults to 1 ms, see main.cpp.
//
// Measurements and open leads: container/performance.md.

namespace {

// 64 bytes: past the threshold where MSVC's std::deque holds one element per heap block.
struct payload64
{
	payload64() noexcept = default;
	explicit payload64(uint64_t v) noexcept : value{ v } {}

	uint64_t value = 0;
	uint64_t rest[7] = {};
};

static_assert(sizeof(payload64) == 64);

// 100 characters: past every SSO buffer, so each element owns a heap allocation.
constexpr char longStringLiteral[] =
	"0123456789" "0123456789" "0123456789" "0123456789" "0123456789"
	"0123456789" "0123456789" "0123456789" "0123456789" "0123456789";

static_assert(sizeof(longStringLiteral) == 101);

[[nodiscard]] uint64_t valueOf(uint64_t item) noexcept { return item; }
[[nodiscard]] uint64_t valueOf(const payload64& item) noexcept { return item.value; }
// back(), not size(): reads through to the heap buffer instead of the string object.
[[nodiscard]] uint64_t valueOf(const std::string& item) noexcept { return static_cast<uint64_t>(item.back()); }

using function = std::function<uint64_t()>;
[[nodiscard]] uint64_t valueOf(const function& item) { return item(); }

template <typename T> [[nodiscard]] T makeValue(size_t i);
template <> uint64_t makeValue<uint64_t>(size_t i) { return static_cast<uint64_t>(i); }
template <> payload64 makeValue<payload64>(size_t i) { return payload64{ static_cast<uint64_t>(i) }; }
template <> std::string makeValue<std::string>(size_t) { return std::string{ longStringLiteral }; }
// 8 bytes of capture: stored inline by every standard library
template <> function makeValue<function>(size_t i) { return [value = static_cast<uint64_t>(i)] { return value; }; }

template <typename T> struct typeLabel;
template <> struct typeLabel<uint64_t> { static constexpr const char* name = "uint64_t"; };
template <> struct typeLabel<payload64> { static constexpr const char* name = "payload64"; };
template <> struct typeLabel<std::string> { static constexpr const char* name = "string100"; };
template <> struct typeLabel<function> { static constexpr const char* name = "function"; };

template <typename Container> struct containerLabel;
template <typename T, size_t BlockSize> struct containerLabel<chunked_deque<T, BlockSize>> { static constexpr const char* name = "chunked_deque"; };
template <typename T, typename Allocator> struct containerLabel<std::deque<T, Allocator>> { static constexpr const char* name = "std::deque"; };
template <typename T, typename Allocator> struct containerLabel<std::vector<T, Allocator>> { static constexpr const char* name = "std::vector"; };

constexpr size_t elementCounts[] = { 1, 4, 16, 50, 500, 1'000, 10'000, 100'000, 1'000'000 };

template <typename Container> constexpr bool isChunkedDeque = false;
template <typename T, size_t BlockSize> constexpr bool isChunkedDeque<chunked_deque<T, BlockSize>> = true;

template <typename Container> constexpr bool isStdDeque = false;
template <typename T, typename Allocator> constexpr bool isStdDeque<std::deque<T, Allocator>> = true;

// Ceilings, per case and per container: only std::deque needs most of them, because it holds a heap block per
// element for the types over 8 bytes where chunked_deque allocates per block.
// Traversal and indexed read take none - they only read, and 1'000'000 is where they are worth seeing.

// Growth and the FIFO cycles.
template <typename Container>
constexpr size_t maxElementCountForPerElementWork = isStdDeque<Container> ? 100'000 : 1'000'000;

// Copy construction: every container copies each element, and a string100 copy is an allocation of its own, so
// the ceiling is the cost of the case rather than of the container.
constexpr size_t maxElementCountForCopy = 100'000;

// An insertion or erasure at a position is O(n) on every side: std::deque shifts the shorter side, std::vector the tail,
// chunked_deque counts through the blocks or walks to the position.
constexpr size_t maxElementCountForPositionedWork = 100'000;

// A pass erasing one element at a time is linear on chunked_deque, O(n^2) on the others.
template <typename Container>
constexpr size_t maxElementCountForErasePass = isChunkedDeque<Container> ? 1'000'000 : 10'000;

// Doubling by insertions is O(n^2) on every side; chunked_deque's step is a block, the others' an element.
template <typename Container>
constexpr size_t maxElementCountForDoubling = isChunkedDeque<Container> ? 10'000 : 1'000;

// remove_if: every run needs a freshly filled container, and the fill takes far longer than the pass.
constexpr size_t maxElementCountForRemoveIf = 100'000;

// A floor for the cases that fill a container per run: the shorter a run, the more of them Catch2 makes, and each container holds
// a block of its own, 4 KB for payload64.
constexpr size_t minElementCountForContainerPerRun = 16;

// Few enough that a positioned case leaves the container near the size it is named for.
[[nodiscard]] size_t positionedOperationCount(size_t elementCount) noexcept
{
	return std::min<size_t>(64, (elementCount + 1) / 2);
}

template <typename Container>
void fill(Container& container, size_t elementCount)
{
	for (size_t i = 0; i < elementCount; ++i)
		container.push_back(makeValue<typename Container::value_type>(i));
}

// Fills one container per run of the measured lambda, outside the measured region: the cases using it change the
// container, so every run must start from a fresh one.
// Holds every run's container at once: while estimating, Catch2 sets as many runs as fit in the warmup time.
template <typename Container>
[[nodiscard]] std::vector<Container> filledContainerPerRun(const Catch::Benchmark::Chronometer& meter, size_t elementCount)
{
	std::vector<Container> containers(static_cast<size_t>(meter.runs()));
	for (Container& container : containers)
		fill(container, elementCount);

	return containers;
}

template <typename Container, typename Pred>
void removeIf(Container& container, Pred pred)
{
	if constexpr (isChunkedDeque<Container>)
		container.remove_if(pred);
	else
		std::erase_if(container, pred);
}

[[nodiscard]] std::vector<size_t> randomPositions(size_t count, size_t lowest, size_t pastHighest)
{
	std::mt19937 rng{ 20260829u };
	std::vector<size_t> positions(count);
	for (size_t& position : positions)
		position = lowest + static_cast<size_t>(rng() % (pastHighest - lowest));

	return positions;
}

template <typename Container>
[[nodiscard]] std::string caseName(size_t elementCount)
{
	return std::string{ containerLabel<Container>::name } + ", " + typeLabel<typename Container::value_type>::name
		+ ", " + std::to_string(elementCount);
}

// chunked_deque<payload64>, 1'000'000 still varies 2x between passes, also with the heap settled.
// Destruction is inside the measured region: every container pays it, and for the types that allocate per
// element it is the other half of what this case exists to show.
template <typename Container>
void benchmarkGrowthBack()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount > maxElementCountForPerElementWork<Container>)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([elementCount] {
				Container container;
				fill(container, elementCount);
				return container.size();
			});
		};
	}
}

template <typename Container>
void benchmarkGrowthFront()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount > maxElementCountForPerElementWork<Container>)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			using T = typename Container::value_type;

			meter.measure([elementCount] {
				Container container;
				for (size_t i = 0; i < elementCount; ++i)
					container.push_front(makeValue<T>(i));

				return container.size();
			});
		};
	}
}

// Steady state: the container ends every run at the size it started, so all samples measure the same work.
template <typename Container>
void benchmarkFifoBack()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount > maxElementCountForPerElementWork<Container>)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			using T = typename Container::value_type;

			Container container;
			fill(container, elementCount);

			meter.measure([&container, elementCount] {
				for (size_t i = 0; i < elementCount; ++i)
				{
					container.push_back(makeValue<T>(i));
					container.pop_front();
				}

				return container.size();
			});
		};
	}
}

template <typename Container>
void benchmarkFifoFront()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount > maxElementCountForPerElementWork<Container>)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			using T = typename Container::value_type;

			Container container;
			fill(container, elementCount);

			meter.measure([&container, elementCount] {
				for (size_t i = 0; i < elementCount; ++i)
				{
					container.push_front(makeValue<T>(i));
					container.pop_back();
				}

				return container.size();
			});
		};
	}
}

template <typename Container>
[[nodiscard]] uint64_t sumByIterating(const Container& container)
{
	uint64_t sum = 0;
	for (const auto& item : container)
		sum += valueOf(item);

	return sum;
}

template <typename Container>
[[nodiscard]] uint64_t sumByForEach(const Container& container)
{
	uint64_t sum = 0;
	container.for_each([&sum](const auto& item) { sum += valueOf(item); });
	return sum;
}

template <typename Container, auto sumOf>
void benchmarkSum()
{
	for (const size_t elementCount : elementCounts)
	{
		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			Container container;
			fill(container, elementCount);

			meter.measure([&container] { return sumOf(container); });
		};
	}
}

// The label is the size before three quarters of the elements are removed at random: chunked_deque steps over the gaps,
// the others close them.
template <typename Container, auto sumOf>
void benchmarkSparseSum()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < 16) // The removal can leave fewer without any element
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			Container container;
			fill(container, elementCount);
			std::mt19937 rng{ 20260829u };
			removeIf(container, [&rng](const auto&) { return rng() % 4 != 0; });

			meter.measure([&container] { return sumOf(container); });
		};
	}
}

template <typename Container> void benchmarkTraversal() { benchmarkSum<Container, sumByIterating<Container>>(); }
template <typename Container> void benchmarkForEach() { benchmarkSum<Container, sumByForEach<Container>>(); }
template <typename Container> void benchmarkSparseTraversal() { benchmarkSparseSum<Container, sumByIterating<Container>>(); }
template <typename Container> void benchmarkSparseForEach() { benchmarkSparseSum<Container, sumByForEach<Container>>(); }

// A queue filled in one burst and drained in another. The container outlives the runs, so a fill reuses what the drain left allocated.
template <typename Container>
void benchmarkFillThenDrain()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount > maxElementCountForPerElementWork<Container>)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			Container container;

			meter.measure([&container, elementCount] {
				fill(container, elementCount);
				uint64_t sum = 0;
				while (!container.empty())
				{
					sum += valueOf(container.front());
					container.pop_front();
				}

				return sum;
			});
		};
	}
}

// storage_for keeps each copy alive past the measured region, so its destruction is not timed.
template <typename Container>
void benchmarkCopyConstruction()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount > maxElementCountForCopy)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			Container source;
			fill(source, elementCount);
			std::vector<Catch::Benchmark::storage_for<Container>> copies(static_cast<size_t>(meter.runs()));

			meter.measure([&source, &copies](int run) { copies[static_cast<size_t>(run)].construct(source); });
		};
	}
}

template <typename Container>
[[nodiscard]] auto iteratorAt(const Container& container, size_t index)
{
	if constexpr (isChunkedDeque<Container>)
		return container.nth(index);
	else
		return container.cbegin() + static_cast<ptrdiff_t>(index);
}

// WithGaps erases one element from the middle: chunked_deque then counts live elements through the blocks to reach an index.
template <typename Container, bool WithGaps>
void benchmarkIndexedRead()
{
	for (const size_t elementCount : elementCounts)
	{
		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			Container container;
			fill(container, elementCount);
			if constexpr (WithGaps)
			{
				container.push_back(makeValue<typename Container::value_type>(elementCount));
				container.erase(iteratorAt(container, (elementCount + 1) / 2));
			}
			const std::vector<size_t> positions = randomPositions(positionedOperationCount(elementCount), 0, elementCount);

			meter.measure([&container, &positions] {
				uint64_t sum = 0;
				for (const size_t position : positions)
					sum += valueOf(container[position]);

				return sum;
			});
		};
	}
}

template <typename Container> void benchmarkRandomIndexedRead() { benchmarkIndexedRead<Container, false>(); }
template <typename Container> void benchmarkIndexedReadWithGaps() { benchmarkIndexedRead<Container, true>(); }

template <typename Container>
[[nodiscard]] auto iteratorByWalkTo(const Container& container, size_t index)
{
	return std::next(container.cbegin(), static_cast<ptrdiff_t>(index));
}

// Positions exclude the front and the end: those are push_front and push_back, measured on their own.
template <typename Container, auto iteratorTo>
void benchmarkInsert()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < minElementCountForContainerPerRun || elementCount > maxElementCountForPositionedWork)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			using T = typename Container::value_type;

			const std::vector<size_t> positions = randomPositions(positionedOperationCount(elementCount), 1, elementCount);
			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&positions, &containers](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				for (const size_t position : positions)
					container.insert(iteratorTo(container, position), makeValue<T>(position));

				return container.size();
			});
		};
	}
}

// As many insertions as the container holds elements. Unlike the few of the case above, they show how insertions slow down the later ones.
template <typename Container>
void benchmarkDoublingByInserts()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < minElementCountForContainerPerRun || elementCount > maxElementCountForDoubling<Container>)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			using T = typename Container::value_type;

			const std::vector<size_t> positions = randomPositions(elementCount, 1, elementCount);
			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&positions, &containers](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				for (const size_t position : positions)
					container.insert(iteratorAt(container, position), makeValue<T>(position));

				return container.size();
			});
		};
	}
}

template <typename Container, auto iteratorTo>
void benchmarkErase()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < minElementCountForContainerPerRun || elementCount > maxElementCountForPositionedWork)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			const std::vector<size_t> positions = randomPositions(positionedOperationCount(elementCount), 0, elementCount);
			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&positions, &containers](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				// The container shrinks as it goes, so a drawn position is folded into the current size.
				for (const size_t position : positions)
					container.erase(iteratorTo(container, position % container.size()));

				return container.size();
			});
		};
	}
}

template <typename Container> void benchmarkInsertAtIndex() { benchmarkInsert<Container, iteratorAt<Container>>(); }
template <typename Container> void benchmarkEraseAtIndex() { benchmarkErase<Container, iteratorAt<Container>>(); }
template <typename Container> void benchmarkInsertAfterWalk() { benchmarkInsert<Container, iteratorByWalkTo<Container>>(); }
template <typename Container> void benchmarkEraseAfterWalk() { benchmarkErase<Container, iteratorByWalkTo<Container>>(); }

template <typename Container>
void benchmarkEraseEveryEighth()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < minElementCountForContainerPerRun || elementCount > maxElementCountForErasePass<Container>)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&containers](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				size_t index = 0;
				for (auto it = container.begin(); it != container.end(); ++index)
				{
					if (index % 8 == 0)
						it = container.erase(it);
					else
						++it;
				}

				return container.size();
			});
		};
	}
}

template <typename Container>
void benchmarkDrainByErase()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < minElementCountForContainerPerRun || elementCount > maxElementCountForPositionedWork)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&containers](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				while (!container.empty())
					container.erase(container.begin());

				return container.size();
			});
		};
	}
}

// matchesFor(elementCount) returns the predicate over element indexes; it is called outside the measured region.
template <typename Container, auto matchesFor>
void benchmarkRemoveIf()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < minElementCountForContainerPerRun || elementCount > maxElementCountForRemoveIf)
			continue;

		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);
			const auto matches = matchesFor(elementCount);

			meter.measure([&containers, &matches](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				size_t index = 0;
				removeIf(container, [&index, &matches](const auto&) { return matches(index++); });
				return container.size();
			});
		};
	}
}

[[nodiscard]] auto everyEighth(size_t /*elementCount*/)
{
	return [](size_t index) { return index % 8 == 0; };
}

// Every run repeats the same flags, which the CPU presumably learns up to 1'000 elements: a branch on them costs time from 10'000 up.
[[nodiscard]] auto randomHalf(size_t elementCount)
{
	std::mt19937 rng{ 20260829u };
	std::vector<uint8_t> flags(elementCount);
	for (uint8_t& flag : flags)
		flag = static_cast<uint8_t>(rng() & 1);

	return [flags = std::move(flags)](size_t index) { return flags[index] != 0; };
}

// The idiomatic form of the pass above
template <typename Container> void benchmarkRemoveIfEveryEighth() { benchmarkRemoveIf<Container, everyEighth>(); }
template <typename Container> void benchmarkRemoveIfRandomHalf() { benchmarkRemoveIf<Container, randomHalf>(); }

}

// The containers of a case, for one element type
#define CHUNKED_DEQUE(driver, T) driver<chunked_deque<T>>()
#define DEQUES(driver, T) driver<chunked_deque<T>>(); driver<std::deque<T>>()
#define DEQUES_AND_VECTOR(driver, T) DEQUES(driver, T); driver<std::vector<T>>()

// The set of element types lives here alone, so a fifth type is one line rather than one per case.
#define RUN_FOR_EVERY_TYPE(containers, driver) \
	settleHeap(); \
	containers(driver, uint64_t); \
	containers(driver, payload64); \
	containers(driver, std::string); \
	containers(driver, function)

TEST_CASE("Benchmark - push_back growth", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkGrowthBack);
}

TEST_CASE("Benchmark - push_front growth", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES, benchmarkGrowthFront);
}

TEST_CASE("Benchmark - push_back + pop_front", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES, benchmarkFifoBack);
}

TEST_CASE("Benchmark - push_front + pop_back", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES, benchmarkFifoFront);
}

TEST_CASE("Benchmark - fill then drain", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES, benchmarkFillThenDrain);
}

TEST_CASE("Benchmark - traversal from begin to end", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkTraversal);
}

TEST_CASE("Benchmark - traversal with gaps", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkSparseTraversal);
}

// chunked_deque alone: the other containers have no for_each, compare with their rows of the two cases above
TEST_CASE("Benchmark - for_each", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(CHUNKED_DEQUE, benchmarkForEach);
}

TEST_CASE("Benchmark - for_each with gaps", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(CHUNKED_DEQUE, benchmarkSparseForEach);
}

TEST_CASE("Benchmark - copy construction", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkCopyConstruction);
}

TEST_CASE("Benchmark - random indexed read", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkRandomIndexedRead);
}

// The other containers have no gaps: they read as in the case above
TEST_CASE("Benchmark - random indexed read with gaps", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(CHUNKED_DEQUE, benchmarkIndexedReadWithGaps);
}

TEST_CASE("Benchmark - insert at index", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkInsertAtIndex);
}

TEST_CASE("Benchmark - doubling by inserts", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkDoublingByInserts);
}

TEST_CASE("Benchmark - erase at index", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkEraseAtIndex);
}

// These two reach the position through std::next: on the other containers that is the same as going by index.
TEST_CASE("Benchmark - random insert", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(CHUNKED_DEQUE, benchmarkInsertAfterWalk);
}

TEST_CASE("Benchmark - random erase", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(CHUNKED_DEQUE, benchmarkEraseAfterWalk);
}

TEST_CASE("Benchmark - erase every 8th in one pass", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkEraseEveryEighth);
}

TEST_CASE("Benchmark - drain by erasing the first element", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES, benchmarkDrainByErase);
}

TEST_CASE("Benchmark - remove_if every 8th", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkRemoveIfEveryEighth);
}

TEST_CASE("Benchmark - remove_if random half", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkRemoveIfRandomHalf);
}
