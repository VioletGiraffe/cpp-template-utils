#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

// Qt's keyword macros: the header must also compile after a Qt header
#define slots
#define signals public
#define emit
#include "container/chunked_deque.hpp"
#undef slots
#undef signals
#undef emit

#include <algorithm>
#include <concepts>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <list>
#include <memory>
#include <random>
#include <ranges>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

// The default block size is otherwise never instantiated: every test names one explicitly.
static_assert(std::bidirectional_iterator<chunked_deque<int>::iterator>);
static_assert(std::bidirectional_iterator<chunked_deque<int>::const_iterator>);
static_assert(std::ranges::bidirectional_range<chunked_deque<int>>);
static_assert(std::ranges::bidirectional_range<const chunked_deque<int>>);

namespace {

	template <typename Deque>
	[[nodiscard]] std::vector<int> contents(const Deque& deque)
	{
		std::vector<int> values;
		for (const auto& item : deque)
			values.push_back(static_cast<int>(item));

		return values;
	}

	template <typename Deque>
	[[nodiscard]] std::vector<int> contentsReversed(const Deque& deque)
	{
		std::vector<int> values;
		for (auto it = deque.end(); it != deque.begin();)
			values.push_back(static_cast<int>(*--it));

		return values;
	}

	template <typename Deque>
	void fillBack(Deque& deque, std::initializer_list<int> values)
	{
		for (const int value : values)
			deque.push_back(value);
	}

	// Erases the first element equal to `value`. Returns the iterator erase() handed back.
	template <typename Deque>
	auto eraseValue(Deque& deque, int value)
	{
		const auto pos = std::find(deque.begin(), deque.end(), value);
		REQUIRE(pos != deque.end());
		return deque.erase(pos);
	}

	template <typename Deque>
	[[nodiscard]] auto iteratorAt(Deque& deque, size_t index)
	{
		return std::next(deque.begin(), static_cast<ptrdiff_t>(index));
	}

	// Counts live instances, so a leak or a double destruction shows up as a non-zero balance.
	struct tracked
	{
		static inline int liveCount = 0;
		static inline int moveCount = 0;

		int value = 0;

		tracked(int v = 0) noexcept : value{ v } { ++liveCount; }
		tracked(const tracked& other) noexcept : value{ other.value } { ++liveCount; }
		tracked(tracked&& other) noexcept : value{ other.value } { ++liveCount; ++moveCount; }
		tracked& operator=(const tracked& other) noexcept { value = other.value; return *this; }
		tracked& operator=(tracked&& other) noexcept { value = other.value; return *this; }
		~tracked() noexcept { --liveCount; }

		explicit operator int() const noexcept { return value; }

		static void reset() noexcept { liveCount = 0; moveCount = 0; }
	};

	struct move_only
	{
		std::unique_ptr<int> value;

		explicit move_only(int v) : value{ std::make_unique<int>(v) } {}
		move_only(move_only&&) noexcept = default;
		move_only& operator=(move_only&&) noexcept = default;

		explicit operator int() const noexcept { return *value; }
	};

	struct throws_on_nth
	{
		static inline int constructionsUntilThrow = -1;

		int value = 0;

		explicit throws_on_nth(int v) : value{ v }
		{
			if (constructionsUntilThrow == 0)
				throw std::runtime_error("construction");
			else if (constructionsUntilThrow > 0)
				--constructionsUntilThrow;
		}

		throws_on_nth(throws_on_nth&&) noexcept = default;
		throws_on_nth(const throws_on_nth&) = default;

		explicit operator int() const noexcept { return value; }
	};

	STORE_COMPILER_WARNINGS
	DISABLE_MSVC_WARNING(4324) // structure was padded due to alignment specifier

	struct alignas(32) over_aligned
	{
		int value = 0;

		over_aligned(int v = 0) noexcept : value{ v } {}
		explicit operator int() const noexcept { return value; }
	};

	RESTORE_COMPILER_WARNINGS

	// Every operation is applied to both the container and a std::list holding the same sequence, and the two
	// are compared after each one. Fixed seed: a failure has to be reproducible.
	// An iterator to a random element is held across every operation, and checked after those that must leave it valid.
	template <size_t BlockSize>
	void compareAgainstList(unsigned seed, int operationCount)
	{
		chunked_deque<int, BlockSize> subject;
		std::list<int> oracle;
		std::mt19937 rng{ seed };
		// The checks draw from their own engine, so adding or removing one never changes the operations a seed produces
		std::mt19937 checkRng{ seed + 1'000'000u };
		int nextValue = 0;

		const auto randomIndex = [&rng](size_t size) { return static_cast<size_t>(rng() % size); };
		const auto randomCheckIndex = [&checkRng](size_t size) { return static_cast<size_t>(checkRng() % size); };
		const auto oracleAt = [&oracle](size_t index) { return *std::next(oracle.begin(), static_cast<ptrdiff_t>(index)); };

		for (int operation = 0; operation < operationCount; ++operation)
		{
			const unsigned choice = rng() % 100;
			CAPTURE(BlockSize, seed, operation, choice, oracle.size());

			const bool holdsIterator = !oracle.empty();
			const size_t heldIndex = holdsIterator ? randomCheckIndex(oracle.size()) : 0;
			const auto held = holdsIterator ? iteratorAt(subject, heldIndex) : subject.end();
			const int heldValue = holdsIterator ? *held : 0;
			bool heldStaysValid = false;

			if (choice < 25)
			{
				subject.push_back(nextValue);
				oracle.push_back(nextValue);
				++nextValue;
				heldStaysValid = holdsIterator;
			}
			else if (choice < 45)
			{
				subject.push_front(nextValue);
				oracle.push_front(nextValue);
				++nextValue;
				heldStaysValid = holdsIterator;
			}
			else if (choice < 62 && !oracle.empty())
			{
				heldStaysValid = heldIndex != 0;
				subject.pop_front();
				oracle.pop_front();
			}
			else if (choice < 74 && !oracle.empty())
			{
				heldStaysValid = heldIndex + 1 < oracle.size();
				subject.pop_back();
				oracle.pop_back();
			}
			else if (choice < 86)
			{
				const size_t index = oracle.empty() ? 0 : randomIndex(oracle.size() + 1);
				const auto inserted = subject.insert(iteratorAt(subject, index), nextValue);
				REQUIRE(*inserted == nextValue);
				REQUIRE(inserted == iteratorAt(subject, index));
				oracle.insert(std::next(oracle.begin(), static_cast<ptrdiff_t>(index)), nextValue);
				++nextValue;
			}
			else if (choice < 96 && !oracle.empty())
			{
				const size_t index = randomIndex(oracle.size());
				const auto next = subject.erase(iteratorAt(subject, index));
				REQUIRE(next == iteratorAt(subject, index));
				oracle.erase(std::next(oracle.begin(), static_cast<ptrdiff_t>(index)));
				heldStaysValid = index != heldIndex;
			}
			else if (choice < 99)
			{
				const auto isEven = [](const int value) noexcept { return value % 2 == 0; };
				subject.remove_if(isEven);
				oracle.remove_if(isEven);
				heldStaysValid = holdsIterator && !isEven(heldValue);
			}
			else
			{
				subject.clear();
				oracle.clear();
			}

			REQUIRE(subject.size() == oracle.size());
			REQUIRE(subject.empty() == oracle.empty());
			REQUIRE(contents(subject) == std::vector<int>(oracle.begin(), oracle.end()));
			REQUIRE(contentsReversed(subject) == std::vector<int>(oracle.rbegin(), oracle.rend()));
			if (!oracle.empty())
			{
				REQUIRE(subject.front() == oracle.front());
				REQUIRE(subject.back() == oracle.back());
				// With gaps, operator[] counts from the nearer end: the first and the last index each take one direction
				for (const size_t index : { size_t{ 0 }, oracle.size() - 1, randomCheckIndex(oracle.size()) })
					REQUIRE(subject[index] == oracleAt(index));
			}

			if (heldStaysValid)
			{
				REQUIRE(*held == heldValue);
				const auto heldInOracle = std::find(oracle.begin(), oracle.end(), heldValue);
				REQUIRE(std::vector<int>(held, subject.end()) == std::vector<int>(heldInOracle, oracle.end()));
			}
		}
	}
}

