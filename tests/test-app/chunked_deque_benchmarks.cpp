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
#include <span>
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
// Random positions and matches differ from run to run: the CPU learns the branches of a run that is repeated, and the figure then depends on
// how much it managed to learn. Random data is the worst case for it, the cases with a regular pattern are the best case.
// The cases without either have no branch that depends on the data.
// Random data is drawn outside every measured region: these cases measure the container, not the RNG.
// It is drawn once per case, outside the BENCHMARK_ADVANCED body, which Catch2 calls for every sample. A sample can be as short as one run,
// so each sample goes on in the data where the last one stopped: starting over, all samples would repeat the same few runs.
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

// Random positions, different ones for every run of the measured lambda until about 16'000 are used: presumably too many for the CPU to learn
class randomPositions
{
public:
	randomPositions(size_t countPerRun, size_t lowest, size_t pastHighest) : _countPerRun{ countPerRun }
	{
		constexpr size_t distinctPositionCount = 16'384;
		const size_t runCount = (distinctPositionCount + countPerRun - 1) / countPerRun;
		const size_t range = pastHighest - lowest;
		std::mt19937 rng{ 20260829u };

		_positions.reserve(runCount * countPerRun);
		for (size_t run = 0; run < runCount; ++run)
		{
			// Spread evenly over the range, then shuffled: every run does about the same work. With independent positions, a few runs per
			// sample would differ by several percent, and a report of the fastest samples would pick the ones with the least work.
			for (size_t i = 0; i < countPerRun; ++i)
				_positions.push_back(lowest + (i * range + static_cast<size_t>(rng() % range)) / countPerRun);

			std::shuffle(_positions.end() - static_cast<ptrdiff_t>(countPerRun), _positions.end(), rng);
		}
	}

	[[nodiscard]] std::span<const size_t> ofNextRun() noexcept
	{
		const std::span<const size_t> positions{ _positions.data() + _next, _countPerRun };
		_next += _countPerRun;
		if (_next == _positions.size())
			_next = 0;

		return positions;
	}

private:
	std::vector<size_t> _positions;
	size_t _countPerRun;
	size_t _next = 0;
};

// How many containers the cases with gaps take in turn, so that the CPU cannot learn the gaps: that takes about 2000 blocks of
// chunked_deque on an i5-12600K. No more than 1 MB of elements, the strings' buffers aside: beyond its L2 cache (1.25 MB), a case would
// measure the cache misses. For the types over 8 bytes that leaves fewer blocks, which the CPU can learn in part.
template <typename T>
[[nodiscard]] size_t containerCountForGaps(size_t elementCount) noexcept
{
	constexpr size_t blockSize = 64;
	const size_t blockCount = (elementCount + blockSize - 1) / blockSize;
	return std::max<size_t>(1, 1024 * 1024 / (blockCount * blockSize * sizeof(T)));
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

enum class Gaps {
	Random, // Three of four elements removed at random: the worst case for the branch prediction
	Regular // Three of every four elements removed: the same gaps in every block, the best case
};

// The label is the size before three quarters of the elements are removed: chunked_deque steps over the gaps, the others close them.
// Compare the two kinds of gaps at one size: both take as many containers in turn, so only the prediction differs.
template <typename Container, auto sumOf, Gaps gaps>
void benchmarkSparseSum()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < 16) // The random removal leaves most of the smaller containers with one element or none
			continue;

		std::vector<Container> containers(containerCountForGaps<typename Container::value_type>(elementCount));
		std::mt19937 rng{ 20260829u };
		for (Container& container : containers)
		{
			fill(container, elementCount);
			size_t index = 0;
			removeIf(container, [&rng, &index](const auto&) { return (gaps == Gaps::Random ? rng() : index++) % 4 != 0; });
		}

		size_t next = 0;
		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			meter.measure([&containers, &next] {
				const Container& container = containers[next];
				next = next + 1 == containers.size() ? 0 : next + 1;
				return sumOf(container);
			});
		};
	}
}