TEST_CASE("chunked_deque - an empty container", "[chunked_deque]")
{
	chunked_deque<int, 4> deque;

	CHECK(deque.size() == 0);
	CHECK(deque.empty());
	CHECK(deque.begin() == deque.end());
	CHECK(deque.cbegin() == deque.cend());
	CHECK(contents(deque).empty());

	deque.clear(); // Must be a no-op rather than touching absent blocks
	CHECK(deque.empty());
}

TEST_CASE("chunked_deque - push_back keeps insertion order across block boundaries", "[chunked_deque]")
{
	chunked_deque<int, 2> deque;
	fillBack(deque, { 1, 2, 3, 4, 5 });

	CHECK(deque.size() == 5);
	CHECK(contents(deque) == std::vector<int>{ 1, 2, 3, 4, 5 });
	CHECK(deque.front() == 1);
	CHECK(deque.back() == 5);
}

TEST_CASE("chunked_deque - push_front reverses and mixes with push_back", "[chunked_deque]")
{
	SECTION("Front only")
	{
		chunked_deque<int, 2> deque;
		for (const int value : { 1, 2, 3, 4, 5 })
			deque.push_front(value);

		CHECK(contents(deque) == std::vector<int>{ 5, 4, 3, 2, 1 });
	}

	SECTION("The first element of an empty container takes slot 0 whichever end pushed it")
	{
		chunked_deque<int, 4> deque;
		deque.push_front(1);
		fillBack(deque, { 2, 3 });
		deque.push_front(0);

		CHECK(contents(deque) == std::vector<int>{ 0, 1, 2, 3 });
	}

	SECTION("Alternating ends")
	{
		chunked_deque<int, 3> deque;
		for (int i = 1; i <= 6; ++i)
		{
			deque.push_back(i);
			deque.push_front(-i);
		}

		CHECK(contents(deque) == std::vector<int>{ -6, -5, -4, -3, -2, -1, 1, 2, 3, 4, 5, 6 });
	}
}

TEST_CASE("chunked_deque - popping from both ends", "[chunked_deque]")
{
	chunked_deque<int, 2> deque;
	fillBack(deque, { 1, 2, 3, 4, 5 });

	deque.pop_front();
	deque.pop_back();
	CHECK(contents(deque) == std::vector<int>{ 2, 3, 4 });

	while (!deque.empty())
		deque.pop_front();

	CHECK(deque.empty());
	CHECK(deque.begin() == deque.end());

	// Re-anchored after emptying, so the container has to work from scratch
	fillBack(deque, { 7, 8, 9 });
	CHECK(contents(deque) == std::vector<int>{ 7, 8, 9 });
}

TEST_CASE("chunked_deque - a drained container re-anchors instead of accumulating blocks", "[chunked_deque]")
{
	chunked_deque<int, 1> deque; // One element per block: every push and pop crosses a boundary

	for (int round = 0; round < 200; ++round)
	{
		deque.push_back(round);
		deque.pop_front();
		REQUIRE(deque.empty());
	}

	fillBack(deque, { 1, 2, 3 });
	CHECK(contents(deque) == std::vector<int>{ 1, 2, 3 });
}

TEST_CASE("chunked_deque - erasure leaves the other elements where they are", "[chunked_deque]")
{
	chunked_deque<int, 4> deque;
	fillBack(deque, { 1, 2, 3, 4, 5, 6, 7, 8 });

	const int* const firstAddress = &*deque.begin();
	const int* const lastAddress = &*iteratorAt(deque, 7);

	eraseValue(deque, 3);
	eraseValue(deque, 6);

	CHECK(contents(deque) == std::vector<int>{ 1, 2, 4, 5, 7, 8 });
	CHECK(&*deque.begin() == firstAddress);
	CHECK(&*iteratorAt(deque, 5) == lastAddress);
}

TEST_CASE("chunked_deque - a push never fills a gap left by an erasure", "[chunked_deque]")
{
	SECTION("A gap between two live elements stays a gap")
	{
		// The property that separates this from a container which recycles erased slots: order stays exact.
		chunked_deque<int, 4> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		eraseValue(deque, 2);

		deque.push_back(5);
		CHECK(contents(deque) == std::vector<int>{ 1, 3, 4, 5 });

		deque.push_front(0);
		CHECK(contents(deque) == std::vector<int>{ 0, 1, 3, 4, 5 });
	}

	SECTION("A slot erased at the front of its block is reused, because a push_front belongs there anyway")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		eraseValue(deque, 1); // Frees slot 0, which is below every remaining element

		deque.push_front(0);
		CHECK(contents(deque) == std::vector<int>{ 0, 2, 3, 4 });
	}

	SECTION("So is a slot erased at the back of its block")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		eraseValue(deque, 4);

		deque.push_back(5);
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 3, 5 });
	}
}

TEST_CASE("chunked_deque - end() survives everything that adds or drops a block", "[chunked_deque]")
{
	chunked_deque<int, 2> deque;
	const auto endOfEmpty = deque.end();
	CHECK(deque.begin() == endOfEmpty);

	fillBack(deque, { 1, 2, 3, 4, 5, 6, 7 }); // Several blocks appended, and the pointer map grown
	CHECK(deque.end() == endOfEmpty);
	CHECK(deque.begin() != endOfEmpty);

	deque.push_front(0);                      // Prepends a block
	CHECK(deque.end() == endOfEmpty);

	deque.insert(iteratorAt(deque, 3), 9);    // Splits a block
	CHECK(deque.end() == endOfEmpty);

	while (!deque.empty())
		deque.pop_front();                    // Releases them again, one at a time

	CHECK(deque.end() == endOfEmpty);
	CHECK(deque.begin() == endOfEmpty);
}

TEST_CASE("chunked_deque - elements keep their addresses as the container grows", "[chunked_deque]")
{
	chunked_deque<int, 4> deque;
	fillBack(deque, { 1, 2, 3, 4, 5 });

	std::vector<const int*> addresses;
	for (const int& value : deque)
		addresses.push_back(&value);

	// Enough blocks to grow the pointer map several times, and enough prepends to walk its head around the ring
	for (int value = 6; value <= 2000; ++value)
		deque.push_back(value);
	for (int value = 0; value > -500; --value)
		deque.push_front(value);

	REQUIRE(deque.size() == 2500);

	auto it = std::next(deque.begin(), 500); // Past the prepended elements, at the original first one
	for (size_t index = 0; index < addresses.size(); ++index, ++it)
	{
		CAPTURE(index);
		CHECK(&*it == addresses[index]);
		CHECK(*addresses[index] == static_cast<int>(index) + 1);
	}
}

TEST_CASE("chunked_deque - the emplace family returns the element it created", "[chunked_deque]")
{
	chunked_deque<int, 2> deque;
	fillBack(deque, { 1, 2, 3 });

	int& atBack = deque.emplace_back(4);
	CHECK(&atBack == &deque.back());

	int& atFront = deque.emplace_front(0);
	CHECK(&atFront == &deque.front());

	chunked_deque<int, 2> single;
	single.push_back(42);
	CHECK(&single.front() == &single.back());
}

TEST_CASE("chunked_deque - erase returns the following element", "[chunked_deque]")
{
	chunked_deque<int, 2> deque;
	fillBack(deque, { 1, 2, 3, 4, 5 });

	SECTION("From the middle")
	{
		const auto next = eraseValue(deque, 3);
		REQUIRE(next != deque.end());
		CHECK(*next == 4);
	}

	SECTION("Across a block boundary")
	{
		const auto next = eraseValue(deque, 2); // Last slot of its block, so the successor is in the next one
		REQUIRE(next != deque.end());
		CHECK(*next == 3);
	}

	SECTION("The last element yields end()")
	{
		const auto next = eraseValue(deque, 5);
		CHECK(next == deque.end());
	}

	SECTION("Erasing the only element yields end()")
	{
		chunked_deque<int, 2> single;
		single.push_back(42);

		const auto endBeforeErasing = single.end();
		const auto next = single.erase(single.begin());
		CHECK(next == single.end());
		CHECK(next == endBeforeErasing); // Emptying the container released its block, and end() still matches
		CHECK(single.empty());
	}
}

TEST_CASE("chunked_deque - iterators survive pushes and pops at both ends", "[chunked_deque]")
{
	chunked_deque<int, 2> deque;
	fillBack(deque, { 1, 2, 3, 4, 5 });
	const auto three = iteratorAt(deque, 2);
	const auto four = std::next(three);

	const auto check = [&] {
		REQUIRE(*three == 3);
		REQUIRE(*four == 4);
		REQUIRE(std::next(three) == four);
		REQUIRE(std::prev(four) == three);
		const std::vector<int> values = contents(deque);
		const auto position = std::find(values.begin(), values.end(), 3);
		REQUIRE(std::vector<int>(three, deque.end()) == std::vector<int>(position, values.end()));
		REQUIRE(std::distance(deque.begin(), three) == position - values.begin());
	};

	for (int value = 0; value > -100; --value) // Grows the pointer map several times
	{
		deque.push_front(value);
		check();
		deque.push_back(1000 - value);
		check();
	}

	while (deque.front() != 3)
	{
		deque.pop_front();
		check();
	}

	while (deque.back() != 4)
	{
		deque.pop_back();
		check();
	}
}

TEST_CASE("chunked_deque - erasure at the ends releases the blocks it empties", "[chunked_deque]")
{
	SECTION("A queue that takes its elements out with erase() stays at its size")
	{
		// 10 elements span at most 4 blocks of 4, and one more block is retained
		chunked_deque<int, 4> deque;
		for (int value = 0; value < 10; ++value)
			deque.push_back(value);

		for (int value = 10; value < 1000; ++value)
		{
			deque.push_back(value);
			const auto next = deque.erase(deque.begin());
			REQUIRE(next == deque.begin());
			REQUIRE(deque.front() == value - 9);
			REQUIRE(deque.allocated_block_count() <= 5);
		}

		for (int value = 1000; value < 2000; ++value)
		{
			deque.push_front(value);
			REQUIRE(deque.erase(std::prev(deque.end())) == deque.end());
			REQUIRE(deque.allocated_block_count() <= 5);
		}

		CHECK(contents(deque) == std::vector<int>{ 1999, 1998, 1997, 1996, 1995, 1994, 1993, 1992, 1991, 1990 });
	}

	SECTION("Together with the empty blocks next to them")
	{
		chunked_deque<int, 1> deque;
		fillBack(deque, { 1, 2, 3, 4, 5, 6 });
		eraseValue(deque, 2);
		eraseValue(deque, 5);
		CHECK(deque.allocated_block_count() == 6); // Neither is at an end

		eraseValue(deque, 1);
		eraseValue(deque, 6);
		CHECK(contents(deque) == std::vector<int>{ 3, 4 });
		CHECK(deque.allocated_block_count() == 3); // One is retained
	}

	SECTION("By remove_if")
	{
		chunked_deque<int, 2> deque;
		for (int value = 0; value < 20; ++value)
			deque.push_back(value);

		CHECK(deque.remove_if([](int value) { return value != 9; }) == 19);
		CHECK(deque.allocated_block_count() == 2); // One is retained
		CHECK(deque.front() == 9);
		CHECK(deque.back() == 9);
	}

	SECTION("By a remove_if whose predicate throws later")
	{
		chunked_deque<int, 2> deque;
		fillBack(deque, { 1, 2, 3, 4, 5, 6 });
		eraseValue(deque, 3);
		eraseValue(deque, 4); // The middle block is empty when the first one empties too

		CHECK_THROWS_AS(deque.remove_if([](int value) -> bool {
			if (value == 6)
				throw std::runtime_error("predicate");

			return true;
		}), std::runtime_error);

		CHECK(deque.front() == 5);
		CHECK(contents(deque) == std::vector<int>{ 5, 6 });
		CHECK(contentsReversed(deque) == std::vector<int>{ 6, 5 });
		deque.push_front(0);
		CHECK(contents(deque) == std::vector<int>{ 0, 5, 6 });
	}
}

TEST_CASE("chunked_deque - pushes and pops after an erasure emptied the end blocks", "[chunked_deque]")
{
	SECTION("Leading blocks")
	{
		chunked_deque<int, 1> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		eraseValue(deque, 1);
		eraseValue(deque, 2);
		eraseValue(deque, 3);

		CHECK(deque.front() == 4);
		CHECK(*deque.begin() == 4);
		deque.pop_front();
		CHECK(deque.empty());
	}

	SECTION("Trailing blocks")
	{
		chunked_deque<int, 1> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		eraseValue(deque, 4);
		eraseValue(deque, 3);
		eraseValue(deque, 2);

		CHECK(deque.back() == 1);
		deque.pop_back();
		CHECK(deque.empty());
	}

	SECTION("A push_back reuses an emptied back block rather than allocating")
	{
		chunked_deque<int, 2> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		eraseValue(deque, 3);
		eraseValue(deque, 4);

		deque.push_back(5);
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 5 });
		CHECK(deque.allocated_block_count() == 2);
	}

	SECTION("A push_front after the front block was emptied")
	{
		chunked_deque<int, 2> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		eraseValue(deque, 1);
		eraseValue(deque, 2);

		deque.push_front(0);
		CHECK(contents(deque) == std::vector<int>{ 0, 3, 4 });
	}
}