template <typename Container> void benchmarkTraversal() { benchmarkSum<Container, sumByIterating<Container>>(); }
template <typename Container> void benchmarkForEach() { benchmarkSum<Container, sumByForEach<Container>>(); }
template <typename Container> void benchmarkTraversalRandomGaps() { benchmarkSparseSum<Container, sumByIterating<Container>, Gaps::Random>(); }
template <typename Container> void benchmarkTraversalRegularGaps() { benchmarkSparseSum<Container, sumByIterating<Container>, Gaps::Regular>(); }
template <typename Container> void benchmarkForEachRandomGaps() { benchmarkSparseSum<Container, sumByForEach<Container>, Gaps::Random>(); }
template <typename Container> void benchmarkForEachRegularGaps() { benchmarkSparseSum<Container, sumByForEach<Container>, Gaps::Regular>(); }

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
		randomPositions positions{ positionedOperationCount(elementCount), 0, elementCount };
		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			Container container;
			fill(container, elementCount);
			if constexpr (WithGaps)
			{
				container.push_back(makeValue<typename Container::value_type>(elementCount));
				container.erase(iteratorAt(container, (elementCount + 1) / 2));
			}

			meter.measure([&container, &positions] {
				uint64_t sum = 0;
				for (const size_t position : positions.ofNextRun())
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

		randomPositions positions{ positionedOperationCount(elementCount), 1, elementCount };
		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			using T = typename Container::value_type;

			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&positions, &containers](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				for (const size_t position : positions.ofNextRun())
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

		randomPositions positions{ elementCount, 1, elementCount };
		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			using T = typename Container::value_type;

			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&positions, &containers](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				for (const size_t position : positions.ofNextRun())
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

		randomPositions positions{ positionedOperationCount(elementCount), 0, elementCount };
		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&positions, &containers](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				// The container shrinks as it goes, so a drawn position is folded into the current size.
				for (const size_t position : positions.ofNextRun())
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

// The matches of the passes below. A call with the size of the containers draws them, outside the measured region. Every call of the result
// returns the predicate over the element indexes of one more run.

[[nodiscard]] auto everyEighth(size_t /*elementCount*/)
{
	return [] { return [](size_t index) { return index % 8 == 0; }; };
}

// One element in OneIn, at random, different ones for every run until about 262'000 elements are passed over
template <unsigned OneIn>
[[nodiscard]] auto randomMatches(size_t elementCount)
{
	constexpr size_t distinctStartCount = size_t{ 1 } << 18;
	std::mt19937 rng{ 20260829u };
	std::vector<uint8_t> flags(distinctStartCount + elementCount);
	for (uint8_t& flag : flags)
		flag = static_cast<uint8_t>(rng() % OneIn == 0);

	return [flags = std::move(flags), elementCount, start = size_t{ 0 }]() mutable {
		const uint8_t* const flagsOfRun = flags.data() + start;
		start = (start + elementCount) % distinctStartCount;
		return [flagsOfRun](size_t index) { return flagsOfRun[index] != 0; };
	};
}

template <typename Container, auto matchesFor>
void benchmarkErasePass()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < minElementCountForContainerPerRun || elementCount > maxElementCountForErasePass<Container>)
			continue;

		auto matchesOfNextRun = matchesFor(elementCount);
		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&containers, &matchesOfNextRun](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				const auto isMatch = matchesOfNextRun();
				size_t index = 0;
				for (auto it = container.begin(); it != container.end(); ++index)
				{
					if (isMatch(index))
						it = container.erase(it);
					else
						++it;
				}

				return container.size();
			});
		};
	}
}

template <typename Container> void benchmarkEraseEveryEighth() { benchmarkErasePass<Container, everyEighth>(); }
template <typename Container> void benchmarkEraseRandomEighth() { benchmarkErasePass<Container, randomMatches<8>>(); }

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
				// Reads every element: Clang removes the whole loop for std::deque<uint64_t> otherwise, and Catch2 then adds runs without end
				uint64_t sum = 0;
				while (!container.empty())
				{
					sum += valueOf(container.front());
					container.erase(container.begin());
				}

				return sum;
			});
		};
	}
}

template <typename Container, auto matchesFor>
void benchmarkRemoveIf()
{
	for (const size_t elementCount : elementCounts)
	{
		if (elementCount < minElementCountForContainerPerRun || elementCount > maxElementCountForRemoveIf)
			continue;

		auto matchesOfNextRun = matchesFor(elementCount);
		BENCHMARK_ADVANCED(caseName<Container>(elementCount))(Catch::Benchmark::Chronometer meter)
		{
			std::vector<Container> containers = filledContainerPerRun<Container>(meter, elementCount);

			meter.measure([&containers, &matchesOfNextRun](int run) {
				Container& container = containers[static_cast<size_t>(run)];
				const auto isMatch = matchesOfNextRun();
				size_t index = 0;
				removeIf(container, [&index, isMatch](const auto&) { return isMatch(index++); });
				return container.size();
			});
		};
	}
}

// The idiomatic form of the erasing passes above
template <typename Container> void benchmarkRemoveIfEveryEighth() { benchmarkRemoveIf<Container, everyEighth>(); }
template <typename Container> void benchmarkRemoveIfRandomHalf() { benchmarkRemoveIf<Container, randomMatches<2>>(); }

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

TEST_CASE("Benchmark - traversal with random gaps", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkTraversalRandomGaps);
}

// The other containers have no gaps: they read as in the case above
TEST_CASE("Benchmark - traversal with regular gaps", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(CHUNKED_DEQUE, benchmarkTraversalRegularGaps);
}

// chunked_deque alone: the other containers have no for_each, compare with their rows of the traversal cases above
TEST_CASE("Benchmark - for_each", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(CHUNKED_DEQUE, benchmarkForEach);
}

TEST_CASE("Benchmark - for_each with random gaps", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(CHUNKED_DEQUE, benchmarkForEachRandomGaps);
}

TEST_CASE("Benchmark - for_each with regular gaps", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(CHUNKED_DEQUE, benchmarkForEachRegularGaps);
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

TEST_CASE("Benchmark - erase a random 8th in one pass", "[!benchmark]")
{
	RUN_FOR_EVERY_TYPE(DEQUES_AND_VECTOR, benchmarkEraseRandomEighth);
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