TEST_CASE("chunked_deque - remove_if", "[chunked_deque]")
{
	chunked_deque<int, 3> deque;
	fillBack(deque, { 1, 2, 3, 4, 5, 6, 7, 8, 9 });

	SECTION("Removes nothing when the predicate never matches")
	{
		CHECK(deque.remove_if([](int) { return false; }) == 0);
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 3, 4, 5, 6, 7, 8, 9 });
	}

	SECTION("Removes a scattered subset")
	{
		CHECK(deque.remove_if([](const int value) { return value % 2 == 0; }) == 4);
		CHECK(contents(deque) == std::vector<int>{ 1, 3, 5, 7, 9 });
		CHECK(deque.size() == 5);
	}

	SECTION("Removing everything empties and re-anchors the container")
	{
		CHECK(deque.remove_if([](int) { return true; }) == 9);
		CHECK(deque.empty());
		CHECK(deque.begin() == deque.end());

		fillBack(deque, { 1, 2 });
		CHECK(contents(deque) == std::vector<int>{ 1, 2 });
	}

	SECTION("Tests every element once, in order, in blocks with gaps too")
	{
		eraseValue(deque, 1);
		eraseValue(deque, 5);
		const std::vector<int> before = contents(deque);

		std::vector<int> tested;
		const size_t removedCount = deque.remove_if([&tested](int value) {
			tested.push_back(value);
			return value % 2 == 0;
		});

		CHECK(tested == before);

		std::vector<int> expected = before;
		CHECK(removedCount == std::erase_if(expected, [](int value) { return value % 2 == 0; }));
		CHECK(contents(deque) == expected);
	}

	SECTION("A throwing predicate leaves its block and the later ones unchanged")
	{
		tracked::reset();
		{
			chunked_deque<tracked, 4> items;
			for (int value = 0; value < 12; ++value)
				items.emplace_back(value);

			// Throws at the third element of the second block, after a match in that block
			CHECK_THROWS_AS(items.remove_if([](const tracked& item) -> bool {
				if (item.value == 6)
					throw std::runtime_error("predicate");

				return item.value % 2 == 0;
			}), std::runtime_error);

			CHECK(contents(items) == std::vector<int>{ 1, 3, 4, 5, 6, 7, 8, 9, 10, 11 });
			CHECK(items.size() == 10);
			CHECK(tracked::liveCount == 10);
		}
		CHECK(tracked::liveCount == 0);
	}

	SECTION("Whole interior blocks may be emptied")
	{
		CHECK(deque.remove_if([](const int value) { return value >= 4 && value <= 6; }) == 3);
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 3, 7, 8, 9 });
		CHECK(contentsReversed(deque) == std::vector<int>{ 9, 8, 7, 3, 2, 1 });
	}
}

TEST_CASE("chunked_deque - insert reaches each of its placements", "[chunked_deque]")
{
	SECTION("At the ends")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 2, 3 });

		const auto first = deque.insert(deque.cbegin(), 1);
		CHECK(*first == 1);
		const auto last = deque.insert(deque.cend(), 4);
		CHECK(*last == 4);
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 3, 4 });
	}

	SECTION("Into a gap between two live slots of one block")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		eraseValue(deque, 2);
		eraseValue(deque, 3);

		const auto inserted = deque.insert(iteratorAt(deque, 1), 9); // Before 4, gap at slots 1 and 2
		CHECK(*inserted == 9);
		CHECK(contents(deque) == std::vector<int>{ 1, 9, 4 });
	}

	SECTION("Below the first live slot of the following block")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 1, 2, 3, 4, 5, 6, 7, 8 });
		eraseValue(deque, 5);
		eraseValue(deque, 6); // Second block holds 7, 8 at slots 2 and 3

		deque.insert(iteratorAt(deque, 4), 9); // Before 7
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 3, 4, 9, 7, 8 });
	}

	SECTION("Above the last live slot of the preceding block")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 1, 2, 3, 4, 5 });
		eraseValue(deque, 4); // First block holds 1, 2, 3; the second holds 5 at slot 0

		deque.insert(iteratorAt(deque, 3), 9); // Before 5, no room below it, room above 3
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 3, 9, 5 });
	}

	SECTION("Splitting a full block")
	{
		chunked_deque<int, 2> deque;
		fillBack(deque, { 1, 2, 3, 4 }); // Both blocks full

		const auto inserted = deque.insert(iteratorAt(deque, 1), 9); // Between 1 and 2, which are adjacent slots
		CHECK(contents(deque) == std::vector<int>{ 1, 9, 2, 3, 4 });
		CHECK(deque.size() == 5);
		CHECK(*inserted == 9);
		CHECK(std::distance(deque.begin(), inserted) == 1); // The split must not have moved the returned position
	}

	SECTION("A split relocates the smaller part of the block")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		const int* const two = &*iteratorAt(deque, 1);
		const int* const four = &*iteratorAt(deque, 3);

		deque.insert(iteratorAt(deque, 1), 9); // Before 2: only 1 lies below the split
		CHECK(contents(deque) == std::vector<int>{ 1, 9, 2, 3, 4 });
		CHECK(&*iteratorAt(deque, 2) == two);
		CHECK(&*iteratorAt(deque, 4) == four);
	}

	SECTION("Shifting towards the nearest free slot of the block")
	{
		chunked_deque<int, 8> deque;
		fillBack(deque, { 1, 2, 3, 4, 5, 6, 7 });
		deque.pop_front(); // 2 to 7 at slots 1 to 6: slots 0 and 7 are free
		const int* const two = &*iteratorAt(deque, 0);
		const int* const seven = &*iteratorAt(deque, 5);

		auto inserted = deque.insert(iteratorAt(deque, 1), 10); // Before 3: only 2 moves, down
		CHECK(*inserted == 10);
		CHECK(contents(deque) == std::vector<int>{ 2, 10, 3, 4, 5, 6, 7 });
		CHECK(&*iteratorAt(deque, 0) == two - 1);
		CHECK(&*iteratorAt(deque, 6) == seven);

		inserted = deque.insert(iteratorAt(deque, 5), 11); // Before 6: 6 and 7 move, up
		CHECK(*inserted == 11);
		CHECK(contents(deque) == std::vector<int>{ 2, 10, 3, 4, 5, 11, 6, 7 });
		CHECK(&*iteratorAt(deque, 0) == two - 1);
		CHECK(&*iteratorAt(deque, 7) == seven + 1);
		CHECK(deque.allocated_block_count() == 1);
	}

	SECTION("At every position of a block, with its one free slot anywhere")
	{
		// int is shifted by memmove whatever the distance, tracked one by one or by splitting the block
		const auto check = []<typename T>(std::type_identity<T>) {
			for (size_t freeSlot = 0; freeSlot < 16; ++freeSlot)
			{
				for (size_t insertAt = 0; insertAt <= 15; ++insertAt)
				{
					CAPTURE(freeSlot, insertAt);
					chunked_deque<T, 16> deque;
					std::vector<int> expected;
					for (int value = 0; value < 16; ++value)
					{
						deque.push_back(T{ value });
						if (static_cast<size_t>(value) != freeSlot)
							expected.push_back(value);
					}

					deque.erase(iteratorAt(deque, freeSlot));
					const auto inserted = deque.insert(iteratorAt(deque, insertAt), T{ 99 });
					expected.insert(expected.begin() + static_cast<ptrdiff_t>(insertAt), 99);

					REQUIRE(static_cast<int>(*inserted) == 99);
					REQUIRE(contents(deque) == expected);
					REQUIRE(contentsReversed(deque) == std::vector<int>(expected.rbegin(), expected.rend()));
				}
			}
		};

		check(std::type_identity<int>{});
		tracked::reset();
		check(std::type_identity<tracked>{});
		CHECK(tracked::liveCount == 0);
	}

	SECTION("A copy of an element that the insertion shifts")
	{
		chunked_deque<int, 8> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		deque.insert(iteratorAt(deque, 1), deque.back());
		CHECK(contents(deque) == std::vector<int>{ 1, 4, 2, 3, 4 });
	}

	SECTION("Between two full blocks, into a new block, relocating nothing")
	{
		chunked_deque<int, 2> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		const int* const two = &*iteratorAt(deque, 1);
		const int* const three = &*iteratorAt(deque, 2);

		deque.insert(iteratorAt(deque, 2), 9); // Before 3
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 9, 3, 4 });
		CHECK(&*iteratorAt(deque, 1) == two);
		CHECK(&*iteratorAt(deque, 3) == three);
	}

	SECTION("Into an empty block between the two neighbours")
	{
		chunked_deque<int, 2> deque;
		fillBack(deque, { 1, 2, 3, 4, 5, 6 });
		eraseValue(deque, 3);
		eraseValue(deque, 4); // The middle block is now empty

		deque.insert(iteratorAt(deque, 2), 9); // Before 5
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 9, 5, 6 });
		CHECK(deque.allocated_block_count() == 3);
	}

	SECTION("Repeated insertion at the same point")
	{
		chunked_deque<int, 2> deque;
		fillBack(deque, { 1, 2, 3, 4 });
		for (int value = 10; value < 20; ++value)
			deque.insert(iteratorAt(deque, 2), value);

		CHECK(contents(deque) == std::vector<int>{ 1, 2, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 3, 4 });
		CHECK(deque.size() == 14);
	}

	SECTION("Into an empty container")
	{
		chunked_deque<int, 4> deque;
		deque.insert(deque.cbegin(), 1);
		CHECK(contents(deque) == std::vector<int>{ 1 });
	}
}

TEST_CASE("chunked_deque - iteration", "[chunked_deque]")
{
	chunked_deque<int, 3> deque;
	fillBack(deque, { 1, 2, 3, 4, 5, 6, 7 });

	SECTION("Forward and backward agree")
	{
		auto reversed = contentsReversed(deque);
		std::reverse(reversed.begin(), reversed.end());
		CHECK(reversed == contents(deque));
	}

	SECTION("A round trip through the sequence returns to the start")
	{
		auto it = deque.begin();
		std::advance(it, 7);
		CHECK(it == deque.end());
		std::advance(it, -7);
		CHECK(it == deque.begin());
		CHECK(*it == 1);
	}

	SECTION("std::distance counts the elements")
	{
		CHECK(std::distance(deque.begin(), deque.end()) == 7);
	}

	SECTION("A non-const iterator converts to a const one")
	{
		chunked_deque<int, 3>::const_iterator constant = deque.begin();
		CHECK(constant == deque.cbegin());
		CHECK(*constant == 1);
	}

	SECTION("Elements are mutable through a non-const iterator")
	{
		for (int& value : deque)
			value *= 2;

		CHECK(contents(deque) == std::vector<int>{ 2, 4, 6, 8, 10, 12, 14 });
	}

	SECTION("The container is iterable through a const reference")
	{
		const auto& constant = deque;
		CHECK(contents(constant) == std::vector<int>{ 1, 2, 3, 4, 5, 6, 7 });
		CHECK(constant.front() == 1);
		CHECK(constant.back() == 7);
	}
}

TEST_CASE("chunked_deque - subscript operator", "[chunked_deque]")
{
	SECTION("indexes follow iteration order across blocks")
	{
		chunked_deque<int, 3> deque;
		fillBack(deque, { 0, 1, 2, 3, 4, 5, 6, 7 });

		const std::vector<int> expected = contents(deque);
		for (size_t i = 0; i < expected.size(); ++i)
			CHECK(deque[i] == expected[i]);
	}

	SECTION("gaps and blocks an erasure emptied are skipped")
	{
		chunked_deque<int, 2> deque;
		fillBack(deque, { 0, 1, 2, 3, 4, 5 });
		// Empties the middle block outright, and leaves one live element in each of the others.
		eraseValue(deque, 2);
		eraseValue(deque, 3);
		eraseValue(deque, 0);
		eraseValue(deque, 5);

		const std::vector<int> expected = contents(deque);
		REQUIRE(expected == std::vector<int>{ 1, 4 });
		for (size_t i = 0; i < expected.size(); ++i)
			CHECK(deque[i] == expected[i]);
	}

	SECTION("elements added at the front are indexed first")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 2, 3 });
		deque.push_front(1);
		deque.push_front(0);

		CHECK(deque[0] == 0);
		CHECK(deque[3] == 3);
	}

	SECTION("the reference is writable, and const access reaches the same element")
	{
		chunked_deque<int, 3> deque;
		fillBack(deque, { 0, 1, 2, 3 });
		const chunked_deque<int, 3>& constDeque = deque;

		deque[2] = 42;
		CHECK(constDeque[2] == 42);
		CHECK(&deque[2] == &constDeque[2]);
	}

	SECTION("one element per block")
	{
		chunked_deque<int, 1> deque;
		fillBack(deque, { 0, 1, 2, 3, 4 });

		for (size_t i = 0; i < deque.size(); ++i)
			CHECK(deque[i] == static_cast<int>(i));
	}

	SECTION("both halves of 64-slot blocks with gaps, reached from either end")
	{
		chunked_deque<int> deque;
		std::vector<int> expected;
		for (int value = 0; value < 128; ++value)
		{
			deque.push_back(value);
			if (value % 3 != 0)
				expected.push_back(value);
		}

		deque.remove_if([](int value) { return value % 3 == 0; });

		REQUIRE(deque.size() == expected.size());
		for (size_t i = 0; i < expected.size(); ++i)
			CHECK(deque[i] == expected[i]);
	}
}

TEST_CASE("chunked_deque - nth", "[chunked_deque]")
{
	SECTION("agrees with std::next at every index, end() included")
	{
		chunked_deque<int, 4> deque;
		for (int value = 0; value < 24; ++value)
			deque.push_back(value);

		// Leaves gaps, an emptied interior block and an emptied block at each end
		deque.remove_if([](int value) { return value < 4 || (value >= 8 && value < 12) || value >= 20 || value % 3 == 0; });
		const chunked_deque<int, 4>& constDeque = deque;

		for (size_t i = 0; i <= deque.size(); ++i)
		{
			CHECK(deque.nth(i) == std::next(deque.begin(), static_cast<ptrdiff_t>(i)));
			CHECK(constDeque.nth(i) == std::next(constDeque.begin(), static_cast<ptrdiff_t>(i)));
		}
	}

	SECTION("an empty container yields end()")
	{
		chunked_deque<int, 4> deque;
		CHECK(deque.nth(0) == deque.end());

		// Unlike a container that never held anything, this one has a block map
		deque.push_back(1);
		deque.pop_back();
		CHECK(deque.nth(0) == deque.end());
	}

	SECTION("inserts and erases at the index")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 0, 1, 2, 3, 4, 5 });

		deque.insert(deque.nth(3), 42);
		deque.erase(deque.nth(1));
		deque.insert(deque.nth(deque.size()), 43);
		CHECK(contents(deque) == std::vector<int>{ 0, 2, 42, 3, 4, 5, 43 });
	}
}

TEST_CASE("chunked_deque - lookup in a block whose live slots start and end anywhere", "[chunked_deque]")
{
	const auto checkEveryIndex = [](const auto& deque) {
		std::vector<int> indexed;
		for (size_t i = 0; i < deque.size(); ++i)
			indexed.push_back(deque[i]);

		REQUIRE(indexed == contents(deque));
	};

	const auto checkEveryRun = [&checkEveryIndex]<size_t BlockSize>(std::integral_constant<size_t, BlockSize>) {
		for (size_t first = 0; first < BlockSize; ++first)
		{
			for (size_t pastLast = first + 1; pastLast <= BlockSize; ++pastLast)
			{
				chunked_deque<int, BlockSize> deque;
				for (size_t slot = 0; slot < BlockSize; ++slot)
					deque.push_back(static_cast<int>(slot));

				deque.remove_if([first, pastLast](int slot) { return static_cast<size_t>(slot) < first || static_cast<size_t>(slot) >= pastLast; });
				checkEveryIndex(deque);

				// A gap inside the run: the elements below it and above it are found differently
				if (deque.size() > 2)
				{
					deque.erase(iteratorAt(deque, deque.size() / 2));
					checkEveryIndex(deque);
				}
			}
		}
	};

	checkEveryRun(std::integral_constant<size_t, 5>{});
	checkEveryRun(std::integral_constant<size_t, 64>{});
}

TEST_CASE("chunked_deque - lookup across blocks without gaps and with a gap anywhere", "[chunked_deque]")
{
	// Four blocks, less the given number of elements popped from each end. BlockSize pops leave an empty block at that end.
	const auto makeDeque = []<size_t BlockSize>(std::integral_constant<size_t, BlockSize>, size_t missingAtFront, size_t missingAtBack) {
		chunked_deque<int, BlockSize> deque;
		for (size_t i = 0; i < 4 * BlockSize; ++i)
			deque.push_back(static_cast<int>(i));
		for (size_t i = 0; i < missingAtFront; ++i)
			deque.pop_front();
		for (size_t i = 0; i < missingAtBack; ++i)
			deque.pop_back();
		return deque;
	};

	const auto checkEveryIndex = [](const auto& deque) {
		std::vector<int> indexed;
		for (size_t i = 0; i < deque.size(); ++i)
		{
			indexed.push_back(deque[i]);
			REQUIRE(*deque.nth(i) == indexed.back());
		}

		REQUIRE(indexed == contents(deque));
	};

	const auto checkEveryGap = [&]<size_t BlockSize>(std::integral_constant<size_t, BlockSize> blockSize) {
		for (size_t missingAtFront = 0; missingAtFront <= BlockSize; ++missingAtFront)
		{
			for (size_t missingAtBack = 0; missingAtBack <= BlockSize; ++missingAtBack)
			{
				const auto withoutGaps = makeDeque(blockSize, missingAtFront, missingAtBack);
				checkEveryIndex(withoutGaps);

				for (size_t erasedIndex = 0; erasedIndex < withoutGaps.size(); ++erasedIndex)
				{
					auto deque = makeDeque(blockSize, missingAtFront, missingAtBack);
					deque.erase(deque.nth(erasedIndex));
					checkEveryIndex(deque);
				}
			}
		}
	};

	checkEveryGap(std::integral_constant<size_t, 1>{});
	checkEveryGap(std::integral_constant<size_t, 2>{});
	checkEveryGap(std::integral_constant<size_t, 5>{});

	// Every gap would take minutes with the default block size
	const std::integral_constant<size_t, 64> defaultBlockSize;
	for (const size_t missingAtFront : { size_t{ 0 }, size_t{ 1 }, size_t{ 63 }, size_t{ 64 } })
	{
		for (const size_t missingAtBack : { size_t{ 0 }, size_t{ 1 }, size_t{ 63 }, size_t{ 64 } })
		{
			auto deque = makeDeque(defaultBlockSize, missingAtFront, missingAtBack);
			checkEveryIndex(deque);
			deque.erase(deque.nth(deque.size() / 2));
			checkEveryIndex(deque);
		}
	}
}

TEST_CASE("chunked_deque - for_each", "[chunked_deque]")
{
	const auto visited = [](const auto& deque) {
		std::vector<int> values;
		deque.for_each([&values](const auto& item) { values.push_back(static_cast<int>(item)); });
		return values;
	};

	SECTION("an empty container")
	{
		chunked_deque<int, 4> deque;
		CHECK(visited(deque).empty());
		deque.push_back(1);
		deque.pop_back();
		CHECK(visited(deque).empty());
	}

	SECTION("visits full blocks, gaps and emptied blocks in order")
	{
		chunked_deque<int, 4> deque;
		for (int value = 0; value < 24; ++value)
			deque.push_back(value);

		deque.push_front(-1);
		CHECK(visited(deque) == contents(deque));

		// Empties a block, leaves one with a gap and one with its first slot free
		deque.remove_if([](int value) { return (value >= 4 && value < 8) || value == 9 || value == 12; });
		CHECK(visited(deque) == contents(deque));
	}

	SECTION("64-slot blocks")
	{
		chunked_deque<int> deque;
		for (int value = 0; value < 200; ++value)
			deque.push_back(value);

		CHECK(visited(deque) == contents(deque));
		deque.remove_if([](int value) { return value >= 64 && value % 3 == 0; });
		CHECK(visited(deque) == contents(deque));
	}

	SECTION("elements are writable through a non-const container")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 1, 2, 3, 4, 5, 6 });
		eraseValue(deque, 2);
		deque.for_each([](int& item) { item *= 10; });
		CHECK(contents(deque) == std::vector<int>{ 10, 30, 40, 50, 60 });
	}
}

TEST_CASE("chunked_deque - block size edges", "[chunked_deque]")
{
	SECTION("One slot per block")
	{
		chunked_deque<int, 1> deque;
		fillBack(deque, { 1, 2, 3 });
		deque.push_front(0);
		CHECK(contents(deque) == std::vector<int>{ 0, 1, 2, 3 });

		deque.insert(iteratorAt(deque, 2), 9); // No room anywhere: every insertion splits
		CHECK(contents(deque) == std::vector<int>{ 0, 1, 9, 2, 3 });

		deque.pop_back();
		deque.pop_front();
		CHECK(contents(deque) == std::vector<int>{ 1, 9, 2 });
	}

	SECTION("A full 64-slot mask")
	{
		chunked_deque<int, 64> deque;
		for (int value = 0; value < 64; ++value)
			deque.push_back(value);

		CHECK(deque.size() == 64);
		CHECK(deque.back() == 63); // The highest bit of the mask

		deque.push_back(64); // Starts a second block
		CHECK(deque.back() == 64);

		deque.pop_back();
		CHECK(deque.back() == 63);

		deque.insert(iteratorAt(deque, 63), 99); // The first block is full, so this splits it
		CHECK(deque.size() == 65);
		CHECK(*iteratorAt(deque, 62) == 62);
		CHECK(*iteratorAt(deque, 63) == 99);
		CHECK(*iteratorAt(deque, 64) == 63);
	}
}

TEST_CASE("chunked_deque - the block map grows and wraps", "[chunked_deque]")
{
	chunked_deque<int, 1> deque; // One block per element, so the map is exercised hard

	// Cycling pushes and pops walks the map's head around the ring before it has to grow
	for (int round = 0; round < 40; ++round)
	{
		deque.push_back(round);
		if (round % 3 != 0)
			deque.pop_front();
	}

	for (int value = 100; value < 140; ++value)
		deque.push_back(value);

	// 40 pushes against 26 pops, and the pops take the oldest: the last 14 of the first run survive
	std::vector<int> expected;
	for (int round = 26; round < 40; ++round)
		expected.push_back(round);
	for (int value = 100; value < 140; ++value)
		expected.push_back(value);

	CHECK(contents(deque) == expected);
	CHECK(deque.size() == expected.size());
}

TEST_CASE("chunked_deque - reserve", "[chunked_deque]")
{
	SECTION("Allocates the blocks up front and keeps them through a drain")
	{
		chunked_deque<int, 4> deque;
		deque.reserve(40);

		const size_t reservedBlocks = deque.allocated_block_count();
		CHECK(reservedBlocks >= 10);

		for (int value = 0; value < 40; ++value)
			deque.push_back(value);

		CHECK(deque.size() == 40);
		CHECK(deque.allocated_block_count() == reservedBlocks); // Nothing more was needed

		while (!deque.empty())
			deque.pop_front();

		CHECK(deque.allocated_block_count() == reservedBlocks); // And nothing was given back

		for (int value = 0; value < 40; ++value)
			deque.push_front(value);

		CHECK(deque.size() == 40);
		CHECK(deque.allocated_block_count() == reservedBlocks); // Refilling from the other end also fits
	}

	SECTION("Covers a container that already holds elements")
	{
		chunked_deque<int, 4> deque;
		fillBack(deque, { 1, 2, 3, 4, 5 });
		deque.reserve(100);

		const size_t reservedBlocks = deque.allocated_block_count();
		for (int value = 6; value <= 100; ++value)
			deque.push_back(value);

		CHECK(deque.allocated_block_count() == reservedBlocks);
		CHECK(deque.size() == 100);
		CHECK(deque.front() == 1);
		CHECK(deque.back() == 100);
	}

	SECTION("Asking for less than is already held changes nothing")
	{
		chunked_deque<int, 4> deque;
		deque.reserve(100);
		const size_t reservedBlocks = deque.allocated_block_count();

		deque.reserve(10);
		CHECK(deque.allocated_block_count() == reservedBlocks);

		deque.reserve(0);
		CHECK(deque.allocated_block_count() == reservedBlocks);
	}

	SECTION("reserve(0) on a fresh container allocates nothing")
	{
		chunked_deque<int, 4> deque;
		deque.reserve(0);
		CHECK(deque.allocated_block_count() == 0);
	}

	SECTION("shrink_to_fit gives the reserve back")
	{
		chunked_deque<int, 4> deque;
		deque.reserve(100);
		CHECK(deque.allocated_block_count() > 1);

		deque.shrink_to_fit();
		CHECK(deque.allocated_block_count() == 0);

		fillBack(deque, { 1, 2, 3, 4, 5, 6, 7, 8, 9 });
		CHECK(contents(deque) == std::vector<int>{ 1, 2, 3, 4, 5, 6, 7, 8, 9 });

		// Back to retaining a single block, so draining releases all but one
		while (!deque.empty())
			deque.pop_back();

		CHECK(deque.allocated_block_count() == 1);
	}

	SECTION("Elements outlive it unharmed")
	{
		tracked::reset();
		{
			chunked_deque<tracked, 4> deque;
			for (int value = 0; value < 10; ++value)
				deque.emplace_back(value);

			deque.reserve(200);
			CHECK(tracked::liveCount == 10);
			CHECK(contents(deque) == std::vector<int>{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 });

			deque.shrink_to_fit();
			CHECK(contents(deque) == std::vector<int>{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 });
		}

		CHECK(tracked::liveCount == 0);
	}

	SECTION("Swap carries the reserve with the container")
	{
		chunked_deque<int, 4> reserved;
		reserved.reserve(100);
		const size_t reservedBlocks = reserved.allocated_block_count();

		chunked_deque<int, 4> plain;
		plain.swap(reserved);

		CHECK(plain.allocated_block_count() == reservedBlocks);
		CHECK(reserved.allocated_block_count() == 0);
	}
}

TEST_CASE("chunked_deque - copy / move / swap", "[chunked_deque]")
{
	chunked_deque<int, 3> source;
	fillBack(source, { 1, 2, 3, 4, 5 });

	SECTION("Copy construction")
	{
		chunked_deque<int, 3> copy{ source };
		CHECK(contents(copy) == contents(source));
		copy.push_back(6);
		CHECK(source.size() == 5); // Independent storage
	}

	SECTION("A copy has no gaps, whatever the source has")
	{
		// int is copied by blocks, tracked one by one
		const auto check = []<typename T>(std::type_identity<T>) {
			chunked_deque<T, 4> gappy;
			for (int value = 0; value < 30; ++value)
				gappy.push_back(T{ value });

			gappy.push_front(T{ -1 }); // Takes the last slot of a new block: the full blocks after it straddle two blocks of the copy

			// Leaves an empty block, a block with a gap, one with its first two slots free, and full blocks around them
			gappy.remove_if([](const T& item) {
				const int value = static_cast<int>(item);
				return (value >= 8 && value < 12) || value == 13 || value == 20 || value == 21;
			});

			chunked_deque<T, 4> copy{ gappy };
			REQUIRE(copy.size() == gappy.size());
			CHECK(contents(copy) == contents(gappy));
			CHECK(contentsReversed(copy) == contentsReversed(gappy));
			CHECK(copy.allocated_block_count() == (gappy.size() + 3) / 4);

			copy.push_back(T{ 100 });
			copy.push_front(T{ -100 });
			CHECK(copy.size() == gappy.size() + 2);
			CHECK(static_cast<int>(copy.back()) == 100);
			CHECK(static_cast<int>(copy.front()) == -100);
		};

		check(std::type_identity<int>{});
		check(std::type_identity<tracked>{});
	}

	SECTION("A copy of full 64-slot blocks")
	{
		chunked_deque<int> full;
		for (int value = 0; value < 200; ++value)
			full.push_back(value);

		const chunked_deque<int> copy{ full };
		CHECK(contents(copy) == contents(full));
		CHECK(copy.allocated_block_count() == 4);
	}

	SECTION("A copy of an empty container allocates nothing")
	{
		source.clear();
		const chunked_deque<int, 3> copy{ source };
		CHECK(copy.empty());
		CHECK(copy.allocated_block_count() == 0);
	}

	SECTION("Copy assignment")
	{
		chunked_deque<int, 3> copy;
		fillBack(copy, { 9, 9, 9, 9, 9, 9, 9 });
		copy = source;
		CHECK(contents(copy) == std::vector<int>{ 1, 2, 3, 4, 5 });
	}

	SECTION("Self-assignment leaves the container intact")
	{
		const auto& self = source;
		source = self;
		CHECK(contents(source) == std::vector<int>{ 1, 2, 3, 4, 5 });
	}

	SECTION("Move construction empties the source")
	{
		chunked_deque<int, 3> moved{ std::move(source) };
		CHECK(contents(moved) == std::vector<int>{ 1, 2, 3, 4, 5 });
		CHECK(source.empty());
	}

	SECTION("Move assignment releases what the target held")
	{
		chunked_deque<int, 3> target;
		fillBack(target, { 7, 8 });
		target = std::move(source);
		CHECK(contents(target) == std::vector<int>{ 1, 2, 3, 4, 5 });
		CHECK(source.empty());
	}

	SECTION("Self-move-assignment keeps the elements")
	{
		auto* self = &source; // Through a pointer, or the compiler diagnoses the self-move at the call site
		source = std::move(*self);
		CHECK(contents(source) == std::vector<int>{ 1, 2, 3, 4, 5 });
	}

	SECTION("Swap")
	{
		chunked_deque<int, 3> other;
		fillBack(other, { 7, 8 });
		source.swap(other);
		CHECK(contents(source) == std::vector<int>{ 7, 8 });
		CHECK(contents(other) == std::vector<int>{ 1, 2, 3, 4, 5 });
	}
}

TEST_CASE("chunked_deque - element lifetime", "[chunked_deque]")
{
	tracked::reset();

	SECTION("Everything is destroyed with the container")
	{
		{
			chunked_deque<tracked, 4> deque;
			for (int value = 0; value < 20; ++value)
				deque.push_back(tracked{ value });

			CHECK(tracked::liveCount == 20);
		}

		CHECK(tracked::liveCount == 0);
	}

	SECTION("clear() destroys everything and leaves a usable container")
	{
		chunked_deque<tracked, 4> deque;
		for (int value = 0; value < 10; ++value)
			deque.emplace_back(value);

		deque.clear();
		CHECK(tracked::liveCount == 0);
		CHECK(deque.empty());

		deque.emplace_back(1);
		CHECK(tracked::liveCount == 1);
	}

	SECTION("Erasure and popping destroy exactly one element each")
	{
		chunked_deque<tracked, 3> deque;
		for (int value = 0; value < 9; ++value)
			deque.emplace_back(value);

		deque.pop_front();
		deque.pop_back();
		deque.erase(iteratorAt(deque, 3));
		CHECK(tracked::liveCount == 6);
		CHECK(deque.size() == 6);

		deque.remove_if([](const tracked& item) { return item.value % 2 == 0; });
		CHECK(tracked::liveCount == static_cast<int>(deque.size()));
	}

	SECTION("A shift moves few elements, a split takes over when the free slot is far")
	{
		// 32 slots: at most 8 elements are shifted. 20 elements leave slots 20 to 31 free.
		for (const auto& [insertAt, relocatedCount, blockCount] : { std::tuple{ size_t{ 12 }, 8, size_t{ 1 } }, std::tuple{ size_t{ 11 }, 9, size_t{ 2 } } })
		{
			CAPTURE(insertAt);
			chunked_deque<tracked, 32> deque;
			for (int value = 0; value < 20; ++value)
				deque.emplace_back(value);

			tracked::moveCount = 0;
			deque.emplace(iteratorAt(deque, insertAt), 99);
			// A shift also moves the new element into its slot, a split constructs it there
			CHECK(tracked::moveCount == relocatedCount + (blockCount == 1 ? 1 : 0));
			CHECK(deque.allocated_block_count() == blockCount);
			CHECK(tracked::liveCount == 21);
		}
	}

	SECTION("A split moves the smaller part of the block once per element")
	{
		// Before index 1, one element lies below the split; before index 3, one from it upwards; before index 2, two
		// either way, and a tie moves the upper part
		for (const auto& [insertAt, relocatedCount] : { std::pair{ size_t{ 1 }, 1 }, std::pair{ size_t{ 3 }, 1 }, std::pair{ size_t{ 2 }, 2 } })
		{
			CAPTURE(insertAt);
			chunked_deque<tracked, 4> deque;
			for (int value = 0; value < 4; ++value)
				deque.emplace_back(value);

			tracked::moveCount = 0;
			deque.insert(iteratorAt(deque, insertAt), tracked{ 9 });
			CHECK(tracked::moveCount == relocatedCount + 1); // Plus the inserted element, moved in once
			CHECK(tracked::liveCount == 5);

			std::vector<int> expected{ 0, 1, 2, 3 };
			expected.insert(expected.begin() + static_cast<ptrdiff_t>(insertAt), 9);
			CHECK(contents(deque) == expected);
		}
	}

	CHECK(tracked::liveCount == 0);
}

TEST_CASE("chunked_deque - a move-only element type", "[chunked_deque]")
{
	chunked_deque<move_only, 2> deque;
	for (int value = 0; value < 5; ++value)
		deque.push_back(move_only{ value });

	deque.emplace_front(99);
	CHECK(deque.size() == 6);
	CHECK(contents(deque) == std::vector<int>{ 99, 0, 1, 2, 3, 4 });

	deque.erase(iteratorAt(deque, 2));
	CHECK(contents(deque) == std::vector<int>{ 99, 0, 2, 3, 4 });

	chunked_deque<move_only, 2> moved{ std::move(deque) };
	CHECK(moved.size() == 5);
}

TEST_CASE("chunked_deque - a throwing constructor leaves the container unchanged", "[chunked_deque]")
{
	chunked_deque<throws_on_nth, 2> deque;
	throws_on_nth::constructionsUntilThrow = -1;
	const auto fill = [&deque](int count) {
		for (int value = 0; value < count; ++value)
			deque.emplace_back(value);
	};

	// The retained spare block is released first, so only blocks the map still holds are counted
	const auto blocksInUse = [&deque] {
		deque.shrink_to_fit();
		return deque.allocated_block_count();
	};

	SECTION("Into a free slot of the last block")
	{
		fill(3); // The second block holds one element
		throws_on_nth::constructionsUntilThrow = 0;
		CHECK_THROWS_AS(deque.emplace_back(9), std::runtime_error);
		CHECK(contents(deque) == std::vector<int>{ 0, 1, 2 });
		CHECK(blocksInUse() == 2);
	}

	SECTION("At the back, when a new block is needed")
	{
		fill(4);
		throws_on_nth::constructionsUntilThrow = 0;
		CHECK_THROWS_AS(deque.emplace_back(9), std::runtime_error);
		CHECK(contents(deque) == std::vector<int>{ 0, 1, 2, 3 });
		CHECK(blocksInUse() == 2);
	}

	SECTION("At the front, when a new block is needed")
	{
		fill(4);
		throws_on_nth::constructionsUntilThrow = 0;
		CHECK_THROWS_AS(deque.emplace_front(9), std::runtime_error);
		CHECK(contents(deque) == std::vector<int>{ 0, 1, 2, 3 });
		CHECK(blocksInUse() == 2);
	}

	SECTION("Into an empty container")
	{
		throws_on_nth::constructionsUntilThrow = 0;
		CHECK_THROWS_AS(deque.emplace_back(9), std::runtime_error);
		CHECK(deque.empty());
		CHECK(deque.begin() == deque.end());
		CHECK(blocksInUse() == 0);
	}

	SECTION("From an insertion that has to shift elements")
	{
		chunked_deque<throws_on_nth, 8> items;
		for (int value = 0; value < 4; ++value)
			items.emplace_back(value);

		throws_on_nth::constructionsUntilThrow = 0;
		CHECK_THROWS_AS(items.emplace(iteratorAt(items, 3), 9), std::runtime_error);
		CHECK(contents(items) == std::vector<int>{ 0, 1, 2, 3 });
	}

	SECTION("From an insertion that has to split a block")
	{
		fill(4);
		throws_on_nth::constructionsUntilThrow = 0;
		CHECK_THROWS_AS(deque.emplace(iteratorAt(deque, 1), 9), std::runtime_error);
		CHECK(contents(deque) == std::vector<int>{ 0, 1, 2, 3 });
		CHECK(blocksInUse() == 2); // The new element is constructed before the split moves anything
	}

	throws_on_nth::constructionsUntilThrow = -1;
	const size_t sizeAfterThrow = deque.size();
	deque.emplace_back(100);
	CHECK(deque.size() == sizeAfterThrow + 1);
	CHECK(deque.back().value == 100);
}

TEST_CASE("chunked_deque - over-aligned elements", "[chunked_deque]")
{
	chunked_deque<over_aligned, 4> deque;
	for (int value = 0; value < 10; ++value)
		deque.push_back(over_aligned{ value });

	for (const over_aligned& item : deque)
		CHECK(reinterpret_cast<uintptr_t>(&item) % alignof(over_aligned) == 0);

	CHECK(contents(deque) == std::vector<int>{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 });
}

TEST_CASE("chunked_deque - randomized comparison against std::list", "[chunked_deque]")
{
	// Block sizes chosen for the edges (1, 64) and for values that are neither powers of two nor divisors of
	// the operation counts, so boundaries land at varying offsets.
	for (unsigned seed = 1; seed <= 4; ++seed)
	{
		compareAgainstList<1>(seed, 300);
		compareAgainstList<2>(seed, 300);
		compareAgainstList<3>(seed, 400);
		compareAgainstList<8>(seed, 500);
		compareAgainstList<64>(seed, 500);
	}
}
