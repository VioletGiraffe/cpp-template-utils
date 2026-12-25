#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "container/flat_map.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <ranges>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

	struct counted_key
	{
		int value;
		static inline int equality_calls = 0;

		// Never called unless a container compares keys by ==
		[[maybe_unused]] friend bool operator==(const counted_key& left, const counted_key& right)
		{
			++equality_calls;
			return left.value == right.value;
		}
	};

	struct counted_less
	{
		static inline int calls = 0;

		bool operator()(const counted_key& left, const counted_key& right) const
		{
			++calls;
			return left.value < right.value;
		}
	};

	struct ordered_only_key
	{
		int value;
	};

	struct ordered_only_less
	{
		bool operator()(const ordered_only_key& left, const ordered_only_key& right) const { return left.value < right.value; }
	};

	struct directional_less
	{
		bool descending = false;

		bool operator()(int left, int right) const { return descending ? left > right : left < right; }
	};

	// tag is invisible to tagged_less, so equivalent values stay distinguishable
	struct tagged_value
	{
		int key;
		int tag;
	};

	struct tagged_less
	{
		bool operator()(const tagged_value& left, const tagged_value& right) const { return left.key < right.key; }
	};

	struct move_only_value
	{
		explicit move_only_value(int value): value(value) {}
		move_only_value() = delete;
		move_only_value(const move_only_value&) = delete;
		move_only_value& operator=(const move_only_value&) = delete;

		move_only_value(move_only_value&& other) noexcept: value(other.value) { other.value = -1; }
		move_only_value& operator=(move_only_value&& other) noexcept
		{
			value = other.value;
			other.value = -1;
			return *this;
		}

		friend bool operator<(const move_only_value& left, const move_only_value& right) { return left.value < right.value; }

		int value;
	};

	struct throwing_value
	{
		struct construction_failed {};

		static constexpr int poison = -1;

		explicit throwing_value(int value): value(value)
		{
			if (value == poison)
				throw construction_failed{};
		}

		int value;
	};

	struct throwing_less
	{
		bool operator()(const throwing_value& left, const throwing_value& right) const { return left.value < right.value; }
	};

	// Counts relocations, so a test can tell placing a batch in situ from one that materializes temporaries
	struct counted_move
	{
		static inline int moves = 0;

		explicit counted_move(int value): value(value) {}
		counted_move(const counted_move&) = delete;
		counted_move& operator=(const counted_move&) = delete;

		counted_move(counted_move&& other) noexcept: value(other.value) { ++moves; }
		counted_move& operator=(counted_move&& other) noexcept { value = other.value; ++moves; return *this; }

		friend bool operator<(const counted_move& left, const counted_move& right) { return left.value < right.value; }

		int value;
	};

	struct comparison_failed {};

	// The comparator is the throw site reachable from inside end_batch(), so arming it fails the merge itself
	struct armable_less
	{
		static inline int comparisons_until_throw = -1; // Negative: disarmed

		bool operator()(int left, int right) const
		{
			if (comparisons_until_throw >= 0 && comparisons_until_throw-- == 0)
				throw comparison_failed{};
			return left < right;
		}
	};

	// Coarser than std::string's ==
	struct case_insensitive_less
	{
		bool operator()(const std::string& left, const std::string& right) const
		{
			return std::lexicographical_compare(left.begin(), left.end(), right.begin(), right.end(),
				[](unsigned char l, unsigned char r) { return std::tolower(l) < std::tolower(r); });
		}
	};

	struct converted_key
	{
		static inline int conversions = 0;

		converted_key(int value): value(value) { ++conversions; }

		int value;
	};

	struct converted_less
	{
		bool operator()(const converted_key& left, const converted_key& right) const { return left.value < right.value; }
	};

	// Orders whole pairs, and matches an int to every pair with that first member
	struct first_member_less
	{
		using is_transparent = void;

		bool operator()(const std::pair<int, int>& left, const std::pair<int, int>& right) const { return left < right; }
		bool operator()(const std::pair<int, int>& left, int right) const { return left.first < right; }
		bool operator()(int left, const std::pair<int, int>& right) const { return left < right.first; }
	};

	struct armed_failure {};

	// One countdown for every comparison, copy, move and predicate call of the armed types, so that each can be made the one that throws
	struct throw_countdown
	{
		static inline int operations_left = -1; // Negative: disarmed

		static void tick()
		{
			if (operations_left >= 0 && operations_left-- == 0)
				throw armed_failure{};
		}
	};

	// Without a copy constructor, std::vector gives no guarantee when relocating an element throws
	template <bool Copyable>
	struct armed_value
	{
		static constexpr int moved_from = -1;

		armed_value(int value): value(value) {}

		armed_value(const armed_value& other) requires Copyable { throw_countdown::tick(); value = other.value; }
		armed_value(armed_value&& other) { throw_countdown::tick(); value = std::exchange(other.value, moved_from); }
		armed_value& operator=(const armed_value& other) requires Copyable { throw_countdown::tick(); value = other.value; return *this; }
		armed_value& operator=(armed_value&& other) { throw_countdown::tick(); value = std::exchange(other.value, moved_from); return *this; }

		int value = moved_from;
	};

	struct armed_less
	{
		template <bool Copyable>
		bool operator()(const armed_value<Copyable>& left, const armed_value<Copyable>& right) const
		{
			throw_countdown::tick();
			return left.value < right.value;
		}
	};

	struct unswappable_less
	{
		bool descending = false;

		bool operator()(int left, int right) const { return descending ? left > right : left < right; }
		friend void swap(unswappable_less&, unswappable_less&) { throw armed_failure{}; }
	};

	template <bool Copyable>
	[[nodiscard]] std::vector<int> plain_values(const std::vector<armed_value<Copyable>>& armed)
	{
		std::vector<int> plain;
		for (const auto& element : armed)
			plain.push_back(element.value);
		return plain;
	}

	template <bool Copyable>
	[[nodiscard]] auto contents(const flat_map<armed_value<Copyable>, armed_value<Copyable>, armed_less>& map)
	{
		return std::pair{ plain_values(map.keys()), plain_values(map.values()) };
	}

	template <bool Copyable>
	[[nodiscard]] auto contents(const flat_set<armed_value<Copyable>, armed_less>& set) { return plain_values(set.keys()); }

	// Repeats the operation on a fresh container, making its first, second, third... step throw, until it completes
	template <typename MakeContainer, typename Operation>
	void check_every_throw_point(MakeContainer make_container, Operation operation)
	{
		for (int throw_point = 0;; ++throw_point) {
			auto container = make_container();
			const auto before = contents(container);

			bool completed = true;
			throw_countdown::operations_left = throw_point;
			try {
				operation(container);
			} catch (const armed_failure&) {
				completed = false;
			}
			throw_countdown::operations_left = -1;

			if (completed) {
				CHECK(throw_point > 0);
				return;
			}

			CAPTURE(throw_point);
			REQUIRE_FALSE(container.batch_open());
			if (!container.empty())
				REQUIRE(contents(container) == before);

			// Still in working order
			if constexpr (requires { container.values(); }) {
				REQUIRE(container.values().size() == container.size());
				REQUIRE(container.try_emplace(100, 1000).second);
				REQUIRE(container.at(100).value == 1000);
			} else {
				REQUIRE(container.insert(100).second);
				REQUIRE(container.contains(100));
			}
		}
	}

	template <typename Container>
	void end_batch_or_abort(Container& container)
	{
		try {
			container.end_batch();
		} catch (const armed_failure&) {
			if (container.batch_open())
				container.abort_batch();
			throw;
		}
	}

	template <typename Map>
	concept writable_entry = requires(Map map) { map.begin()->second = true; };

	// Parameterized on the container so the call stays dependent: MSVC diagnoses a ref-qualifier mismatch on a
	// concrete type eagerly, instead of letting the requires-expression report false
	template <typename Container>
	concept extractable_as_lvalue = requires(Container& container) { container.extract(); };

	template <typename Container>
	concept extractable_as_rvalue = requires(Container& container) { std::move(container).extract(); };

} // namespace

TEST_CASE("flat_map supports pair-like random-access iteration", "[flat-map]")
{
	flat_map<int, std::string> map{ { 3, "three" }, { 1, "one" }, { 2, "two" } };

	static_assert(std::random_access_iterator<decltype(map.begin())>);
	CHECK(map.begin()->first == 1);
	CHECK(map.begin()->second == "one");
	CHECK(map.begin().key() == 1);
	CHECK(map.begin().value() == "one");

	map.begin()->second = "changed";
	CHECK(map.at(1) == "changed");
	auto [first_key, first_value] = *map.begin();
	first_value = "changed again";
	CHECK(first_key == 1);
	CHECK(map.at(1) == "changed again");

	const auto& const_map = map;
	CHECK((const_map.end() - const_map.begin()) == 3);
	CHECK((const_map.begin() + 2)->first == 3);
	CHECK(std::find(const_map.begin(), const_map.end(), std::pair<int, std::string>{ 2, "two" }) == const_map.begin() + 1);

	const std::vector<std::pair<int, std::string>> copied(const_map.begin(), const_map.end());
	CHECK((copied == std::vector<std::pair<int, std::string>>{ { 1, "changed again" }, { 2, "two" }, { 3, "three" } }));
}

TEST_CASE("flat containers compare keys and mapped values", "[flat-map][flat-set]")
{
	const flat_map<int, std::string> map{ { 2, "two" }, { 1, "one" } };
	CHECK((map == flat_map<int, std::string>{ { 1, "one" }, { 2, "two" } }));
	CHECK_FALSE((map == flat_map<int, std::string>{ { 1, "one" }, { 2, "changed" } }));
	CHECK_FALSE((map == flat_map<int, std::string>{ { 1, "one" } }));

	const flat_set<int> set{ 2, 1 };
	CHECK((set == flat_set<int>{ 1, 2 }));
	CHECK_FALSE((set == flat_set<int>{ 1, 3 }));
}

TEST_CASE("flat containers detect duplicates through the comparator alone", "[flat-map][flat-set]")
{
	flat_map<counted_key, int, counted_less> map;
	map.try_emplace(counted_key{ 1 }, 10);
	counted_key::equality_calls = 0;
	counted_less::calls = 0;
	CHECK_FALSE(map.try_emplace(counted_key{ 1 }, 20).second);
	CHECK(counted_key::equality_calls == 0);
	CHECK(counted_less::calls == 2);

	flat_set<counted_key, counted_less> set;
	set.insert(counted_key{ 1 });
	counted_key::equality_calls = 0;
	counted_less::calls = 0;
	CHECK_FALSE(set.insert(counted_key{ 1 }).second);
	CHECK(counted_key::equality_calls == 0);
	CHECK(counted_less::calls == 2);
}

TEST_CASE("flat containers treat keys tied by the comparator as duplicates even when they are not equal", "[flat-map][flat-set]")
{
	using entries = std::vector<std::pair<std::string, int>>;

	SECTION("single insertion and lookup")
	{
		flat_map<std::string, int, case_insensitive_less> map;
		CHECK(map.try_emplace("Key", 1).second);
		CHECK_FALSE(map.try_emplace("KEY", 2).second);
		CHECK_FALSE(map.insert_or_assign("key", 3).second);
		CHECK((map.keys() == std::vector<std::string>{ "Key" }));
		CHECK(map.at("kEY") == 3);
		CHECK(map.contains("key"));
		CHECK_FALSE(map.append_sorted_unique("KEY", 4));
		CHECK(map.erase("KEY") == 1);
		CHECK(map.empty());

		flat_set<std::string, case_insensitive_less> set{ "b", "A", "B", "a" };
		CHECK((set.keys() == std::vector<std::string>{ "A", "b" }));
		CHECK_FALSE(set.insert("a").second);
		CHECK_FALSE(set.append_sorted_unique("B"));
		CHECK(set.contains("B"));
	}

	SECTION("batches and merges: existing entries win, then the first incoming one")
	{
		flat_map<std::string, int, case_insensitive_less> map{ { "b", 1 }, { "d", 2 } };
		map.insert({ { "D", 3 }, { "c", 4 }, { "B", 5 }, { "C", 6 }, { "e", 7 }, { "E", 8 } });
		CHECK((map.keys() == std::vector<std::string>{ "b", "c", "d", "e" }));
		CHECK((map.values() == std::vector<int>{ 1, 4, 2, 7 }));

		const entries sorted{ { "A", 9 }, { "a", 10 }, { "C", 11 } };
		map.insert_sorted(sorted.begin(), sorted.end());
		CHECK((map.keys() == std::vector<std::string>{ "A", "b", "c", "d", "e" }));
		CHECK((map.values() == std::vector<int>{ 9, 1, 4, 2, 7 }));

		flat_set<std::string, case_insensitive_less> set{ "b", "d" };
		set.insert({ "D", "c", "B", "C", "e", "E" });
		CHECK((set.keys() == std::vector<std::string>{ "b", "c", "d", "e" }));
		set.merge(flat_set<std::string, case_insensitive_less>{ "A", "C" });
		CHECK((set.keys() == std::vector<std::string>{ "A", "b", "c", "d", "e" }));
	}
}

TEST_CASE("flat containers accept keys whose operator== does not compile", "[flat-map][flat-set]")
{
	// std::vector declares == for every element type, so a requires-expression reports it even here
	using key = std::vector<ordered_only_key>;
	const auto less = [](const key& left, const key& right) {
		return std::lexicographical_compare(left.begin(), left.end(), right.begin(), right.end(), ordered_only_less{});
	};

	flat_map<key, int, decltype(less)> map(less);
	CHECK(map.try_emplace(key{ { 2 } }, 20).second);
	CHECK(map.try_emplace(key{ { 1 } }, 10).second);
	CHECK_FALSE(map.try_emplace(key{ { 2 } }, 30).second);
	CHECK(map.at(key{ { 1 } }) == 10);

	const std::vector<key> keys{ { { 2 } }, { { 1 } }, { { 2 } } };
	const flat_set<key, decltype(less)> set(keys.begin(), keys.end(), less);
	CHECK(set.size() == 2);
	CHECK(set.contains(key{ { 2 } }));
}

TEST_CASE("flat container lookups compare signed and unsigned integers by value", "[flat-map][flat-set]")
{
	enum unsigned_number : unsigned { five = 5 };

	SECTION("negative keys, unsigned query")
	{
		const flat_map<int, int> map{ { -3, 1 }, { -2, 2 }, { -1, 3 }, { 5, 4 } };
		CHECK(map.contains(size_t{ 5 }));
		CHECK(map.contains(five));
		CHECK(map.at(5u) == 4);
		CHECK(map.find(size_t{ 5 }) == map.find(5));
		CHECK(map.count(size_t{ 5 }) == 1);
		CHECK_FALSE(map.contains(size_t{ 4 }));
		CHECK_FALSE(map.contains(std::numeric_limits<unsigned>::max()));
		CHECK(map.lower_bound(0u) == map.find(5));
		CHECK(map.upper_bound(0u) == map.find(5));
		CHECK(map.upper_bound(5u) == map.end());
		CHECK((map.equal_range(5u).second - map.equal_range(5u).first) == 1);

		flat_set<int> set{ -3, -2, -1, 5 };
		CHECK(set.contains(size_t{ 5 }));
		CHECK(set.lower_bound(0u) == set.find(5));
		CHECK(set.upper_bound(5u) == set.end());
		CHECK(set.erase(size_t{ 5 }) == 1);
		CHECK_FALSE(set.contains(5));
	}

	SECTION("std::ranges::less")
	{
		const flat_set<int, std::ranges::less> set{ -3, -1, 5 };
		CHECK(set.contains(size_t{ 5 }));
		CHECK(set.lower_bound(0u) == set.find(5));
	}

	SECTION("unsigned keys, negative query")
	{
		const flat_set<unsigned> set{ 0u, 5u, std::numeric_limits<unsigned>::max() };
		CHECK_FALSE(set.contains(-1));
		CHECK(set.contains(5));
		CHECK(set.lower_bound(-1) == set.begin());
		CHECK(set.upper_bound(-1) == set.begin());
	}

	SECTION("descending order")
	{
		const flat_set<int, std::greater<>> set{ -3, -1, 5 };
		CHECK(set.contains(size_t{ 5 }));
		CHECK(set.lower_bound(0u) == set.find(-1));

		const flat_set<int, std::ranges::greater> ranges_set{ -3, -1, 5 };
		CHECK(ranges_set.contains(size_t{ 5 }));
		CHECK(ranges_set.lower_bound(0u) == ranges_set.find(-1));
	}

	SECTION("a query that no key can equal is not converted to one that matches")
	{
		const flat_set<int> set{ 1, 2, 3, 5 };
		CHECK_FALSE(set.contains(2.5));
		CHECK(set.lower_bound(2.5) == set.find(3));
		CHECK_FALSE(set.contains(int64_t{ 4294967301 })); // 2^32 + 5
		CHECK_FALSE(set.contains(uint64_t{ 4294967301 }));
	}
}

TEST_CASE("flat containers search for a new number's place by its converted value", "[flat-map][flat-set]")
{
	flat_map<int, int> map{ { -3, 1 }, { -2, 2 }, { -1, 3 }, { 5, 4 } };
	CHECK_FALSE(map.try_emplace(5u, 99).second);
	CHECK_FALSE(map.insert_or_assign(5u, 50).second);
	CHECK(map.try_emplace(4u, 40).second);
	CHECK((map.keys() == std::vector<int>{ -3, -2, -1, 4, 5 }));
	CHECK((map.values() == std::vector<int>{ 1, 2, 3, 40, 50 }));
	CHECK_FALSE(map.append_sorted_unique(5u, 60));
	CHECK(map.append_sorted_unique(6u, 60));

	// The conversion changes the value: -1 sorts before every key, the unsigned maximum it becomes sorts last
	constexpr unsigned max = std::numeric_limits<unsigned>::max();
	flat_set<unsigned> set{ 5u };
	CHECK(set.append_sorted_unique(-1));
	CHECK_FALSE(set.append_sorted_unique(-1));
	CHECK_FALSE(set.insert(-1).second);
	CHECK((set.keys() == std::vector<unsigned>{ 5u, max }));

	flat_map<unsigned, int> unsigned_map{ { 5u, 50 } };
	CHECK(unsigned_map.try_emplace(-1, 1).second);
	CHECK_FALSE(unsigned_map.try_emplace(-1, 2).second);
	CHECK((unsigned_map.keys() == std::vector<unsigned>{ 5u, max }));

	// Checked at compile time: inserting a double into int keys makes MSVC warn about the narrowing
	static_assert(FlatContainerInternal::ConvertedBeforeInsertion<int, std::less<>, double>);
}

TEST_CASE("flat containers leave a rejected argument of another type untouched", "[flat-map][flat-set]")
{
	// Not transparent, so the argument is converted before the search
	using key = std::shared_ptr<const int>;
	const auto original = std::make_shared<int>(1);
	auto argument = original;

	flat_map<key, int, std::less<key>> map;
	map.try_emplace(original, 1);
	CHECK_FALSE(map.try_emplace(std::move(argument), 2).second);
	CHECK(argument == original);
	CHECK_FALSE(map.append_sorted_unique(std::move(argument), 2));
	CHECK(argument == original);

	flat_set<key, std::less<key>> set;
	set.insert(original);
	CHECK_FALSE(set.insert(std::move(argument)).second);
	CHECK(argument == original);
	CHECK_FALSE(set.append_sorted_unique(std::move(argument)));
	CHECK(argument == original);
}

TEST_CASE("flat containers convert an argument once for a comparator that is not transparent", "[flat-map][flat-set]")
{
	flat_map<converted_key, int, converted_less> map;
	flat_set<converted_key, converted_less> set;
	for (int value = 0; value < 100; ++value) {
		map.try_emplace(value, value);
		set.insert(value);
	}
	const auto& const_map = map;

	const auto conversions = [](auto&& operation) {
		converted_key::conversions = 0;
		operation();
		return converted_key::conversions;
	};

	CHECK(conversions([&] { CHECK(map.contains(42)); }) == 1);
	CHECK(conversions([&] { CHECK(map.find(42)->second == 42); }) == 1);
	CHECK(conversions([&] { CHECK(const_map.at(42) == 42); }) == 1);
	CHECK(conversions([&] { CHECK(map.lower_bound(42) == map.begin() + 42); }) == 1);
	CHECK(conversions([&] { CHECK(map.upper_bound(42) == map.begin() + 43); }) == 1);
	CHECK(conversions([&] { CHECK(map.count(42) == 1); }) == 1);
	CHECK(conversions([&] { CHECK_FALSE(map.try_emplace(42, 0).second); }) == 1);
	CHECK(conversions([&] { CHECK(map.try_emplace(1000, 0).second); }) == 1);
	CHECK(conversions([&] { CHECK(map.append_sorted_unique(1001, 0)); }) == 1);
	CHECK(conversions([&] { CHECK(map.erase(42) == 1); }) == 1);

	CHECK(conversions([&] { CHECK(set.contains(42)); }) == 1);
	CHECK(conversions([&] { CHECK_FALSE(set.insert(42).second); }) == 1);
	CHECK(conversions([&] { CHECK(set.insert(1000).second); }) == 1);
	CHECK(conversions([&] { CHECK(set.append_sorted_unique(1001)); }) == 1);
	CHECK(conversions([&] { CHECK(set.erase(42) == 1); }) == 1);
}

TEST_CASE("flat containers handle every key a transparent comparator matches", "[flat-map][flat-set]")
{
	using key = std::pair<int, int>;
	flat_map<key, int, first_member_less> map{ { { 1, 1 }, 11 }, { { 1, 2 }, 12 }, { { 2, 1 }, 21 }, { { 4, 1 }, 41 } };
	const auto& const_map = map;

	CHECK(map.contains(1));
	CHECK(map.find(1) == map.begin());
	CHECK(map.count(1) == 2);
	CHECK(map.count(2) == 1);
	CHECK(map.count(3) == 0);
	CHECK(map.equal_range(1).first == map.lower_bound(1));
	CHECK(map.equal_range(1).second == map.upper_bound(1));
	CHECK(const_map.equal_range(3).first == const_map.equal_range(3).second);
	CHECK(const_map.equal_range(4).second == const_map.end());
	CHECK(map.count(key{ 1, 2 }) == 1);

	CHECK(map.erase(1) == 2);
	CHECK(map.erase(3) == 0);
	CHECK((map.keys() == std::vector<key>{ { 2, 1 }, { 4, 1 } }));
	CHECK((map.values() == std::vector<int>{ 21, 41 }));

	flat_set<key, first_member_less> set{ { 1, 1 }, { 1, 2 }, { 2, 1 } };
	CHECK(set.count(1) == 2);
	CHECK(set.equal_range(1).second == set.upper_bound(1));
	CHECK(set.erase(1) == 2);
	CHECK((set.keys() == std::vector<key>{ { 2, 1 } }));
}

TEST_CASE("flat_map supports heterogeneous lookup", "[flat-map]")
{
	flat_map<std::string, int> map{ { "one", 1 }, { "two", 2 } };
	const auto position = map.find(std::string_view("two"));

	CHECK(position != map.end());
	CHECK(position->second == 2);
	CHECK(map.contains(std::string_view("one")));
}

TEST_CASE("flat_map merges sorted bulk insertion", "[flat-map]")
{
	flat_map<int, std::string> map{ { 2, "existing" }, { 4, "four" } };
	const std::vector<std::pair<int, std::string>> incoming{
		{ 1, "one" }, { 2, "replacement" }, { 3, "first three" }, { 3, "second three" }, { 5, "five" }
	};

	map.insert_sorted(incoming.begin(), incoming.end());

	const std::vector<std::pair<int, std::string>> expected{
		{ 1, "one" }, { 2, "existing" }, { 3, "first three" }, { 4, "four" }, { 5, "five" }
	};
	CHECK(std::equal(map.begin(), map.end(), expected.begin(), expected.end()));
}

TEST_CASE("flat_map appends strictly ordered unique values without consuming rejected values", "[flat-map]")
{
	flat_map<int, move_only_value> map;
	map.reserve(3);
	CHECK(map.append_sorted_unique(1, move_only_value(10)));
	CHECK(map.append_sorted_unique(3, move_only_value(30)));

	move_only_value duplicate(300);
	CHECK_FALSE(map.append_sorted_unique(3, std::move(duplicate)));
	CHECK(duplicate.value == 300);
	move_only_value rejected(20);
	CHECK_FALSE(map.append_sorted_unique(2, std::move(rejected)));
	CHECK(rejected.value == 20);
	CHECK(map.size() == 2);
	CHECK(map.at(1).value == 10);
	CHECK(map.at(3).value == 30);
}

TEST_CASE("flat_map bulk operations handle empty and non-overlapping ranges", "[flat-map]")
{
	flat_map<int, int> map;
	const std::vector<std::pair<int, int>> empty;
	map.insert_sorted(empty.begin(), empty.end());
	map.begin_batch();
	map.end_batch();
	CHECK(map.empty());

	const std::vector<std::pair<int, int>> initial{ { 10, 100 }, { 20, 200 } };
	map.insert_sorted(initial.begin(), initial.end());
	const std::vector<std::pair<int, int>> before{ { 1, 10 }, { 2, 20 } };
	map.insert_sorted(before.begin(), before.end());
	const std::vector<std::pair<int, int>> after{ { 30, 300 }, { 40, 400 } };
	map.insert_sorted(after.begin(), after.end());

	const std::vector<std::pair<int, int>> expected{ { 1, 10 }, { 2, 20 }, { 10, 100 }, { 20, 200 }, { 30, 300 }, { 40, 400 } };
	CHECK(std::equal(map.begin(), map.end(), expected.begin(), expected.end()));
}

TEST_CASE("flat_map batch insertion sorts only the appended tail before merging", "[flat-map]")
{
	flat_map<int, std::string> map{ { 2, "existing" }, { 5, "five" } };
	map.begin_batch();
	map.append_unsorted(4, "first four");
	map.append_unsorted(1, "one");
	map.append_unsorted(4, "second four");
	map.append_unsorted(2, "replacement");
	map.end_batch();

	const std::vector<std::pair<int, std::string>> expected{
		{ 1, "one" }, { 2, "existing" }, { 4, "first four" }, { 5, "five" }
	};
	CHECK(std::equal(map.begin(), map.end(), expected.begin(), expected.end()));
}

TEST_CASE("flat_map supports vector bool mapped references", "[flat-map]")
{
	flat_map<int, bool> map;
	map[1] = true;
	map.insert_or_assign(2, false);
	map.find(2)->second = true;

	CHECK(map.at(1));
	CHECK(map.at(2));
}

TEST_CASE("flat_map entries with bool values", "[flat-map]")
{
	using map_type = flat_map<int, bool>;
	map_type map{ { 1, false }, { 2, true } };
	const map_type& const_map = map;

	SECTION("value() outlives the entry it came from")
	{
		static_assert(!std::is_reference_v<decltype(map.begin()->value())> && !std::is_reference_v<decltype(const_map.begin()->value())>);
		static_assert(std::same_as<decltype(flat_map<int, int>{}.begin()->value()), int&>);
		static_assert(std::same_as<decltype(flat_map<int, int>{}.cbegin()->value()), const int&>);

		auto&& value = map.begin()->value();
		value = true;
		CHECK(map.at(1));
		map.begin()->value() = false;
		CHECK_FALSE(map.at(1));
	}

	SECTION("an entry of a const map can't be written to")
	{
		static_assert(writable_entry<map_type&> && !writable_entry<const map_type&>);
		static_assert(writable_entry<flat_map<int, int>&> && !writable_entry<const flat_map<int, int>&>);

		map.begin()->second = true;
		for (auto entry : map)
			entry.second = !entry.second;
		CHECK((map.values() == std::vector<bool>{ false, false }));
		CHECK_FALSE(const_map.begin()->second);
	}
}

TEMPLATE_TEST_CASE("flat_map entries convert to read-only entries and to pairs", "[flat-map]", int, bool, std::string)
{
	using map_type = flat_map<int, TestType>;
	map_type map;
	map.try_emplace(1);
	map.try_emplace(2);

	static_assert(std::is_convertible_v<typename map_type::reference, typename map_type::const_reference>);
	static_assert(!std::is_convertible_v<typename map_type::const_reference, typename map_type::reference>);

	const typename map_type::const_reference entry = *map.begin();
	CHECK(entry == *map.cbegin());
	CHECK(entry.first == 1);

	const std::map<int, TestType> std_map(map.begin(), map.end());
	CHECK(std_map == std::map<int, TestType>{ { 1, TestType{} }, { 2, TestType{} } });
	CHECK(std::map<int, TestType>(map.cbegin(), map.cend()) == std_map);
	const std::vector<std::pair<int, TestType>> pairs(map.begin(), map.end());
	CHECK(pairs.size() == 2);

	std::map<int, TestType> filled;
	filled.insert(*map.begin());
	filled.insert(map.cbegin(), map.cend());
	CHECK(filled == std_map);
}

TEST_CASE("flat_map entries with move-only values don't claim to convert to a pair", "[flat-map]")
{
	using map_type = flat_map<int, std::unique_ptr<int>>;
	static_assert(!std::is_convertible_v<map_type::reference, map_type::value_type>);
	static_assert(std::is_convertible_v<map_type::reference, map_type::const_reference>);
	static_assert(std::is_convertible_v<flat_map<int, int>::reference, flat_map<int, int>::value_type>);

	// Its copy constructor takes a mutable source, so only an entry of a mutable map converts
	struct mutable_copy
	{
		mutable_copy() = default;
		mutable_copy(mutable_copy&) {}
		mutable_copy(mutable_copy&&) = default;
		mutable_copy& operator=(mutable_copy&&) = default;
	};
	using mutable_copy_map = flat_map<int, mutable_copy>;
	static_assert(std::is_convertible_v<mutable_copy_map::reference, mutable_copy_map::value_type>);
	static_assert(!std::is_convertible_v<mutable_copy_map::const_reference, mutable_copy_map::value_type>);
	static_assert(std::random_access_iterator<mutable_copy_map::iterator> && std::random_access_iterator<mutable_copy_map::const_iterator>);
}

TEST_CASE("flat_map supports move-only non-default-constructible mapped values", "[flat-map]")
{
	flat_map<int, move_only_value> map;
	CHECK(map.try_emplace(2, 20).second);

	move_only_value unused_duplicate(200);
	CHECK_FALSE(map.try_emplace(2, std::move(unused_duplicate)).second);
	CHECK(unused_duplicate.value == 200);

	map.begin_batch();
	map.append_unsorted(1, move_only_value(10));
	map.append_unsorted(2, move_only_value(200));
	map.end_batch();
	CHECK(map.at(1).value == 10);
	CHECK(map.at(2).value == 20);

	std::vector<std::pair<int, move_only_value>> incoming;
	incoming.emplace_back(0, move_only_value(0));
	incoming.emplace_back(3, move_only_value(30));
	map.insert_sorted(std::make_move_iterator(incoming.begin()), std::make_move_iterator(incoming.end()));
	CHECK(map.at(0).value == 0);
	CHECK(map.at(3).value == 30);

	move_only_value replacement(22);
	CHECK_FALSE(map.insert_or_assign(2, std::move(replacement)).second);
	CHECK(replacement.value == -1);
	CHECK(map.at(2).value == 22);
}

TEST_CASE("flat_map lookup and erasure cover boundaries", "[flat-map]")
{
	flat_map<int, int> map{ { 1, 10 }, { 3, 30 }, { 5, 50 }, { 7, 70 } };
	CHECK(map.lower_bound(0) == map.begin());
	CHECK(map.lower_bound(2)->first == 3);
	CHECK(map.upper_bound(3)->first == 5);
	CHECK(map.lower_bound(8) == map.end());
	CHECK(map.count(5) == 1);
	CHECK(map.count(6) == 0);
	CHECK_THROWS_AS(map.at(6), std::out_of_range);

	auto next = map.erase(map.find(1));
	CHECK(next->first == 3);
	next = map.erase(map.find(7));
	CHECK(next == map.end());
	CHECK(map.erase(100) == 0);
	CHECK(map.erase(3) == 1);
	CHECK(map.size() == 1);
	CHECK(map.begin()->first == 5);

	map.insert_or_assign(3, 30);
	map.insert_or_assign(7, 70);
	next = map.erase(map.find(3), map.find(7));
	CHECK(next->first == 7);
	CHECK(map.size() == 1);
}

template <typename Map>
concept has_find_value = requires(Map& map) { map.find_value(1); };

TEST_CASE("flat_map::find_value() points to the value of a key", "[flat-map]")
{
	flat_map<std::string, int> map{ { "one", 1 }, { "two", 2 }, { "three", 3 } };
	const auto& read_only = map;
	static_assert(std::same_as<decltype(map.find_value("one")), int*> && std::same_as<decltype(read_only.find_value("one")), const int*>);

	REQUIRE(map.find_value("two") != nullptr);
	*map.find_value("two") = 22;
	CHECK(map.at("two") == 22);
	CHECK(read_only.find_value(std::string_view("two")) == &map.at("two"));
	CHECK(map.find_value("four") == nullptr);
	CHECK(read_only.find_value("") == nullptr);
	CHECK(flat_map<int, int>{}.find_value(1) == nullptr);

	static_assert(has_find_value<flat_map<int, int>> && !has_find_value<flat_map<int, bool>>);
}

TEST_CASE("flat_map iterator interoperates across constness and standard copying", "[flat-map]")
{
	flat_map<int, int> map{ { 1, 10 }, { 2, 20 }, { 3, 30 } };
	static_assert(std::convertible_to<flat_map<int, int>::iterator, flat_map<int, int>::const_iterator>);

	auto position = map.begin();
	auto previous = position++;
	CHECK(previous->first == 1);
	CHECK(position->first == 2);
	CHECK((position--)->first == 2);
	CHECK(position->first == 1);
	CHECK(position[2].second == 30);

	flat_map<int, int>::const_iterator const_position = position;
	CHECK(const_position == position);
	CHECK((map.cend() - position) == 3);

	std::vector<std::pair<int, int>> copied;
	std::copy(map.begin(), map.end(), std::back_inserter(copied));
	CHECK((copied == std::vector<std::pair<int, int>>{ { 1, 10 }, { 2, 20 }, { 3, 30 } }));
}

TEST_CASE("flat containers fall back to comparator equivalence without operator equality", "[flat-map][flat-set]")
{
	flat_map<ordered_only_key, int, ordered_only_less> map;
	CHECK(map.try_emplace(ordered_only_key{ 1 }, 10).second);
	CHECK_FALSE(map.try_emplace(ordered_only_key{ 1 }, 20).second);
	CHECK(map.at(ordered_only_key{ 1 }) == 10);

	flat_set<ordered_only_key, ordered_only_less> set;
	CHECK(set.insert(ordered_only_key{ 1 }).second);
	CHECK_FALSE(set.insert(ordered_only_key{ 1 }).second);
}

TEST_CASE("flat containers preserve stateful reverse comparators", "[flat-map][flat-set]")
{
	flat_map<int, int, directional_less> map(directional_less{ true });
	map.try_emplace(3, 30);
	map.try_emplace(1, 10);
	const std::vector<std::pair<int, int>> incoming{ { 4, 40 }, { 2, 20 }, { 0, 0 } };
	map.insert_sorted(incoming.begin(), incoming.end());
	CHECK(map.key_comp().descending);

	std::vector<int> keys;
	for (const auto entry : map)
		keys.push_back(entry.first);
	CHECK((keys == std::vector<int>{ 4, 3, 2, 1, 0 }));

	auto copied = map;
	auto moved = std::move(copied);
	CHECK(moved.key_comp().descending);
	CHECK(moved.begin()->first == 4);

	flat_set<int, directional_less> set(directional_less{ true });
	set.insert(1);
	set.insert(3);
	set.insert(2);
	CHECK(set.key_comp().descending);
	const std::vector<int> expected_set{ 3, 2, 1 };
	CHECK(std::equal(set.begin(), set.end(), expected_set.begin(), expected_set.end()));
}

TEST_CASE("flat containers match standard ordered containers through mixed operations", "[flat-map][flat-set]")
{
	flat_map<int, int> map;
	std::map<int, int> expected_map;
	flat_set<int> set;
	std::set<int> expected_set;

	const auto check_map = [&] {
		REQUIRE(map.size() == expected_map.size());
		auto actual = map.begin();
		for (const auto& [expected_key, expected_value] : expected_map) {
			REQUIRE(actual != map.end());
			CHECK(actual->first == expected_key);
			CHECK(actual->second == expected_value);
			++actual;
		}
		CHECK(actual == map.end());
	};
	const auto check_set = [&] {
		REQUIRE(set.size() == expected_set.size());
		CHECK(std::equal(set.begin(), set.end(), expected_set.begin(), expected_set.end()));
	};

	for (const auto& [key, value] : std::vector<std::pair<int, int>>{ { 5, 50 }, { 1, 10 }, { 3, 30 }, { 5, 500 } }) {
		map.try_emplace(key, value);
		expected_map.try_emplace(key, value);
		set.insert(key);
		expected_set.insert(key);
		check_map();
		check_set();
	}

	map.insert_or_assign(3, 33);
	expected_map.insert_or_assign(3, 33);
	check_map();

	CHECK(map.erase(1) == expected_map.erase(1));
	CHECK(set.erase(1) == expected_set.erase(1));
	check_map();
	check_set();

	const std::vector<std::pair<int, int>> sorted_map_entries{ { 0, 0 }, { 3, 300 }, { 4, 40 }, { 8, 80 }, { 8, 81 } };
	map.insert_sorted(sorted_map_entries.begin(), sorted_map_entries.end());
	for (const auto& entry : sorted_map_entries)
		expected_map.insert(entry);
	const std::vector<int> sorted_set_entries{ 0, 3, 4, 8, 8 };
	set.insert_sorted(sorted_set_entries.begin(), sorted_set_entries.end());
	expected_set.insert(sorted_set_entries.begin(), sorted_set_entries.end());
	check_map();
	check_set();

	const std::vector<std::pair<int, int>> batch_entries{ { 7, 70 }, { 2, 20 }, { 7, 700 }, { 5, 500 } };
	map.begin_batch();
	set.begin_batch();
	for (const auto& [key, value] : batch_entries) {
		map.append_unsorted(key, value);
		set.append_unsorted(key);
		expected_map.insert({ key, value });
		expected_set.insert(key);
	}
	map.end_batch();
	set.end_batch();
	check_map();
	check_set();

	CHECK(map.erase(100) == expected_map.erase(100));
	CHECK(set.erase(100) == expected_set.erase(100));
	check_map();
	check_set();

	map.erase(map.lower_bound(3), map.upper_bound(7));
	expected_map.erase(expected_map.lower_bound(3), expected_map.upper_bound(7));
	set.erase(set.lower_bound(3), set.upper_bound(7));
	expected_set.erase(expected_set.lower_bound(3), expected_set.upper_bound(7));
	check_map();
	check_set();
}

TEST_CASE("flat containers match standard ordered containers through an initial batch", "[flat-map][flat-set]")
{
	// A batch opened on an empty container is sorted and deduplicated in place, never merged against a prefix
	const std::vector<std::pair<int, int>> entries{
		{ 5, 50 }, { 1, 10 }, { 5, 500 }, { 3, 30 }, { 1, 100 }, { 5, 5000 }, { 2, 20 }
	};

	flat_map<int, int> map;
	std::map<int, int> expected_map;
	flat_set<int> set;
	std::set<int> expected_set;

	map.begin_batch();
	set.begin_batch();
	for (const auto& [key, value] : entries) {
		map.append_unsorted(key, value);
		set.append_unsorted(key);
		expected_map.insert({ key, value });
		expected_set.insert(key);
	}
	map.end_batch();
	set.end_batch();

	REQUIRE(map.size() == expected_map.size());
	CHECK(std::equal(map.begin(), map.end(), expected_map.begin(), expected_map.end()));
	REQUIRE(set.size() == expected_set.size());
	CHECK(std::equal(set.begin(), set.end(), expected_set.begin(), expected_set.end()));
}

TEST_CASE("flat_map survives a mapped value that throws while being inserted", "[flat-map]")
{
	flat_map<int, throwing_value> map;
	map.try_emplace(1, 10);
	map.try_emplace(3, 30);

	SECTION("try_emplace")
	{
		CHECK_THROWS_AS(map.try_emplace(2, throwing_value::poison), throwing_value::construction_failed);
	}

	SECTION("append_sorted_unique")
	{
		CHECK_THROWS_AS(map.append_sorted_unique(9, throwing_value::poison), throwing_value::construction_failed);
	}

	SECTION("append_unsorted")
	{
		map.begin_batch();
		CHECK_THROWS_AS(map.append_unsorted(9, throwing_value::poison), throwing_value::construction_failed);
		// Checked before end_batch, which would run off the shorter value vector
		REQUIRE(map.size() == 2);
		map.end_batch();
	}

	// size() comes from the key vector, so a key left behind by the failed insertion is reported as an entry with no value
	REQUIRE(map.size() == 2);
	CHECK(map.at(1).value == 10);
	CHECK(map.at(3).value == 30);

	CHECK(map.try_emplace(2, 20).second);
	CHECK(map.size() == 3);
	CHECK(map.at(2).value == 20);
}

TEST_CASE("flat_map drops the new key when placing its mapped value throws", "[flat-map]")
{
	struct throwing_move
	{
		explicit throwing_move(int value): value(value) {}
		throwing_move(throwing_move&& other): value(other.value)
		{
			if (value < 0)
				throw std::runtime_error("move failed");
		}
		throwing_move& operator=(throwing_move&&) = default;

		int value;
	};

	flat_map<int, throwing_move> map;
	map.reserve(3);
	map.try_emplace(1, 10);
	map.try_emplace(3, 30);

	CHECK_THROWS_AS(map.append_sorted_unique(5, -1), std::runtime_error);

	CHECK((map.keys() == std::vector<int>{ 1, 3 }));
	REQUIRE(map.values().size() == 2);
	CHECK(map.at(1).value == 10);
	CHECK(map.at(3).value == 30);
}

TEST_CASE("flat_map insertion accepts arguments that refer to its own entries", "[flat-map]")
{
	flat_map<int, int> map{ { 5, 6 }, { 7, 70 } };

	// Spare capacity shifts the entries within their buffers, a full buffer is reallocated and freed
	const bool spare_capacity = GENERATE(true, false);
	CAPTURE(spare_capacity);
	if (spare_capacity)
		map.reserve(10);
	else
		map.shrink_to_fit();

	const int& first_key = map.keys().front();
	const int& first_value = map.values().front();

	SECTION("try_emplace, the value is a key")
	{
		CHECK(map.try_emplace(1, first_key).second);
		CHECK((map.keys() == std::vector<int>{ 1, 5, 7 }));
		CHECK((map.values() == std::vector<int>{ 5, 6, 70 }));
	}

	SECTION("insert_or_assign, the value is a key")
	{
		CHECK(map.insert_or_assign(1, first_key).second);
		CHECK((map.keys() == std::vector<int>{ 1, 5, 7 }));
		CHECK((map.values() == std::vector<int>{ 5, 6, 70 }));
	}

	SECTION("append_sorted_unique, the value is a key")
	{
		CHECK(map.append_sorted_unique(9, first_key));
		CHECK((map.keys() == std::vector<int>{ 5, 7, 9 }));
		CHECK((map.values() == std::vector<int>{ 6, 70, 5 }));
	}

	SECTION("append_unsorted, the value is a key")
	{
		map.begin_batch();
		map.append_unsorted(1, first_key);
		map.end_batch();
		CHECK((map.keys() == std::vector<int>{ 1, 5, 7 }));
		CHECK((map.values() == std::vector<int>{ 5, 6, 70 }));
	}

	SECTION("try_emplace, the value is moved from another entry")
	{
		CHECK(map.try_emplace(1, std::move(map.at(7))).second);
		CHECK((map.keys() == std::vector<int>{ 1, 5, 7 }));
		CHECK(map.at(1) == 70);
		CHECK(map.at(5) == 6);
	}

	SECTION("try_emplace, the key is a mapped value")
	{
		CHECK(map.try_emplace(first_value, 60).second);
		CHECK((map.keys() == std::vector<int>{ 5, 6, 7 }));
		CHECK((map.values() == std::vector<int>{ 6, 60, 70 }));
	}
}

TEST_CASE("flat_map inserts a value moved from another of its entries", "[flat-map]")
{
	struct named_item
	{
		std::string name;
		int number;
	};

	const std::string long_name{ "b, a name long enough to defeat the small string optimization" };
	const auto make_map = [&](bool spare_capacity) {
		flat_map<std::string, named_item> map;
		map.reserve(spare_capacity ? 10 : 3);
		for (const auto& name : { std::string("m"), std::string("p"), std::string("t") })
			map.try_emplace(name, named_item{ name == "p" ? long_name : name, name[0] });
		return map;
	};

	const bool spare_capacity = GENERATE(true, false);
	CAPTURE(spare_capacity);

	// Before, between and after the existing entries
	for (const std::string new_key : { "a", "n", "q", "z" }) {
		CAPTURE(new_key);
		auto map = make_map(spare_capacity);
		CHECK(map.try_emplace(new_key, std::move(map.at("p"))).second);
		CHECK(map.size() == 4);
		CHECK(map.at(new_key).name == long_name);
		CHECK(map.at(new_key).number == 'p');
		CHECK(map.at("m").name == "m");
		CHECK(map.at("t").name == "t");
	}

	// The key is a part of the value being moved, as a string and as a view
	auto map = make_map(spare_capacity);
	CHECK(map.try_emplace(map.at("p").name, std::move(map.at("p"))).second);
	CHECK(map.at(long_name).name == long_name);

	map = make_map(spare_capacity);
	CHECK(map.try_emplace(std::string_view(map.at("p").name), std::move(map.at("p"))).second);
	CHECK(map.at(long_name).name == long_name);

	// The key is moved out of the value first
	map = make_map(spare_capacity);
	CHECK(map.try_emplace(std::move(map.at("p").name), std::move(map.at("p"))).second);
	REQUIRE(map.contains(long_name));
	CHECK(map.at(long_name).number == 'p');
}

TEST_CASE("flat_map moves a moved-in key and value once", "[flat-map]")
{
	flat_map<counted_move, counted_move> map;
	map.reserve(10);
	const auto moves = [](auto&& operation) {
		counted_move::moves = 0;
		operation();
		return counted_move::moves;
	};

	// Appended with room to spare, so no other entry moves
	CHECK(moves([&] { CHECK(map.try_emplace(counted_move(1), counted_move(10)).second); }) == 2);
	CHECK(moves([&] { CHECK(map.insert_or_assign(counted_move(2), counted_move(20)).second); }) == 2);
	CHECK(moves([&] { CHECK(map.append_sorted_unique(counted_move(3), counted_move(30))); }) == 2);
	map.begin_batch();
	CHECK(moves([&] { map.append_unsorted(counted_move(4), counted_move(40)); }) == 2);
	map.end_batch();
	CHECK(map.size() == 4);

	flat_map<counted_move, int> default_values;
	default_values.reserve(10);
	CHECK(moves([&] { CHECK(default_values[counted_move(1)] == 0); }) == 1);
	CHECK(moves([&] { CHECK(default_values.try_emplace(counted_move(2), 20).second); }) == 1);
}

TEST_CASE("flat_map insertion reads the key before moving from a value that contains it", "[flat-map]")
{
	struct named_item
	{
		std::string name;
		int number;
	};

	const std::string name{ "a name long enough to defeat the small string optimization" };
	named_item item{ name, 10 };

	flat_map<std::string, named_item> map;
	CHECK(map.try_emplace(item.name, std::move(item)).second);
	REQUIRE(map.contains(name));
	CHECK(map.at(name).name == name);
	CHECK(map.at(name).number == 10);
}

TEST_CASE("aborting a batch restores the state from before begin_batch", "[flat-map][flat-set]")
{
	flat_map<int, int> map{ { 1, 10 }, { 3, 30 } };
	flat_set<int> set{ 1, 3 };

	SECTION("appended entries are discarded")
	{
		map.begin_batch();
		map.append_unsorted(2, 20);
		map.append_unsorted(1, 100);
		map.abort_batch();

		set.begin_batch();
		set.append_unsorted(2);
		set.append_unsorted(1);
		set.abort_batch();
	}

	SECTION("an empty batch leaves everything in place")
	{
		map.begin_batch();
		map.abort_batch();

		set.begin_batch();
		set.abort_batch();
	}

	CHECK_FALSE(map.batch_open());
	CHECK_FALSE(set.batch_open());

	const std::vector<std::pair<int, int>> expected_map{ { 1, 10 }, { 3, 30 } };
	CHECK(std::equal(map.begin(), map.end(), expected_map.begin(), expected_map.end()));
	const std::vector<int> expected_set{ 1, 3 };
	CHECK(std::equal(set.begin(), set.end(), expected_set.begin(), expected_set.end()));

	// Ordered operations are valid again, and the containers take further entries normally
	CHECK(map.find(3) != map.end());
	CHECK(map.try_emplace(2, 20).second);
	CHECK(map.size() == 3);
	CHECK(set.insert(2).second);
	CHECK(set.size() == 3);
}

TEST_CASE("aborting a batch opened on an empty container leaves it empty", "[flat-map][flat-set]")
{
	flat_map<int, int> map;
	map.begin_batch();
	map.append_unsorted(1, 10);
	map.abort_batch();

	flat_set<int> set;
	set.begin_batch();
	set.append_unsorted(1);
	set.abort_batch();

	CHECK(map.empty());
	CHECK(set.empty());
	CHECK(map.begin() == map.end());
	CHECK(set.begin() == set.end());
}

TEST_CASE("abort_batch recovers a flat_map from a throwing append", "[flat-map]")
{
	flat_map<int, throwing_value> map;
	map.try_emplace(1, 10);
	map.try_emplace(3, 30);

	map.begin_batch();
	map.append_unsorted(2, 20);
	CHECK_THROWS_AS(map.append_unsorted(9, throwing_value::poison), throwing_value::construction_failed);
	map.abort_batch();

	REQUIRE(map.size() == 2);
	CHECK(map.at(1).value == 10);
	CHECK(map.at(3).value == 30);
	// Appended before the throw, and discarded with the rest of the batch
	CHECK(map.find(2) == map.end());
}

TEST_CASE("flat_map exposes keys and mapped values as parallel vectors", "[flat-map]")
{
	flat_map<int, std::string> map{ { 3, "three" }, { 1, "one" }, { 2, "two" } };

	CHECK((map.keys() == std::vector<int>{ 1, 2, 3 }));
	CHECK((map.values() == std::vector<std::string>{ "one", "two", "three" }));

	SECTION("a cleared map yields empty views")
	{
		map.clear();
		CHECK(map.keys().empty());
		CHECK(map.values().empty());
	}

	SECTION("insertion in the middle keeps the two aligned")
	{
		map.try_emplace(0, "zero");
		map.insert_or_assign(2, "TWO");
		CHECK((map.keys() == std::vector<int>{ 0, 1, 2, 3 }));
		CHECK((map.values() == std::vector<std::string>{ "zero", "one", "TWO", "three" }));
	}

	SECTION("erasure keeps the two aligned")
	{
		map.erase(1);
		CHECK((map.keys() == std::vector<int>{ 2, 3 }));
		CHECK((map.values() == std::vector<std::string>{ "two", "three" }));
	}

	SECTION("a merged batch shows up sorted and deduplicated")
	{
		map.begin_batch();
		map.append_unsorted(5, "five");
		map.append_unsorted(0, "zero");
		map.append_unsorted(2, "loses to the existing entry");
		map.end_batch();
		CHECK((map.keys() == std::vector<int>{ 0, 1, 2, 3, 5 }));
		CHECK((map.values() == std::vector<std::string>{ "zero", "one", "two", "three", "five" }));
	}

	SECTION("a value assigned through the map is visible in the view")
	{
		map.at(2) = "changed";
		CHECK(map.values()[1] == "changed");
	}

	SECTION("the views index in lockstep with iteration")
	{
		REQUIRE(map.keys().size() == map.size());
		REQUIRE(map.values().size() == map.size());

		auto index = flat_map<int, std::string>::size_type{ 0 };
		for (const auto entry : map) {
			CHECK(entry.first == map.keys()[index]);
			CHECK(entry.second == map.values()[index]);
			++index;
		}
	}

	SECTION("the key view is sorted by the map's comparator")
	{
		CHECK(std::is_sorted(map.keys().begin(), map.keys().end(), map.key_comp()));
	}
}

TEST_CASE("flat_map key and value views are read-only", "[flat-map]")
{
	flat_map<int, std::string> map{ { 1, "one" } };
	static_assert(std::is_same_v<decltype(map.keys()), const std::vector<int>&>);
	static_assert(std::is_same_v<decltype(map.values()), const std::vector<std::string>&>);

	// vector<bool> is not contiguous: the views must stay vector references, not spans
	flat_map<int, bool> flags{ { 2, true }, { 1, false } };
	CHECK((flags.keys() == std::vector<int>{ 1, 2 }));
	CHECK((flags.values() == std::vector<bool>{ false, true }));
}

TEST_CASE("flat_map iterates in reverse", "[flat-map]")
{
	flat_map<int, std::string> map{ { 3, "three" }, { 1, "one" }, { 2, "two" } };

	static_assert(std::random_access_iterator<decltype(map.rbegin())>);
	static_assert(std::random_access_iterator<decltype(map.crbegin())>);

	SECTION("entries come out in descending key order")
	{
		const std::vector<std::pair<int, std::string>> expected{ { 3, "three" }, { 2, "two" }, { 1, "one" } };
		CHECK(std::equal(map.rbegin(), map.rend(), expected.begin(), expected.end()));
	}

	SECTION("the proxy survives the arrow operator")
	{
		CHECK(map.rbegin()->first == 3);
		CHECK(map.rbegin()->second == "three");
		CHECK(map.rbegin().base() == map.end());
	}

	SECTION("a mapped value is writable through a reverse iterator")
	{
		map.rbegin()->second = "changed";
		CHECK(map.at(3) == "changed");
	}

	SECTION("the reverse range spans the whole map")
	{
		CHECK((map.rend() - map.rbegin()) == 3);
		CHECK(map.rbegin()[2].first == 1);
	}

	SECTION("const and non-const reverse iterators interoperate")
	{
		const auto& const_map = map;
		CHECK(map.crbegin() == const_map.rbegin());
		CHECK(map.crend() == const_map.rend());

		const flat_map<int, std::string>::const_reverse_iterator converted = map.rbegin();
		CHECK(converted == map.crbegin());
	}

	SECTION("an empty map has an empty reverse range")
	{
		map.clear();
		CHECK(map.rbegin() == map.rend());
		CHECK(map.crbegin() == map.crend());
	}
}

TEST_CASE("flat_map exposes the first and last entries", "[flat-map]")
{
	flat_map<int, std::string> map{ { 3, "three" }, { 1, "one" }, { 2, "two" } };

	CHECK(map.front().first == 1);
	CHECK(map.front().second == "one");
	CHECK(map.back().first == 3);
	CHECK(map.back().second == "three");

	SECTION("they follow insertion at either end")
	{
		map.try_emplace(0, "zero");
		map.try_emplace(9, "nine");
		CHECK(map.front().first == 0);
		CHECK(map.back().first == 9);
	}

	SECTION("a mapped value is writable through either")
	{
		map.front().second = "first";
		map.back().second = "last";
		CHECK(map.at(1) == "first");
		CHECK(map.at(3) == "last");
	}

	SECTION("a const map hands out const mapped references")
	{
		const auto& const_map = map;
		static_assert(std::is_same_v<decltype(const_map.front().second), const std::string&>);
		CHECK(const_map.front().second == "one");
		CHECK(const_map.back().second == "three");
	}

	SECTION("a single entry is both the first and the last")
	{
		const flat_map<int, std::string> single{ { 7, "seven" } };
		CHECK(single.front().first == 7);
		CHECK(single.back().first == 7);
	}
}

TEST_CASE("flat_map inserts an unsorted range", "[flat-map]")
{
	flat_map<int, std::string> map{ { 2, "existing" }, { 5, "five" } };

	SECTION("the range is sorted and merged, existing entries winning")
	{
		const std::vector<std::pair<int, std::string>> incoming{
			{ 4, "four" }, { 1, "one" }, { 2, "replacement" }, { 4, "second four" }, { 3, "three" }
		};
		map.insert(incoming.begin(), incoming.end());

		CHECK((map.keys() == std::vector<int>{ 1, 2, 3, 4, 5 }));
		CHECK((map.values() == std::vector<std::string>{ "one", "existing", "three", "four", "five" }));
	}

	SECTION("an empty range changes nothing")
	{
		const std::vector<std::pair<int, std::string>> empty;
		map.insert(empty.begin(), empty.end());
		CHECK((map.keys() == std::vector<int>{ 2, 5 }));
	}

	SECTION("a moved-from range hands its values over")
	{
		std::vector<std::pair<int, std::string>> incoming{ { 3, "three" }, { 1, "one" } };
		map.insert(std::make_move_iterator(incoming.begin()), std::make_move_iterator(incoming.end()));

		CHECK((map.keys() == std::vector<int>{ 1, 2, 3, 5 }));
		CHECK(map.at(3) == "three");
	}

	SECTION("the single-element overload still resolves")
	{
		CHECK(map.insert(std::pair<int, std::string>{ 7, "seven" }).second);
		CHECK((map.keys() == std::vector<int>{ 2, 5, 7 }));
	}
}

TEST_CASE("flat_map::insert restores the map when an element throws", "[flat-map]")
{
	flat_map<int, throwing_value> map;
	map.try_emplace(1, 10);
	map.try_emplace(3, 30);

	const std::vector<std::pair<int, int>> incoming{ { 2, 20 }, { 4, throwing_value::poison } };
	CHECK_THROWS_AS(map.insert(incoming.begin(), incoming.end()), throwing_value::construction_failed);

	CHECK_FALSE(map.batch_open());
	REQUIRE(map.size() == 2);
	CHECK(map.at(1).value == 10);
	CHECK(map.at(3).value == 30);
	// Appended before the throw, and discarded with the rest of the batch
	CHECK(map.find(2) == map.end());
}

TEST_CASE("flat_map subscript operator inserts on a miss and preserves the value on a hit", "[flat-map]")
{
	flat_map<int, int> map;

	CHECK(map[1] == 0); // value-initialized on insertion
	CHECK(map.size() == 1);

	map[1] = 10;
	CHECK(map[1] == 10); // a second subscript returns the stored value instead of resetting it
	CHECK(map.size() == 1);

	map[5] = 50;
	map[3] = 30;
	CHECK((map.keys() == std::vector<int>{ 1, 3, 5 }));
	CHECK((map.values() == std::vector<int>{ 10, 30, 50 }));

	flat_map<std::string, int> keyed;
	std::string key{ "a key long enough to defeat the small string optimization" };
	keyed[std::move(key)] = 7;
	CHECK(keyed.at("a key long enough to defeat the small string optimization") == 7);
	CHECK(key.empty());
}

TEST_CASE("flat_map iterators refuse reordering algorithms", "[flat-map]")
{
	using iterator = flat_map<int, int>::iterator;

	// Keys stay immutable, so nothing can be assigned through the proxy
	static_assert(!std::indirectly_writable<iterator, std::pair<int, int>>);
	static_assert(!std::permutable<iterator>);
	static_assert(!std::sortable<iterator>);

	static_assert(std::random_access_iterator<iterator>);
	static_assert(std::indirectly_readable<iterator>);
}

namespace {

template <typename Map>
concept random_access_map = std::ranges::random_access_range<Map> && std::ranges::random_access_range<const Map>
	&& std::ranges::common_range<Map> && !std::permutable<typename Map::iterator>;

// Yields a pair of references, as an iterator over two parallel arrays does
struct moving_iterator
{
	using iterator_category = std::input_iterator_tag;
	using value_type = std::pair<int, std::unique_ptr<int>>;
	using difference_type = std::ptrdiff_t;
	using pointer = void;
	using reference = std::pair<const int&, std::unique_ptr<int>&&>;

	const int* key;
	std::unique_ptr<int>* value;

	reference operator*() const { return { *key, std::move(*value) }; }
	moving_iterator& operator++() { ++key; ++value; return *this; }
	moving_iterator operator++(int) { const auto old = *this; ++*this; return old; }
	bool operator==(const moving_iterator& other) const { return key == other.key; }
};

struct bit_field_entry
{
	int first : 8;
	int second : 8;
};

} // namespace

TEST_CASE("flat_map with move-only keys or values works with the standard range algorithms", "[flat-map]")
{
	using pointer = std::unique_ptr<int>;
	static_assert(random_access_map<flat_map<int, int>>);
	static_assert(random_access_map<flat_map<int, bool>>);
	static_assert(random_access_map<flat_map<int, pointer>>);
	static_assert(random_access_map<flat_map<pointer, int>>);
	static_assert(random_access_map<flat_map<pointer, pointer>>);
	static_assert(random_access_map<flat_map<pointer, bool>>);

	// Entries that can be copied are still copied into a pair
	static_assert(std::same_as<std::iter_common_reference_t<flat_map<int, int>::iterator>, std::pair<int, int>>);

	flat_map<int, pointer> map;
	for (int key = 1; key <= 3; ++key)
		map.try_emplace(key, std::make_unique<int>(key * 10));
	const auto& const_map = map;
	const auto key_of = [](const auto& entry) { return entry.first; };

	SECTION("reading")
	{
		CHECK(std::ranges::find_if(map, [](const auto& entry) { return *entry.second == 20; }) == map.begin() + 1);
		CHECK(std::ranges::find(const_map, 3, key_of) == const_map.begin() + 2);
		CHECK(std::ranges::lower_bound(map, 2, {}, key_of) == map.begin() + 1);
		CHECK(std::ranges::count_if(const_map, [](auto&& entry) { return *entry.second > 10; }) == 2);
		CHECK(std::ranges::is_sorted(map, {}, key_of));
		CHECK(std::ranges::equal(map, const_map));

		int last_of_filtered = 0;
		for (const auto& entry : map | std::views::filter([](const auto& e) { return e.first != 2; }))
			last_of_filtered = *entry.second;
		CHECK(last_of_filtered == 30);
	}

	SECTION("writing to the values")
	{
		std::ranges::for_each(map, [](auto&& entry) { if (entry.first == 2) entry.second = nullptr; });
		CHECK(map.at(2) == nullptr);
		CHECK(*map.at(3) == 30);

		flat_map<pointer, bool> flags;
		flags.try_emplace(std::make_unique<int>(1), false);
		std::ranges::for_each(flags, [](auto&& entry) {
			// The GCC 14.2 of Ubuntu 24.04 also compiles the call for a const entry: in C++20, its bool can't be assigned to
			if constexpr (requires { entry.second = true; })
				entry.second = true;
		});
		CHECK(flags.begin()->second == true);
	}

	SECTION("the common reference refers to the items of an entry or a pair")
	{
		using common = std::iter_common_reference_t<flat_map<int, pointer>::iterator>;
		const common from_entry = *map.begin();
		CHECK(&from_entry.second == &map.values().front());

		std::pair<int, pointer> pair{ 5, nullptr };
		const common from_pair = pair;
		CHECK(&from_pair.first == &pair.first);
		CHECK(&from_pair.second == &pair.second);

		const std::pair<const int, pointer> map_entry{ 5, nullptr };
		const std::common_reference_t<flat_map<int, pointer>::reference, const std::pair<const int, pointer>&> from_map_entry = map_entry;
		CHECK(&from_map_entry.second == &map_entry.second);
	}

	SECTION("inserting from an iterator that returns a pair of references")
	{
		const int keys[]{ 5, 4 };
		pointer values[]{ std::make_unique<int>(50), std::make_unique<int>(40) };
		map.insert(moving_iterator{ keys, values }, moving_iterator{ keys + 2, values + 2 });
		CHECK((map.keys() == std::vector<int>{ 1, 2, 3, 4, 5 }));
		CHECK(*map.at(4) == 40);

		const int sorted_keys[]{ 6, 7 };
		pointer more_values[]{ std::make_unique<int>(60), std::make_unique<int>(70) };
		map.insert_sorted(moving_iterator{ sorted_keys, more_values }, moving_iterator{ sorted_keys + 2, more_values + 2 });
		CHECK(map.size() == 7);
		CHECK(*map.at(7) == 70);
	}
}

TEST_CASE("flat_map inserts a range of entries that consist of bit-fields", "[flat-map]")
{
	std::vector<bit_field_entry> entries{ { 1, 10 }, { 2, 20 } };
	flat_map<int, int> map(std::make_move_iterator(entries.begin()), std::make_move_iterator(entries.end()));
	map.insert_sorted(std::make_move_iterator(entries.begin()), std::make_move_iterator(entries.end()));
	CHECK((map.keys() == std::vector<int>{ 1, 2 }));
	CHECK((map.values() == std::vector<int>{ 10, 20 }));
}

TEST_CASE("flat_set appends strictly ordered unique values without consuming rejected values", "[flat-set]")
{
	flat_set<move_only_value> set;
	set.reserve(3);
	CHECK(set.append_sorted_unique(move_only_value(10)));
	CHECK(set.append_sorted_unique(move_only_value(30)));

	move_only_value duplicate(30);
	CHECK_FALSE(set.append_sorted_unique(std::move(duplicate)));
	CHECK(duplicate.value == 30);

	move_only_value outOfOrder(20);
	CHECK_FALSE(set.append_sorted_unique(std::move(outOfOrder)));
	CHECK(outOfOrder.value == 20);

	REQUIRE(set.size() == 2);
	CHECK(set.begin()->value == 10);
	CHECK((set.begin() + 1)->value == 30);
}

TEST_CASE("flat_set batch insertion keeps the first of several equivalent values", "[flat-set]")
{
	// Past the insertion-sort threshold: with fewer entries an unstable sort would preserve order by accident
	constexpr int batchSize = 40;

	SECTION("sorted in place, with no existing entries")
	{
		flat_set<tagged_value, tagged_less> set;

		set.begin_batch();
		for (int tag = 0; tag < batchSize; ++tag)
			set.append_unsorted(tagged_value{ tag % 2, tag });
		set.end_batch();

		REQUIRE(set.size() == 2);
		CHECK(set.begin()->tag == 0);
		CHECK((set.begin() + 1)->tag == 1);
	}

	SECTION("merged into existing entries")
	{
		flat_set<tagged_value, tagged_less> set;
		set.insert(tagged_value{ 9, -1 });

		set.begin_batch();
		for (int tag = 0; tag < batchSize; ++tag)
			set.append_unsorted(tagged_value{ tag % 2, tag });
		set.end_batch();

		REQUIRE(set.size() == 3);
		CHECK(set.begin()->tag == 0);
		CHECK((set.begin() + 1)->tag == 1);
		CHECK((set.begin() + 2)->tag == -1);
	}
}

TEST_CASE("flat_set supports ordinary / sorted bulk / batch insertion", "[flat-set]")
{
	flat_set<int> set{ 5, 2, 2 };
	CHECK(set.insert(3).second);
	CHECK_FALSE(set.insert(3).second);

	const std::vector<int> sorted{ 1, 2, 4, 4, 6 };
	set.insert_sorted(sorted.begin(), sorted.end());

	set.begin_batch();
	set.append_unsorted(8);
	set.append_unsorted(0);
	set.append_unsorted(7);
	set.append_unsorted(8);
	set.end_batch();

	const std::vector<int> expected{ 0, 1, 2, 3, 4, 5, 6, 7, 8 };
	CHECK(std::equal(set.begin(), set.end(), expected.begin(), expected.end()));
}

TEST_CASE("flat_set exposes its keys as a vector", "[flat-set]")
{
	flat_set<int> set{ 3, 1, 2 };
	static_assert(std::is_same_v<decltype(set.keys()), const std::vector<int>&>);

	CHECK((set.keys() == std::vector<int>{ 1, 2, 3 }));

	SECTION("a cleared set yields an empty view")
	{
		set.clear();
		CHECK(set.keys().empty());
	}

	SECTION("insertion and erasure are reflected in order")
	{
		set.insert(0);
		set.erase(2);
		CHECK((set.keys() == std::vector<int>{ 0, 1, 3 }));
	}

	SECTION("a merged batch shows up sorted and deduplicated")
	{
		set.begin_batch();
		set.append_unsorted(5);
		set.append_unsorted(0);
		set.append_unsorted(5);
		set.end_batch();
		CHECK((set.keys() == std::vector<int>{ 0, 1, 2, 3, 5 }));
	}
}

TEST_CASE("flat_set iterates in reverse", "[flat-set]")
{
	flat_set<int> set{ 3, 1, 2 };

	const std::vector<int> descending{ 3, 2, 1 };
	CHECK(std::equal(set.rbegin(), set.rend(), descending.begin(), descending.end()));
	CHECK(std::equal(set.crbegin(), set.crend(), descending.begin(), descending.end()));

	CHECK(*set.rbegin() == 3);
	CHECK((set.rend() - set.rbegin()) == 3);
	CHECK(set.rbegin().base() == set.end());

	set.clear();
	CHECK(set.rbegin() == set.rend());
}

TEST_CASE("flat_set exposes the first and last keys", "[flat-set]")
{
	flat_set<int> set{ 3, 1, 2 };
	static_assert(std::is_same_v<decltype(set.front()), const int&>);

	CHECK(set.front() == 1);
	CHECK(set.back() == 3);

	set.insert(0);
	set.insert(9);
	CHECK(set.front() == 0);
	CHECK(set.back() == 9);

	const flat_set<int> single{ 7 };
	CHECK(single.front() == 7);
	CHECK(single.back() == 7);
}

TEST_CASE("flat_set inserts an unsorted range", "[flat-set]")
{
	flat_set<int> set{ 2, 5 };

	SECTION("the range is sorted, deduplicated and merged")
	{
		const std::vector<int> incoming{ 4, 1, 2, 4, 3 };
		set.insert(incoming.begin(), incoming.end());
		CHECK((set.keys() == std::vector<int>{ 1, 2, 3, 4, 5 }));
	}

	SECTION("an empty range changes nothing")
	{
		const std::vector<int> empty;
		set.insert(empty.begin(), empty.end());
		CHECK((set.keys() == std::vector<int>{ 2, 5 }));
	}

	SECTION("an input iterator range needs no distance")
	{
		std::istringstream numbers{ "4 1 3" };
		set.insert(std::istream_iterator<int>(numbers), std::istream_iterator<int>());
		CHECK((set.keys() == std::vector<int>{ 1, 2, 3, 4, 5 }));
	}

	SECTION("the single-element overload still resolves")
	{
		CHECK(set.insert(7).second);
		CHECK((set.keys() == std::vector<int>{ 2, 5, 7 }));
	}
}

TEST_CASE("flat containers answer every lookup on an empty container", "[flat-map][flat-set]")
{
	flat_map<int, int> map;
	CHECK(map.empty());
	CHECK(map.size() == 0);
	CHECK(map.begin() == map.end());
	CHECK(map.cbegin() == map.cend());
	CHECK(map.rbegin() == map.rend());
	CHECK(map.find(1) == map.end());
	CHECK_FALSE(map.contains(1));
	CHECK(map.count(1) == 0);
	CHECK(map.lower_bound(1) == map.end());
	CHECK(map.upper_bound(1) == map.end());
	CHECK(map.erase(1) == 0);
	CHECK_THROWS_AS(map.at(1), std::out_of_range);
	CHECK(map.keys().empty());
	CHECK(map.values().empty());

	flat_set<int> set;
	CHECK(set.empty());
	CHECK(set.size() == 0);
	CHECK(set.begin() == set.end());
	CHECK(set.cbegin() == set.cend());
	CHECK(set.rbegin() == set.rend());
	CHECK(set.find(1) == set.end());
	CHECK_FALSE(set.contains(1));
	CHECK(set.count(1) == 0);
	CHECK(set.lower_bound(1) == set.end());
	CHECK(set.upper_bound(1) == set.end());
	CHECK(set.erase(1) == 0);
	CHECK(set.keys().empty());
}

TEST_CASE("clear() ends an open batch", "[flat-map][flat-set]")
{
	flat_map<int, int> map{ { 1, 10 } };
	map.begin_batch();
	map.append_unsorted(2, 20);
	REQUIRE(map.batch_open());

	map.clear();
	CHECK_FALSE(map.batch_open());
	CHECK(map.empty());
	// No batch is left open, so the ordered operations are available again
	map.try_emplace(3, 30);
	CHECK(map.at(3) == 30);

	flat_set<int> set{ 1 };
	set.begin_batch();
	set.append_unsorted(2);
	REQUIRE(set.batch_open());

	set.clear();
	CHECK_FALSE(set.batch_open());
	CHECK(set.empty());
	CHECK(set.insert(3).second);
	CHECK(*set.begin() == 3);
}

TEST_CASE("flat containers erase degenerate ranges", "[flat-map][flat-set]")
{
	flat_map<int, int> map{ { 1, 10 }, { 2, 20 }, { 3, 30 } };

	auto position = map.erase(map.begin(), map.begin());
	CHECK(position == map.begin());
	CHECK(map.size() == 3);

	position = map.erase(map.end(), map.end());
	CHECK(position == map.end());
	CHECK(map.size() == 3);

	position = map.erase(map.begin(), map.end());
	CHECK(position == map.end());
	CHECK(map.empty());

	flat_set<int> set{ 1, 2, 3 };
	// Compared through a variable: Catch2 decomposes a CHECK into a call, and its arguments may evaluate before the erase
	auto set_position = set.erase(set.begin(), set.begin());
	CHECK(set_position == set.begin());
	CHECK(set.size() == 3);

	set_position = set.erase(set.begin(), set.end());
	CHECK(set_position == set.end());
	CHECK(set.empty());
}

TEST_CASE("flat containers handle degenerate batches", "[flat-map][flat-set]")
{
	SECTION("every appended key already exists")
	{
		flat_map<int, std::string> map{ { 1, "one" }, { 2, "two" } };
		map.begin_batch();
		map.append_unsorted(2, "loses");
		map.append_unsorted(1, "also loses");
		map.end_batch();

		CHECK((map.keys() == std::vector<int>{ 1, 2 }));
		CHECK((map.values() == std::vector<std::string>{ "one", "two" }));
	}

	SECTION("every appended key is the same one")
	{
		flat_set<int> set;
		set.begin_batch();
		// Past the insertion-sort threshold, so the sort really has to be stable
		for (int index = 0; index < 40; ++index)
			set.append_unsorted(7);
		set.end_batch();

		CHECK((set.keys() == std::vector<int>{ 7 }));
	}

	SECTION("the batch sorts entirely below the existing prefix")
	{
		flat_map<int, int> map{ { 10, 100 }, { 20, 200 } };
		map.begin_batch();
		map.append_unsorted(2, 20);
		map.append_unsorted(1, 10);
		map.end_batch();

		CHECK((map.keys() == std::vector<int>{ 1, 2, 10, 20 }));
		CHECK((map.values() == std::vector<int>{ 10, 20, 100, 200 }));
	}

	SECTION("a batch opened on a non-empty container and closed without appending")
	{
		flat_map<int, int> map{ { 1, 10 }, { 2, 20 } };
		map.begin_batch();
		map.end_batch();
		CHECK((map.keys() == std::vector<int>{ 1, 2 }));
		CHECK((map.values() == std::vector<int>{ 10, 20 }));

		flat_set<int> set{ 1, 2 };
		set.begin_batch();
		set.end_batch();
		CHECK((set.keys() == std::vector<int>{ 1, 2 }));
	}

	SECTION("two batches in sequence")
	{
		flat_set<int> set{ 5 };
		set.begin_batch();
		set.append_unsorted(3);
		set.end_batch();

		set.begin_batch();
		set.append_unsorted(4);
		set.append_unsorted(3);
		set.end_batch();

		CHECK((set.keys() == std::vector<int>{ 3, 4, 5 }));
	}
}

TEST_CASE("flat containers insert an initializer list", "[flat-map][flat-set]")
{
	flat_map<int, std::string> map{ { 2, "existing" } };
	map.insert({ { 4, "four" }, { 1, "one" }, { 2, "replacement" }, { 4, "second four" } });
	CHECK((map.keys() == std::vector<int>{ 1, 2, 4 }));
	CHECK((map.values() == std::vector<std::string>{ "one", "existing", "four" }));

	flat_set<int> set{ 2 };
	set.insert({ 4, 1, 2, 4 });
	CHECK((set.keys() == std::vector<int>{ 1, 2, 4 }));

	// A lone element still selects the element overload over the list one
	CHECK(map.insert(std::pair<int, std::string>{ 9, "nine" }).second);
	CHECK(set.insert(9).second);
}

TEST_CASE("flat containers copy and move", "[flat-map][flat-set]")
{
	const flat_map<int, std::string> original{ { 2, "two" }, { 1, "one" } };

	flat_map<int, std::string> copied = original;
	CHECK(copied == original);
	CHECK_FALSE(copied.batch_open());

	const flat_map<int, std::string> moved = std::move(copied);
	CHECK(moved == original);

	flat_map<int, std::string> assigned;
	assigned = original;
	assigned.try_emplace(3, "three");
	CHECK(assigned.size() == 3);
	CHECK(original.size() == 2);

	const flat_set<int> original_set{ 2, 1 };
	flat_set<int> copied_set = original_set;
	CHECK(copied_set == original_set);

	const flat_set<int> moved_set = std::move(copied_set);
	CHECK(moved_set == original_set);
}

TEST_CASE("flat containers shrink to fit and report their comparators", "[flat-map][flat-set]")
{
	flat_map<int, int> map;
	map.reserve(100);
	map.try_emplace(1, 10);
	map.try_emplace(2, 20);
	map.shrink_to_fit();
	CHECK((map.keys() == std::vector<int>{ 1, 2 }));
	CHECK((map.values() == std::vector<int>{ 10, 20 }));
	CHECK(map.key_comp()(1, 2));

	flat_set<int> set;
	set.reserve(100);
	set.insert(1);
	set.shrink_to_fit();
	CHECK((set.keys() == std::vector<int>{ 1 }));
	CHECK(set.key_comp()(1, 2));
	CHECK(set.value_comp()(1, 2));
}

TEST_CASE("flat_set supports heterogeneous lookup", "[flat-set]")
{
	flat_set<std::string> set{ "one", "three", "two" };

	CHECK(*set.find(std::string_view("two")) == "two");
	CHECK(set.find(std::string_view("four")) == set.end());
	CHECK(set.contains(std::string_view("one")));
	CHECK_FALSE(set.contains(std::string_view("four")));
	CHECK(set.count(std::string_view("three")) == 1);
	CHECK(set.count(std::string_view("four")) == 0);
	CHECK(*set.lower_bound(std::string_view("t")) == "three");
	CHECK(*set.upper_bound(std::string_view("three")) == "two");
	CHECK(set.erase(std::string_view("one")) == 1);
	CHECK(set.size() == 2);
}

TEST_CASE("flat_set::insert restores the set when an element throws", "[flat-set]")
{
	flat_set<throwing_value, throwing_less> set;
	set.insert(throwing_value(1));
	set.insert(throwing_value(3));

	const std::vector<int> incoming{ 2, throwing_value::poison };
	CHECK_THROWS_AS(set.insert(incoming.begin(), incoming.end()), throwing_value::construction_failed);

	CHECK_FALSE(set.batch_open());
	REQUIRE(set.size() == 2);
	CHECK(set.begin()->value == 1);
	CHECK((set.begin() + 1)->value == 3);
}

TEST_CASE("end_batch leaves the batch open when it throws", "[flat-map][flat-set]")
{
	SECTION("flat_map")
	{
		flat_map<int, int, armable_less> map;
		map.try_emplace(1, 10);
		map.try_emplace(3, 30);

		map.begin_batch();
		map.append_unsorted(2, 20);
		map.append_unsorted(4, 40);

		armable_less::comparisons_until_throw = 0;
		CHECK_THROWS_AS(map.end_batch(), comparison_failed);
		armable_less::comparisons_until_throw = -1;

		REQUIRE(map.batch_open());
		map.abort_batch();

		CHECK_FALSE(map.batch_open());
		CHECK((map.keys() == std::vector<int>{ 1, 3 }));
		CHECK((map.values() == std::vector<int>{ 10, 30 }));
	}

	SECTION("flat_set")
	{
		flat_set<int, armable_less> set;
		set.insert(1);
		set.insert(3);

		set.begin_batch();
		set.append_unsorted(2);
		set.append_unsorted(4);

		armable_less::comparisons_until_throw = 0;
		CHECK_THROWS_AS(set.end_batch(), comparison_failed);
		armable_less::comparisons_until_throw = -1;

		REQUIRE(set.batch_open());
		set.abort_batch();

		CHECK_FALSE(set.batch_open());
		CHECK((set.keys() == std::vector<int>{ 1, 3 }));
	}
}

TEST_CASE("flat containers return an equal range spanning at most one entry", "[flat-map][flat-set]")
{
	flat_map<int, int> map{ { 1, 10 }, { 3, 30 }, { 5, 50 } };

	auto [first, last] = map.equal_range(3);
	CHECK((last - first) == 1);
	CHECK(first->first == 3);
	CHECK(first->second == 30);
	CHECK(last == map.find(5));

	// A miss returns an empty range positioned where the key would go
	std::tie(first, last) = map.equal_range(4);
	CHECK(first == last);
	CHECK(first == map.lower_bound(4));
	std::tie(first, last) = map.equal_range(0);
	CHECK(first == last);
	CHECK(first == map.begin());
	std::tie(first, last) = map.equal_range(9);
	CHECK(first == last);
	CHECK(first == map.end());

	const auto& const_map = map;
	const auto [const_first, const_last] = const_map.equal_range(5);
	CHECK((const_last - const_first) == 1);
	CHECK(const_first->second == 50);
	CHECK(const_last == const_map.end());

	const flat_map<int, int> empty_map;
	CHECK(empty_map.equal_range(1).first == empty_map.end());

	flat_set<std::string> set{ "one", "three", "two" };
	const auto [set_first, set_last] = set.equal_range(std::string_view("three"));
	CHECK((set_last - set_first) == 1);
	CHECK(*set_first == "three");
	CHECK(set.equal_range(std::string_view("four")).first == set.lower_bound(std::string_view("four")));
}

TEST_CASE("flat containers swap", "[flat-map][flat-set]")
{
	flat_map<int, int, directional_less> ascending{ { 1, 10 }, { 2, 20 } };
	flat_map<int, int, directional_less> descending({ { 1, 10 }, { 2, 20 } }, directional_less{ true });
	REQUIRE((ascending.keys() == std::vector<int>{ 1, 2 }));
	REQUIRE((descending.keys() == std::vector<int>{ 2, 1 }));

	SECTION("the member form exchanges contents and comparators")
	{
		ascending.swap(descending);
		CHECK((ascending.keys() == std::vector<int>{ 2, 1 }));
		CHECK((descending.keys() == std::vector<int>{ 1, 2 }));
		// The comparator came along, so lookups still work in each container's own order
		CHECK(ascending.find(2) == ascending.begin());
		CHECK(descending.find(2) == descending.begin() + 1);
	}

	SECTION("the free form is found by argument-dependent lookup")
	{
		using std::swap;
		swap(ascending, descending);
		CHECK((ascending.keys() == std::vector<int>{ 2, 1 }));
		CHECK((descending.keys() == std::vector<int>{ 1, 2 }));
	}

	SECTION("flat_set swaps too")
	{
		flat_set<int> left{ 1, 2 };
		flat_set<int> right{ 8, 9 };
		using std::swap;
		swap(left, right);
		CHECK((left.keys() == std::vector<int>{ 8, 9 }));
		CHECK((right.keys() == std::vector<int>{ 1, 2 }));
	}

	SECTION("an open batch survives the swap")
	{
		flat_set<int> batching{ 1 };
		flat_set<int> plain{ 5 };
		batching.begin_batch();
		batching.append_unsorted(0);

		using std::swap;
		swap(batching, plain);
		CHECK_FALSE(batching.batch_open());
		REQUIRE(plain.batch_open());

		plain.end_batch();
		CHECK((plain.keys() == std::vector<int>{ 0, 1 }));
		CHECK((batching.keys() == std::vector<int>{ 5 }));
	}
}

TEST_CASE("flat containers order lexicographically", "[flat-map][flat-set]")
{
	using map_type = flat_map<int, int>;
	static_assert(std::three_way_comparable<map_type>);
	static_assert(std::same_as<decltype(map_type{} <=> map_type{}), std::strong_ordering>);

	SECTION("a differing key decides before any mapped value")
	{
		// Comparing the key vectors and then the value vectors would call this greater, not less
		const map_type left{ { 1, 0 }, { 3, 0 } };
		const map_type right{ { 1, 5 }, { 2, 0 } };
		CHECK(left < right);
		CHECK(right > left);
	}

	SECTION("a mapped value decides when the keys match")
	{
		CHECK((map_type{ { 1, 10 } } < map_type{ { 1, 20 } }));
		CHECK((map_type{ { 1, 20 } } > map_type{ { 1, 10 } }));
	}

	SECTION("a prefix is less than the longer container")
	{
		CHECK((map_type{ { 1, 10 } } < map_type{ { 1, 10 }, { 2, 20 } }));
		CHECK((map_type{} < map_type{ { 1, 10 } }));
		CHECK((map_type{} <=> map_type{}) == std::strong_ordering::equal);
	}

	SECTION("equivalent containers compare equal and the relational operators agree")
	{
		const map_type left{ { 1, 10 }, { 2, 20 } };
		const map_type right{ { 2, 20 }, { 1, 10 } };
		CHECK((left <=> right) == std::strong_ordering::equal);
		CHECK(left <= right);
		CHECK(left >= right);
		CHECK_FALSE(left < right);
		CHECK_FALSE(left > right);
	}

	SECTION("flat_set orders on keys alone")
	{
		CHECK((flat_set<int>{ 1, 2 } < flat_set<int>{ 1, 3 }));
		CHECK((flat_set<int>{ 1 } < flat_set<int>{ 1, 2 }));
		CHECK((flat_set<int>{ 2, 1 } <=> flat_set<int>{ 1, 2 }) == std::strong_ordering::equal);
	}

	SECTION("a mapped type carrying only operator< still orders, through weak_ordering")
	{
		using ordered_map = flat_map<int, move_only_value>;
		static_assert(std::same_as<decltype(std::declval<const ordered_map&>() <=> std::declval<const ordered_map&>()), std::weak_ordering>);

		ordered_map left;
		ordered_map right;
		CHECK(left.append_sorted_unique(1, move_only_value(10)));
		CHECK(right.append_sorted_unique(1, move_only_value(20)));
		CHECK(left < right);
	}
}

TEST_CASE("comparison operators stay out of the way of comparator-only keys", "[flat-map][flat-set]")
{
	// ordered_only_key carries none of ==, < or <=>, so the containers must simply not be comparable either way
	static_assert(!std::three_way_comparable<flat_map<ordered_only_key, int, ordered_only_less>>);
	static_assert(!std::three_way_comparable<flat_set<ordered_only_key, ordered_only_less>>);
	static_assert(!std::equality_comparable<flat_map<ordered_only_key, int, ordered_only_less>>);
	static_assert(!std::equality_comparable<flat_set<ordered_only_key, ordered_only_less>>);

	static_assert(std::equality_comparable<flat_map<int, int>>);
	static_assert(std::three_way_comparable<flat_map<int, int>>);

	// move_only_value orders with < but carries no ==, so the map orders without being equality comparable
	using orderable_map = flat_map<int, move_only_value>;
	static_assert(!std::equality_comparable<orderable_map>);
	static_assert(!std::three_way_comparable<orderable_map>); // Bundles equality in, so the missing == fails it
	static_assert(std::same_as<decltype(std::declval<const orderable_map&>() <=> std::declval<const orderable_map&>()), std::weak_ordering>);

	// Still perfectly usable for everything else
	flat_map<ordered_only_key, int, ordered_only_less> map;
	map.try_emplace(ordered_only_key{ 2 }, 20);
	map.try_emplace(ordered_only_key{ 1 }, 10);
	CHECK(map.size() == 2);
	CHECK(map.find(ordered_only_key{ 1 })->second == 10);
}

TEST_CASE("flat containers construct from a range", "[flat-map][flat-set]")
{
	const std::vector<std::pair<int, std::string>> entries{ { 3, "three" }, { 1, "one" }, { 2, "two" }, { 1, "duplicate" } };
	const flat_map<int, std::string> map(entries.begin(), entries.end());
	CHECK((map.keys() == std::vector<int>{ 1, 2, 3 }));
	CHECK((map.values() == std::vector<std::string>{ "one", "two", "three" }));

	const std::vector<int> keys{ 3, 1, 2, 1 };
	const flat_set<int> set(keys.begin(), keys.end());
	CHECK((set.keys() == std::vector<int>{ 1, 2, 3 }));

	SECTION("an empty range yields an empty container")
	{
		const std::vector<std::pair<int, std::string>> empty;
		const flat_map<int, std::string> empty_map(empty.begin(), empty.end());
		CHECK(empty_map.empty());
	}

	SECTION("a comparator can be supplied alongside the range")
	{
		const std::vector<std::pair<int, int>> pairs{ { 1, 10 }, { 2, 20 } };
		const flat_map<int, int, directional_less> descending(pairs.begin(), pairs.end(), directional_less{ true });
		CHECK((descending.keys() == std::vector<int>{ 2, 1 }));

		const flat_set<int, directional_less> descending_set(keys.begin(), keys.end(), directional_less{ true });
		CHECK((descending_set.keys() == std::vector<int>{ 3, 2, 1 }));
	}

	SECTION("an input iterator range works")
	{
		std::istringstream numbers{ "4 1 3 1" };
		// Named, because flat_set<int> s(istream_iterator<int>(numbers), istream_iterator<int>()) is the most vexing parse
		const std::istream_iterator<int> first{ numbers };
		const std::istream_iterator<int> last;
		const flat_set<int> from_stream(first, last);
		CHECK((from_stream.keys() == std::vector<int>{ 1, 3, 4 }));
	}
}

TEST_CASE("flat containers erase by predicate", "[flat-map][flat-set]")
{
	flat_map<int, std::string> map{ { 1, "one" }, { 2, "two" }, { 3, "three" }, { 4, "four" }, { 5, "five" } };

	SECTION("matching entries go, the rest keep their order")
	{
		CHECK(erase_if(map, [](const auto& entry) { return entry.first % 2 == 0; }) == 2);
		CHECK((map.keys() == std::vector<int>{ 1, 3, 5 }));
		CHECK((map.values() == std::vector<std::string>{ "one", "three", "five" }));
	}

	SECTION("the mapped value is readable from the predicate")
	{
		// "three", "four" and "five" go; "one" and "two" are exactly three characters
		CHECK(erase_if(map, [](const auto& entry) { return entry.second.size() > 3; }) == 3);
		CHECK((map.keys() == std::vector<int>{ 1, 2 }));
	}

	SECTION("erasing everything and erasing nothing")
	{
		CHECK(erase_if(map, [](const auto&) { return false; }) == 0);
		CHECK(map.size() == 5);
		CHECK(erase_if(map, [](const auto&) { return true; }) == 5);
		CHECK(map.empty());
		CHECK(erase_if(map, [](const auto&) { return true; }) == 0);
	}

	SECTION("the first and the last entry are erasable")
	{
		CHECK(erase_if(map, [](const auto& entry) { return entry.first == 1 || entry.first == 5; }) == 2);
		CHECK((map.keys() == std::vector<int>{ 2, 3, 4 }));
	}

	SECTION("flat_set erases by predicate too")
	{
		flat_set<int> set{ 1, 2, 3, 4, 5 };
		CHECK(erase_if(set, [](int key) { return key > 3; }) == 2);
		CHECK((set.keys() == std::vector<int>{ 1, 2, 3 }));
		CHECK(erase_if(set, [](int) { return false; }) == 0);
	}

	SECTION("a move-only mapped value survives the compaction")
	{
		flat_map<int, move_only_value> movable;
		for (int key = 1; key <= 5; ++key)
			CHECK(movable.append_sorted_unique(key, move_only_value(key * 10)));

		CHECK(erase_if(movable, [](const auto& entry) { return entry.first % 2 == 0; }) == 2);
		CHECK((movable.keys() == std::vector<int>{ 1, 3, 5 }));
		CHECK(movable.at(1).value == 10);
		CHECK(movable.at(3).value == 30);
		CHECK(movable.at(5).value == 50);
	}
}

TEST_CASE("flat containers deduce their template arguments", "[flat-map][flat-set]")
{
	const std::vector<std::pair<int, std::string>> entries{ { 2, "two" }, { 1, "one" } };
	flat_map deduced_map(entries.begin(), entries.end());
	static_assert(std::same_as<decltype(deduced_map), flat_map<int, std::string, std::less<>>>);
	CHECK((deduced_map.keys() == std::vector<int>{ 1, 2 }));

	// A std::map iterator yields pair<const Key, Mapped>, and the const must not reach the deduced key type
	const std::map<int, std::string> source{ { 2, "two" }, { 1, "one" } };
	flat_map from_std_map(source.begin(), source.end());
	static_assert(std::same_as<decltype(from_std_map), flat_map<int, std::string, std::less<>>>);
	CHECK((from_std_map.values() == std::vector<std::string>{ "one", "two" }));

	flat_map listed_map{ std::pair{ 2, std::string("two") }, std::pair{ 1, std::string("one") } };
	static_assert(std::same_as<decltype(listed_map), flat_map<int, std::string, std::less<>>>);
	CHECK((listed_map.keys() == std::vector<int>{ 1, 2 }));

	const std::vector<int> keys{ 3, 1, 2 };
	flat_set deduced_set(keys.begin(), keys.end());
	static_assert(std::same_as<decltype(deduced_set), flat_set<int, std::less<>>>);
	CHECK((deduced_set.keys() == std::vector<int>{ 1, 2, 3 }));

	flat_set listed_set{ 3, 1, 2 };
	static_assert(std::same_as<decltype(listed_set), flat_set<int, std::less<>>>);
	CHECK((listed_set.keys() == std::vector<int>{ 1, 2, 3 }));

	SECTION("the deduced comparator stays transparent, so heterogeneous lookup survives deduction")
	{
		const std::vector<std::string> names{ "two", "one" };
		flat_set deduced_names(names.begin(), names.end());
		static_assert(std::same_as<decltype(deduced_names), flat_set<std::string, std::less<>>>);
		CHECK(deduced_names.contains(std::string_view("one")));

		const std::vector<std::pair<std::string, int>> pairs{ { "two", 2 }, { "one", 1 } };
		flat_map deduced_pairs(pairs.begin(), pairs.end());
		static_assert(std::same_as<decltype(deduced_pairs), flat_map<std::string, int, std::less<>>>);
		CHECK(deduced_pairs.at(std::string_view("two")) == 2);
	}

	SECTION("an explicit comparator is deduced alongside the elements")
	{
		flat_set descending(keys.begin(), keys.end(), directional_less{ true });
		static_assert(std::same_as<decltype(descending), flat_set<int, directional_less>>);
		CHECK((descending.keys() == std::vector<int>{ 3, 2, 1 }));

		flat_map descending_map(entries.begin(), entries.end(), directional_less{ true });
		static_assert(std::same_as<decltype(descending_map), flat_map<int, std::string, directional_less>>);
		CHECK((descending_map.keys() == std::vector<int>{ 2, 1 }));
	}
}

TEST_CASE("a sorted range past the end is appended without a merge", "[flat-map][flat-set]")
{
	SECTION("the existing keys are never compared against")
	{
		flat_map<counted_key, int, counted_less> map;
		std::vector<std::pair<counted_key, int>> initial;
		for (int value = 0; value < 100; ++value)
			initial.emplace_back(counted_key{ value }, value);
		map.insert_sorted(initial.begin(), initial.end());

		const std::vector<std::pair<counted_key, int>> appended{ { counted_key{ 100 }, 100 }, { counted_key{ 101 }, 101 } };
		counted_less::calls = 0;
		map.insert_sorted(appended.begin(), appended.end());

		// A merge walks all 100 existing keys; the append path only tests the boundary
		CHECK(counted_less::calls < 10);
		CHECK(map.size() == 102);
		CHECK(map.at(counted_key{ 101 }) == 101);
	}

	SECTION("a key equal to the last existing one still merges, and the existing entry wins")
	{
		flat_map<int, std::string> map{ { 1, "one" }, { 2, "existing" } };
		const std::vector<std::pair<int, std::string>> incoming{ { 2, "replacement" }, { 3, "three" } };
		map.insert_sorted(incoming.begin(), incoming.end());

		CHECK((map.keys() == std::vector<int>{ 1, 2, 3 }));
		CHECK((map.values() == std::vector<std::string>{ "one", "existing", "three" }));
	}

	SECTION("duplicates inside the appended range collapse to the first")
	{
		flat_map<int, std::string> map{ { 1, "one" } };
		const std::vector<std::pair<int, std::string>> incoming{ { 2, "first two" }, { 2, "second two" }, { 3, "three" } };
		map.insert_sorted(incoming.begin(), incoming.end());

		CHECK((map.keys() == std::vector<int>{ 1, 2, 3 }));
		CHECK((map.values() == std::vector<std::string>{ "one", "first two", "three" }));
	}

	SECTION("the batch protocol reaches the same path")
	{
		flat_map<int, std::string> map{ { 1, "one" }, { 2, "two" } };
		map.begin_batch();
		map.append_unsorted(4, "four");
		map.append_unsorted(3, "three");
		map.append_unsorted(4, "second four");
		map.end_batch();

		CHECK((map.keys() == std::vector<int>{ 1, 2, 3, 4 }));
		CHECK((map.values() == std::vector<std::string>{ "one", "two", "three", "four" }));
	}

	SECTION("insert(first, last) reaches it too, and a partly overlapping range still merges")
	{
		flat_map<int, int> map{ { 10, 100 }, { 20, 200 } };
		map.insert({ { 30, 300 }, { 40, 400 } });
		CHECK((map.keys() == std::vector<int>{ 10, 20, 30, 40 }));

		map.insert({ { 5, 50 }, { 25, 250 }, { 50, 500 } });
		CHECK((map.keys() == std::vector<int>{ 5, 10, 20, 25, 30, 40, 50 }));
		CHECK((map.values() == std::vector<int>{ 50, 100, 200, 250, 300, 400, 500 }));
	}

	SECTION("flat_set appends the same way")
	{
		flat_set<int> set{ 1, 2 };
		const std::vector<int> appended{ 3, 3, 4 };
		set.insert_sorted(appended.begin(), appended.end());
		CHECK((set.keys() == std::vector<int>{ 1, 2, 3, 4 }));

		const std::vector<int> overlapping{ 2, 5 };
		set.insert_sorted(overlapping.begin(), overlapping.end());
		CHECK((set.keys() == std::vector<int>{ 1, 2, 3, 4, 5 }));

		set.begin_batch();
		set.append_unsorted(7);
		set.append_unsorted(6);
		set.end_batch();
		CHECK((set.keys() == std::vector<int>{ 1, 2, 3, 4, 5, 6, 7 }));
	}

	SECTION("an ascending batch is finalized without relocating anything")
	{
		flat_map<int, counted_move> map;
		for (int key = 0; key < 10; ++key)
			CHECK(map.append_sorted_unique(key, counted_move(key)));

		map.begin_batch();
		map.append_unsorted(10, counted_move(10));
		map.append_unsorted(11, counted_move(11));

		counted_move::moves = 0;
		map.end_batch();

		// The tail already sits where it belongs and in order: nothing is materialized, permuted or appended back
		CHECK(counted_move::moves == 0);
		REQUIRE(map.size() == 12);
		CHECK(map.at(11).value == 11);
	}

	SECTION("a move-only mapped value is moved, not copied, along the append path")
	{
		flat_map<int, move_only_value> map;
		CHECK(map.append_sorted_unique(1, move_only_value(10)));

		std::vector<std::pair<int, move_only_value>> incoming;
		incoming.emplace_back(2, move_only_value(20));
		incoming.emplace_back(3, move_only_value(30));
		map.insert(std::make_move_iterator(incoming.begin()), std::make_move_iterator(incoming.end()));

		CHECK((map.keys() == std::vector<int>{ 1, 2, 3 }));
		CHECK(map.at(2).value == 20);
		CHECK(map.at(3).value == 30);
	}
}

TEST_CASE("flat containers adopt and hand back their backing vectors", "[flat-map][flat-set]")
{
	SECTION("a sorted unique vector pair is adopted, not copied")
	{
		std::vector<int> keys{ 1, 2, 3 };
		std::vector<std::string> values{ "one", "two", "three" };
		const auto* const adopted_keys = keys.data();
		const auto* const adopted_values = values.data();

		const flat_map<int, std::string> map(sorted_unique, std::move(keys), std::move(values));

		CHECK(map.keys().data() == adopted_keys);
		CHECK(map.values().data() == adopted_values);
		CHECK(map.at(3) == "three");
	}

	SECTION("adopting a sorted vector pair relocates no elements at all")
	{
		std::vector<int> keys{ 1, 2, 3 };
		std::vector<counted_move> values;
		values.reserve(3);
		for (int value = 10; value <= 30; value += 10)
			values.emplace_back(value);

		counted_move::moves = 0;
		const flat_map<int, counted_move> map(sorted_unique, std::move(keys), std::move(values));

		CHECK(counted_move::moves == 0);
		CHECK(map.at(2).value == 20);
	}

	SECTION("an unsorted vector pair is sorted and deduplicated inside the adopted buffer")
	{
		std::vector<int> keys{ 3, 1, 2, 1 };
		std::vector<std::string> values{ "three", "one", "two", "duplicate one" };
		const auto* const adopted_keys = keys.data();

		const flat_map<int, std::string> map(std::move(keys), std::move(values));

		CHECK(map.keys().data() == adopted_keys);
		CHECK((map.keys() == std::vector<int>{ 1, 2, 3 }));
		CHECK((map.values() == std::vector<std::string>{ "one", "two", "three" }));
	}

	SECTION("extract() empties the container and hands the buffers over")
	{
		flat_map<int, std::string> map{ { 1, "one" }, { 2, "two" } };
		const auto* const original_keys = map.keys().data();

		auto [keys, values] = std::move(map).extract();

		CHECK(keys.data() == original_keys);
		CHECK((keys == std::vector<int>{ 1, 2 }));
		CHECK((values == std::vector<std::string>{ "one", "two" }));
		CHECK(map.empty());
		CHECK_FALSE(map.batch_open());
	}

	SECTION("extract() is available only on an rvalue")
	{
		static_assert(!extractable_as_lvalue<flat_map<int, int>>);
		static_assert(extractable_as_rvalue<flat_map<int, int>>);
		static_assert(!extractable_as_lvalue<flat_set<int>>);
		static_assert(extractable_as_rvalue<flat_set<int>>);
	}

	SECTION("storage survives a round trip through the caller")
	{
		flat_map<int, std::string> map{ { 1, "one" }, { 2, "two" } };
		auto [keys, values] = std::move(map).extract();
		keys.push_back(3);
		values.push_back("three");

		map.replace(sorted_unique, std::move(keys), std::move(values));

		CHECK((map.keys() == std::vector<int>{ 1, 2, 3 }));
		CHECK(map.at(3) == "three");
	}

	SECTION("replace() keeps the comparator the container was built with")
	{
		flat_map<int, int, directional_less> map(directional_less{ true });
		map.replace(sorted_unique, std::vector<int>{ 3, 2, 1 }, std::vector<int>{ 30, 20, 10 });

		CHECK((map.keys() == std::vector<int>{ 3, 2, 1 }));
		CHECK(map.at(2) == 20);
		CHECK_FALSE(map.contains(4));

		// The untagged overload sorts by that same comparator
		map.replace(std::vector<int>{ 5, 9, 7 }, std::vector<int>{ 50, 90, 70 });
		CHECK((map.keys() == std::vector<int>{ 9, 7, 5 }));
		CHECK(map.at(7) == 70);
	}

	SECTION("flat_set adopts, extracts and replaces the same way")
	{
		std::vector<int> keys{ 1, 2, 3 };
		const auto* const adopted = keys.data();
		flat_set<int> set(sorted_unique, std::move(keys));
		CHECK(set.keys().data() == adopted);

		auto extracted = std::move(set).extract();
		CHECK(extracted.data() == adopted);
		CHECK(set.empty());

		extracted.push_back(4);
		set.replace(sorted_unique, std::move(extracted));
		CHECK((set.keys() == std::vector<int>{ 1, 2, 3, 4 }));

		set.replace(std::vector<int>{ 30, 10, 20, 10 });
		CHECK((set.keys() == std::vector<int>{ 10, 20, 30 }));

		const flat_set<int> sorted_in_place(std::vector<int>{ 3, 1, 2, 1 });
		CHECK((sorted_in_place.keys() == std::vector<int>{ 1, 2, 3 }));
	}

	SECTION("the flat_set vector constructor never converts implicitly")
	{
		static_assert(std::is_constructible_v<flat_set<int>, std::vector<int>>);
		static_assert(!std::is_convertible_v<std::vector<int>, flat_set<int>>);
	}

	SECTION("empty vectors are adopted without a merge")
	{
		const flat_map<int, int> map(std::vector<int>{}, std::vector<int>{});
		CHECK(map.empty());

		flat_set<int> set(std::vector<int>{});
		CHECK(set.empty());
		set.replace(std::vector<int>{});
		CHECK(set.empty());
	}
}

TEST_CASE("flat containers merge another container of the same type", "[flat-map][flat-set]")
{
	SECTION("the source is consumed and existing entries win the collisions")
	{
		flat_map<int, std::string> destination{ { 1, "one" }, { 3, "existing three" } };
		flat_map<int, std::string> source{ { 2, "two" }, { 3, "dropped three" }, { 4, "four" } };

		destination.merge(std::move(source));

		CHECK((destination.keys() == std::vector<int>{ 1, 2, 3, 4 }));
		CHECK((destination.values() == std::vector<std::string>{ "one", "two", "existing three", "four" }));
		CHECK(source.empty());
		CHECK_FALSE(source.batch_open());
	}

	SECTION("merging into an empty container adopts the source's buffers")
	{
		flat_map<int, int> destination;
		flat_map<int, int> source{ { 1, 10 }, { 2, 20 } };
		const auto* const adopted = source.keys().data();

		destination.merge(std::move(source));

		CHECK(destination.keys().data() == adopted);
		CHECK((destination.keys() == std::vector<int>{ 1, 2 }));
		CHECK(source.empty());
	}

	SECTION("an empty source leaves the destination alone")
	{
		flat_map<int, int> destination{ { 1, 10 } };
		destination.merge(flat_map<int, int>{});
		CHECK((destination.keys() == std::vector<int>{ 1 }));
	}

	SECTION("a source sorting past the end takes the append path")
	{
		flat_map<counted_key, int, counted_less> destination;
		std::vector<std::pair<counted_key, int>> initial;
		for (int value = 0; value < 100; ++value)
			initial.emplace_back(counted_key{ value }, value);
		destination.insert_sorted(initial.begin(), initial.end());

		flat_map<counted_key, int, counted_less> source;
		CHECK(source.append_sorted_unique(counted_key{ 100 }, 100));
		CHECK(source.append_sorted_unique(counted_key{ 101 }, 101));

		counted_less::calls = 0;
		destination.merge(std::move(source));

		// A merge walks all 100 existing keys; the append path only tests the boundary
		CHECK(counted_less::calls < 10);
		CHECK(destination.size() == 102);
		CHECK(destination.at(counted_key{ 101 }) == 101);
	}

	SECTION("a move-only mapped value crosses over without a copy")
	{
		flat_map<int, move_only_value> destination;
		CHECK(destination.append_sorted_unique(1, move_only_value(10)));

		flat_map<int, move_only_value> source;
		CHECK(source.append_sorted_unique(0, move_only_value(0)));
		CHECK(source.append_sorted_unique(2, move_only_value(20)));

		destination.merge(std::move(source));

		CHECK((destination.keys() == std::vector<int>{ 0, 1, 2 }));
		CHECK(destination.at(2).value == 20);
		CHECK(source.empty());
	}

	SECTION("a stateful comparator orders the merge")
	{
		flat_map<int, int, directional_less> destination(directional_less{ true });
		CHECK(destination.append_sorted_unique(9, 90));
		CHECK(destination.append_sorted_unique(5, 50));

		flat_map<int, int, directional_less> source(directional_less{ true });
		CHECK(source.append_sorted_unique(7, 70));
		CHECK(source.append_sorted_unique(1, 10));

		destination.merge(std::move(source));

		CHECK((destination.keys() == std::vector<int>{ 9, 7, 5, 1 }));
		CHECK(destination.at(7) == 70);
	}

	SECTION("flat_set merges the same way")
	{
		flat_set<int> destination{ 1, 3 };
		flat_set<int> source{ 2, 3, 4 };

		destination.merge(std::move(source));

		CHECK((destination.keys() == std::vector<int>{ 1, 2, 3, 4 }));
		CHECK(source.empty());

		destination.merge(flat_set<int>{});
		CHECK(destination.size() == 4);

		flat_set<int> adopting;
		flat_set<int> donor{ 5, 6 };
		adopting.merge(std::move(donor));
		CHECK((adopting.keys() == std::vector<int>{ 5, 6 }));
	}
}

TEMPLATE_TEST_CASE("flat_map is unchanged or empty after any throw", "[flat-map]", armed_value<true>, armed_value<false>)
{
	using value = TestType;
	using map_type = flat_map<value, value, armed_less>;

	const bool spare_capacity = GENERATE(true, false);
	CAPTURE(spare_capacity);
	const auto make_map = [&] {
		map_type map;
		for (const int key : { 2, 4, 6, 8 })
			map.try_emplace(key, key * 10);
		if (spare_capacity)
			map.reserve(20);
		else
			map.shrink_to_fit();
		return map;
	};
	const auto check = [&](auto operation) { check_every_throw_point(make_map, operation); };

	SECTION("single insertion")
	{
		check([](map_type& map) { map.try_emplace(1, 10); });
		check([](map_type& map) { map.try_emplace(5, 50); });
		check([](map_type& map) { map.try_emplace(9, 90); });
		check([](map_type& map) { (void)map.append_sorted_unique(9, 90); });
	}

	SECTION("range insertion")
	{
		const std::vector<std::pair<int, int>> interleaved{ { 7, 70 }, { 1, 10 }, { 4, 0 }, { 9, 90 }, { 1, 0 }, { 3, 30 } };
		const std::vector<std::pair<int, int>> past_the_end{ { 11, 110 }, { 9, 90 }, { 10, 100 }, { 9, 0 } };
		const std::vector<std::pair<int, int>> sorted{ { 1, 10 }, { 4, 0 }, { 5, 50 }, { 9, 90 } };
		check([&](map_type& map) { map.insert(interleaved.begin(), interleaved.end()); });
		check([&](map_type& map) { map.insert(past_the_end.begin(), past_the_end.end()); });
		check([&](map_type& map) { map.insert_sorted(sorted.begin(), sorted.end()); });
	}

	SECTION("batch")
	{
		check([](map_type& map) {
			const int throw_point = std::exchange(throw_countdown::operations_left, -1);
			map.begin_batch();
			for (const int key : { 7, 1, 4, 9, 1 })
				map.append_unsorted(key, key * 10);
			throw_countdown::operations_left = throw_point;
			end_batch_or_abort(map);
		});
	}

	SECTION("a few entries into many")
	{
		const auto make_large_map = [&] {
			map_type map;
			for (int key = 202; key <= 360; key += 2)
				map.try_emplace(key, key * 10);
			if (spare_capacity)
				map.reserve(100);
			else
				map.shrink_to_fit();
			return map;
		};
		const std::vector<std::pair<int, int>> with_new_first{ { 201, 10 }, { 204, 0 }, { 205, 50 }, { 361, 1610 } };
		const std::vector<std::pair<int, int>> behind_the_first{ { 205, 50 }, { 204, 0 }, { 205, 0 }, { 355, 1550 } };
		check_every_throw_point(make_large_map, [&](map_type& map) { map.insert_sorted(with_new_first.begin(), with_new_first.end()); });
		check_every_throw_point(make_large_map, [&](map_type& map) { map.insert(behind_the_first.begin(), behind_the_first.end()); });
	}

	SECTION("merge and replace")
	{
		check([](map_type& map) {
			map_type source;
			const int throw_point = std::exchange(throw_countdown::operations_left, -1);
			for (const int key : { 1, 4, 5, 9 })
				source.try_emplace(key, 0);
			throw_countdown::operations_left = throw_point;
			map.merge(std::move(source));
		});
		check([](map_type& map) {
			std::vector<value> keys, values;
			const int throw_point = std::exchange(throw_countdown::operations_left, -1);
			for (const int key : { 5, 1, 9, 5, 3 }) {
				keys.emplace_back(key);
				values.emplace_back(key);
			}
			throw_countdown::operations_left = throw_point;
			map.replace(std::move(keys), std::move(values));
		});
	}

	SECTION("erasure")
	{
		check([](map_type& map) { map.erase(map.begin() + 1); });
		check([](map_type& map) { map.erase(map.begin(), map.begin() + 2); });
		check([](map_type& map) { map.erase(4); });
		check([](map_type& map) {
			erase_if(map, [](const auto& entry) { throw_countdown::tick(); return entry.first.value == 2 || entry.first.value == 6; });
		});
	}

	SECTION("copy assignment")
	{
		if constexpr (std::is_copy_constructible_v<value>) {
			const map_type source = [] {
				map_type map;
				for (const int key : { 1, 3, 5 })
					map.try_emplace(key, 0);
				return map;
			}();
			check([&](map_type& map) { map = source; });
		}
	}
}

TEMPLATE_TEST_CASE("flat_set is unchanged or empty after any throw", "[flat-set]", armed_value<true>, armed_value<false>)
{
	using value = TestType;
	using set_type = flat_set<value, armed_less>;

	const bool spare_capacity = GENERATE(true, false);
	CAPTURE(spare_capacity);
	const auto make_set = [&] {
		set_type set;
		for (const int key : { 2, 4, 6, 8 })
			set.insert(key);
		if (spare_capacity)
			set.reserve(20);
		else
			set.shrink_to_fit();
		return set;
	};
	const auto check = [&](auto operation) { check_every_throw_point(make_set, operation); };

	SECTION("insertion")
	{
		const std::vector<int> interleaved{ 7, 1, 4, 9, 1, 3 };
		const std::vector<int> past_the_end{ 11, 9, 10, 9 };
		const std::vector<int> sorted{ 1, 4, 5, 9 };
		check([](set_type& set) { set.insert(1); });
		check([](set_type& set) { set.insert(5); });
		check([](set_type& set) { set.insert(9); });
		check([](set_type& set) { (void)set.append_sorted_unique(9); });
		check([&](set_type& set) { set.insert(interleaved.begin(), interleaved.end()); });
		check([&](set_type& set) { set.insert(past_the_end.begin(), past_the_end.end()); });
		check([&](set_type& set) { set.insert_sorted(sorted.begin(), sorted.end()); });
	}

	SECTION("a few entries into many")
	{
		const auto make_large_set = [&] {
			set_type set;
			for (int key = 202; key <= 360; key += 2)
				set.insert(key);
			if (spare_capacity)
				set.reserve(100);
			else
				set.shrink_to_fit();
			return set;
		};
		const std::vector<int> with_new_first{ 201, 204, 205, 361 };
		const std::vector<int> behind_the_first{ 205, 204, 205, 355 };
		check_every_throw_point(make_large_set, [&](set_type& set) { set.insert_sorted(with_new_first.begin(), with_new_first.end()); });
		check_every_throw_point(make_large_set, [&](set_type& set) { set.insert(behind_the_first.begin(), behind_the_first.end()); });
	}

	SECTION("merge and replace")
	{
		check([](set_type& set) {
			set_type source;
			const int throw_point = std::exchange(throw_countdown::operations_left, -1);
			for (const int key : { 1, 4, 5, 9 })
				source.insert(key);
			throw_countdown::operations_left = throw_point;
			set.merge(std::move(source));
		});
		check([](set_type& set) {
			std::vector<value> keys;
			const int throw_point = std::exchange(throw_countdown::operations_left, -1);
			for (const int key : { 5, 1, 9, 5, 3 })
				keys.emplace_back(key);
			throw_countdown::operations_left = throw_point;
			set.replace(std::move(keys));
		});
	}

	SECTION("erasure")
	{
		check([](set_type& set) { set.erase(set.begin() + 1); });
		check([](set_type& set) { set.erase(set.begin(), set.begin() + 2); });
		check([](set_type& set) {
			erase_if(set, [](const auto& key) { throw_countdown::tick(); return key.value == 2 || key.value == 6; });
		});
	}
}

TEST_CASE("flat containers keep their entries when nothing has moved before the throw", "[flat-map][flat-set]")
{
	struct failure {};

	flat_map<int, int> map{ { 1, 10 }, { 2, 20 }, { 3, 30 } };
	flat_set<int> set{ 1, 2, 3 };

	// The first entry is rejected, but nothing is written over it before the predicate throws
	const auto reject_first_then_throw = [](int key) { return key == 1 ? true : throw failure{}; };
	CHECK_THROWS_AS(erase_if(map, [&](const auto& entry) { return reject_first_then_throw(entry.first); }), failure);
	CHECK_THROWS_AS(erase_if(set, reject_first_then_throw), failure);
	CHECK((map.keys() == std::vector<int>{ 1, 2, 3 }));
	CHECK((map.values() == std::vector<int>{ 10, 20, 30 }));
	CHECK((set.keys() == std::vector<int>{ 1, 2, 3 }));
}

// int and bool entries are small and trivially copyable: erase_if() has a loop of its own for them
TEST_CASE("flat containers of small trivial types erase any combination of entries", "[flat-map][flat-set]")
{
	constexpr int entry_count = 8;
	struct failure {};

	std::vector<int> keys;
	std::vector<int> values;
	std::vector<bool> flags;
	for (int key = 0; key < entry_count; ++key) {
		keys.push_back(key);
		values.push_back(key * 10);
		flags.push_back(key % 3 == 0);
	}

	// Bit k of a pattern: the entry with key k is erased
	for (unsigned pattern = 0; pattern < (1u << entry_count); ++pattern) {
		const auto is_erased = [&](int key) { return ((pattern >> key) & 1u) != 0; };

		std::vector<int> kept_keys;
		std::vector<int> kept_values;
		std::vector<bool> kept_flags;
		for (int key = 0; key < entry_count; ++key) {
			if (!is_erased(key)) {
				kept_keys.push_back(key);
				kept_values.push_back(key * 10);
				kept_flags.push_back(key % 3 == 0);
			}
		}

		CAPTURE(pattern);
		const auto erased_count = keys.size() - kept_keys.size();
		std::vector<int> seen_keys;

		flat_map<int, int> map(sorted_unique, keys, values);
		REQUIRE(erase_if(map, [&](const auto& entry) {
			REQUIRE(entry.second == entry.first * 10);
			seen_keys.push_back(entry.first);
			return is_erased(entry.first);
		}) == erased_count);
		REQUIRE(seen_keys == keys);
		REQUIRE(map.keys() == kept_keys);
		REQUIRE(map.values() == kept_values);

		flat_map<int, bool> flag_map(sorted_unique, keys, flags);
		REQUIRE(erase_if(flag_map, [&](const auto& entry) { return is_erased(entry.first); }) == erased_count);
		REQUIRE(flag_map.keys() == kept_keys);
		REQUIRE(flag_map.values() == kept_flags);

		seen_keys.clear();
		flat_set<int> set(sorted_unique, keys);
		REQUIRE(erase_if(set, [&](int key) { seen_keys.push_back(key); return is_erased(key); }) == erased_count);
		REQUIRE(seen_keys == keys);
		REQUIRE(set.keys() == kept_keys);

		// A throw leaves everything in place until a kept entry has moved, and clears the container after that
		for (int throwing_key = 0; throwing_key < entry_count; ++throwing_key) {
			CAPTURE(throwing_key);
			const auto throwing_predicate = [&](int key) { return key == throwing_key ? throw failure{} : is_erased(key); };
			bool any_erased = false;
			bool any_moved = false;
			for (int key = 0; key < throwing_key; ++key) {
				any_moved = any_moved || (any_erased && !is_erased(key));
				any_erased = any_erased || is_erased(key);
			}

			flat_map<int, int> throwing_map(sorted_unique, keys, values);
			REQUIRE_THROWS_AS(erase_if(throwing_map, [&](const auto& entry) { return throwing_predicate(entry.first); }), failure);
			REQUIRE(throwing_map.keys() == (any_moved ? std::vector<int>{} : keys));
			REQUIRE(throwing_map.values() == (any_moved ? std::vector<int>{} : values));

			flat_set<int> throwing_set(sorted_unique, keys);
			REQUIRE_THROWS_AS(erase_if(throwing_set, throwing_predicate), failure);
			REQUIRE(throwing_set.keys() == (any_moved ? std::vector<int>{} : keys));
		}
	}
}

TEST_CASE("flat containers keep their entries and comparators when swapping the comparators throws", "[flat-map][flat-set]")
{
	flat_map<int, int, unswappable_less> ascending_map{ { { 1, 10 }, { 2, 20 } }, unswappable_less{ false } };
	flat_map<int, int, unswappable_less> descending_map{ { { 3, 30 }, { 4, 40 } }, unswappable_less{ true } };
	CHECK_THROWS_AS(ascending_map.swap(descending_map), armed_failure);
	CHECK((ascending_map.keys() == std::vector<int>{ 1, 2 }));
	CHECK((descending_map.keys() == std::vector<int>{ 4, 3 }));

	flat_set<int, unswappable_less> ascending_set{ { 1, 2 }, unswappable_less{ false } };
	flat_set<int, unswappable_less> descending_set{ { 3, 4 }, unswappable_less{ true } };
	CHECK_THROWS_AS(ascending_set.swap(descending_set), armed_failure);
	CHECK((ascending_set.keys() == std::vector<int>{ 1, 2 }));
	CHECK((descending_set.keys() == std::vector<int>{ 4, 3 }));
}

TEST_CASE("flat containers erase by a predicate whose result converts to bool only explicitly", "[flat-map][flat-set]")
{
	struct verdict
	{
		bool reject;
		explicit operator bool() const { return reject; }
	};

	flat_map<int, int> map{ { 1, 10 }, { 2, 20 }, { 3, 30 } };
	flat_set<int> set{ 1, 2, 3 };
	CHECK(erase_if(map, [](const auto& entry) { return verdict{ entry.first == 2 }; }) == 1);
	CHECK(erase_if(set, [](int key) { return verdict{ key == 2 }; }) == 1);
	CHECK((map.keys() == std::vector<int>{ 1, 3 }));
	CHECK((set.keys() == std::vector<int>{ 1, 3 }));
}

TEST_CASE("flat containers can be used again after a move", "[flat-map][flat-set]")
{
	static_assert(std::is_nothrow_move_constructible_v<flat_map<int, std::string>> && std::is_nothrow_move_assignable_v<flat_map<int, std::string>>);
	static_assert(std::is_nothrow_move_constructible_v<flat_set<std::string>> && std::is_nothrow_move_assignable_v<flat_set<std::string>>);

	SECTION("an open batch moves along and closes in the source")
	{
		flat_map<int, int> source{ { 3, 30 } };
		source.begin_batch();
		source.append_unsorted(1, 10);

		flat_map<int, int> constructed = std::move(source);
		CHECK_FALSE(source.batch_open());
		CHECK(source.empty());
		CHECK(source.try_emplace(5, 50).second);

		flat_map<int, int> assigned{ { 7, 70 } };
		assigned = std::move(constructed);
		CHECK_FALSE(constructed.batch_open());
		CHECK(constructed.empty());
		REQUIRE(assigned.batch_open());
		assigned.end_batch();
		CHECK((assigned.keys() == std::vector<int>{ 1, 3 }));

		flat_set<int> source_set{ 3 };
		source_set.begin_batch();
		source_set.append_unsorted(1);
		flat_set<int> moved_set = std::move(source_set);
		CHECK_FALSE(source_set.batch_open());
		CHECK(source_set.insert(5).second);
		REQUIRE(moved_set.batch_open());
		moved_set.end_batch();
		CHECK((moved_set.keys() == std::vector<int>{ 1, 3 }));
	}

	SECTION("the source works again once it is assigned a new comparator")
	{
		using comparator = std::function<bool(int, int)>;
		static_assert(std::is_nothrow_move_constructible_v<flat_map<int, int, comparator>> == std::is_nothrow_move_constructible_v<comparator>);

		flat_map<int, int, comparator> source{ { { 1, 10 }, { 2, 20 } }, std::greater<int>{} };
		const flat_map<int, int, comparator> moved = std::move(source);
		CHECK((moved.keys() == std::vector<int>{ 2, 1 }));

		source = flat_map<int, int, comparator>(std::less<int>{});
		source.insert({ { 4, 40 }, { 3, 30 } });
		CHECK((source.keys() == std::vector<int>{ 3, 4 }));
	}

	SECTION("a comparator that can't be assigned leaves the container without assignment")
	{
		int divisor = 10;
		const auto by_remainder = [divisor](int left, int right) { return left % divisor < right % divisor; };
		using map_type = flat_map<int, int, decltype(by_remainder)>;
		static_assert(std::is_copy_constructible_v<map_type> && std::is_move_constructible_v<map_type>);
		static_assert(!std::is_copy_assignable_v<map_type> && !std::is_move_assignable_v<map_type>);
	}
}

TEST_CASE("flat_set::insert builds the key from any type that can construct it", "[flat-set]")
{
	flat_set<std::string> set;
	CHECK(set.insert(std::string_view("two")).second);
	CHECK(set.insert(std::string_view("one")).second);
	CHECK_FALSE(set.insert(std::string_view("two")).second);
	CHECK((set.keys() == std::vector<std::string>{ "one", "two" }));

	// The argument refers to a part of a key that the insertion relocates
	flat_set<std::string> relocated{ "xab" };
	relocated.shrink_to_fit();
	CHECK(relocated.insert(std::string_view(relocated.front()).substr(1)).second);
	CHECK((relocated.keys() == std::vector<std::string>{ "ab", "xab" }));
}

TEST_CASE("flat containers read every element of a range once", "[flat-map][flat-set]")
{
	int reads = 0;
	// counted_move can't be copied: an entry built by the iterator must be moved into the map
	const auto entries = std::views::iota(0, 5) | std::views::transform([&reads](int key) { ++reads; return std::pair<int, counted_move>(key, counted_move(key * 10)); });

	const auto check = [&](const flat_map<int, counted_move>& map) {
		CHECK(reads == 5);
		CHECK((map.keys() == std::vector<int>{ 0, 1, 2, 3, 4 }));
		CHECK(map.at(4).value == 40);
	};

	SECTION("insert")
	{
		flat_map<int, counted_move> map;
		map.insert(entries.begin(), entries.end());
		check(map);
	}

	SECTION("insert_sorted")
	{
		flat_map<int, counted_move> map;
		map.insert_sorted(entries.begin(), entries.end());
		check(map);
	}

	SECTION("elements of an ordinary range are copied, elements behind a move iterator are moved")
	{
		std::vector<std::pair<std::string, std::string>> source{ { "a", "1" }, { "b", "2" } };
		flat_map<std::string, std::string> map(source.begin(), source.end());
		map.insert_sorted(source.begin(), source.end());
		CHECK((source == std::vector<std::pair<std::string, std::string>>{ { "a", "1" }, { "b", "2" } }));

		std::vector<std::pair<int, counted_move>> movable;
		movable.emplace_back(1, counted_move(10));
		flat_map<int, counted_move> moved(std::make_move_iterator(movable.begin()), std::make_move_iterator(movable.end()));
		CHECK(moved.at(1).value == 10);
	}
}

TEST_CASE("flat containers keep their reserved capacity when a merge interleaves entries", "[flat-map][flat-set]")
{
	flat_map<int, int> map{ { 1, 10 }, { 5, 50 } };
	flat_set<int> set{ 1, 5 };
	map.reserve(100);
	set.reserve(100);

	map.merge({ { 3, 30 } });
	set.merge({ 3 });
	CHECK((map.keys() == std::vector<int>{ 1, 3, 5 }));
	CHECK((map.values() == std::vector<int>{ 10, 30, 50 }));
	CHECK((set.keys() == std::vector<int>{ 1, 3, 5 }));
	CHECK(map.keys().capacity() >= 100);
	CHECK(map.values().capacity() >= 100);
	CHECK(set.keys().capacity() >= 100);

	// A batch and a sorted range end in the same merge
	const std::vector<std::pair<int, int>> entries{ { 2, 20 }, { 4, 40 } };
	const std::vector<int> keys{ 2, 4 };
	map.insert(entries.begin(), entries.begin() + 1);
	map.insert_sorted(entries.begin() + 1, entries.end());
	set.insert(keys.begin(), keys.begin() + 1);
	set.insert_sorted(keys.begin() + 1, keys.end());
	CHECK((map.keys() == std::vector<int>{ 1, 2, 3, 4, 5 }));
	CHECK((set.keys() == std::vector<int>{ 1, 2, 3, 4, 5 }));
	CHECK(map.keys().capacity() >= 100);
	CHECK(map.values().capacity() >= 100);
	CHECK(set.keys().capacity() >= 100);
}

TEST_CASE("flat containers don't reallocate for every small range inserted", "[flat-map][flat-set]")
{
	constexpr int range_count = 200;
	constexpr int range_size = 10;

	flat_map<int, int> map;
	flat_set<int> set;
	int map_reallocations = 0;
	int set_reallocations = 0;
	for (int range = 0; range < range_count; ++range) {
		const auto keys = std::views::iota(range * range_size, (range + 1) * range_size);
		const auto entries = keys | std::views::transform([](int key) { return std::pair<int, int>(key, key); });
		const auto map_capacity = map.keys().capacity();
		const auto set_capacity = set.keys().capacity();

		map.insert(entries.begin(), entries.end());
		set.insert(keys.begin(), keys.end());
		map_reallocations += map.keys().capacity() != map_capacity ? 1 : 0;
		set_reallocations += set.keys().capacity() != set_capacity ? 1 : 0;
	}

	CHECK(map.size() == size_t{ range_count * range_size });
	CHECK(set.size() == size_t{ range_count * range_size });
	// Growing by half reaches 2000 entries in 14 allocations
	CHECK(map_reallocations <= 20);
	CHECK(set_reallocations <= 20);
}

TEST_CASE("a comparator without state takes no space in the flat containers", "[flat-map][flat-set]")
{
	static_assert(sizeof(flat_map<int, int>) == 2 * sizeof(std::vector<int>) + sizeof(size_t));
	static_assert(sizeof(flat_set<int>) == sizeof(std::vector<int>) + sizeof(size_t));

	// The comparator shares its address with another member, which copying and swapping it must not overwrite
	flat_map<int, int> map{ { 1, 10 }, { 2, 20 } };
	flat_map<int, int> other_map{ { 3, 30 } };
	map.swap(other_map);
	CHECK((map.keys() == std::vector<int>{ 3 }));
	CHECK((other_map.values() == std::vector<int>{ 10, 20 }));
	map = other_map;
	CHECK(map == other_map);

	flat_set<int> set{ 1, 2 };
	flat_set<int> other_set{ 3 };
	set.swap(other_set);
	CHECK((set.keys() == std::vector<int>{ 3 }));
	CHECK((other_set.keys() == std::vector<int>{ 1, 2 }));
	set = other_set;
	CHECK(set == other_set);
}

TEST_CASE("flat containers accept a key in braces", "[flat-map][flat-set]")
{
	using pair_key = std::pair<int, int>;

	SECTION("flat_map")
	{
		flat_map<pair_key, std::string> map;
		CHECK(map.try_emplace({ 1, 2 }, "a").second);
		CHECK(map.insert_or_assign({ 0, 1 }, "b").second);
		CHECK(map.append_sorted_unique({ 3, 0 }, "c"));
		map.begin_batch();
		map.append_unsorted({ 2, 2 }, "d");
		map.end_batch();
		CHECK((map.keys() == std::vector<pair_key>{ { 0, 1 }, { 1, 2 }, { 2, 2 }, { 3, 0 } }));

		const auto& const_map = map;
		CHECK(map.contains({ 1, 2 }));
		CHECK_FALSE(map.contains({ 2, 1 }));
		CHECK(map.count({ 1, 2 }) == 1);
		CHECK(map.at({ 1, 2 }) == "a");
		CHECK(const_map.at({ 1, 2 }) == "a");
		CHECK(map.find({ 1, 2 }) == map.begin() + 1);
		CHECK(const_map.find({ 1, 2 }) == const_map.begin() + 1);
		CHECK(map.lower_bound({ 1, 3 }) == map.begin() + 2);
		CHECK(const_map.lower_bound({ 1, 3 }) == const_map.begin() + 2);
		CHECK(map.upper_bound({ 1, 2 }) == map.begin() + 2);
		CHECK(const_map.upper_bound({ 1, 2 }) == const_map.begin() + 2);
		CHECK(map.equal_range({ 1, 2 }).second == map.begin() + 2);
		CHECK(const_map.equal_range({ 1, 2 }).second == const_map.begin() + 2);

		// A pointer and an index is what a map iterator consists of, and 0 converts to a pointer
		CHECK(map.erase({ 0, 1 }) == 1);
		CHECK(map.erase({ 0, 1 }) == 0);
		CHECK(map.erase({ 1, 2 }) == 1);
		CHECK((map.keys() == std::vector<pair_key>{ { 2, 2 }, { 3, 0 } }));
	}

	SECTION("flat_set")
	{
		flat_set<pair_key> set;
		CHECK(set.insert({ 1, 2 }).second);
		CHECK(set.append_sorted_unique({ 3, 0 }));
		set.begin_batch();
		set.append_unsorted({ 2, 2 });
		set.end_batch();
		CHECK((set.keys() == std::vector<pair_key>{ { 1, 2 }, { 2, 2 }, { 3, 0 } }));

		CHECK(set.contains({ 1, 2 }));
		CHECK(set.count({ 2, 1 }) == 0);
		CHECK(set.find({ 2, 2 }) == set.begin() + 1);
		CHECK(set.lower_bound({ 1, 3 }) == set.begin() + 1);
		CHECK(set.upper_bound({ 1, 2 }) == set.begin() + 1);
		CHECK(set.equal_range({ 1, 2 }).second == set.begin() + 1);
		CHECK(set.erase({ 1, 2 }) == 1);
		CHECK(set.size() == 2);
	}

	SECTION("braces that also fit a list of keys are a list, as in std::set")
	{
		flat_set<std::string> strings;
		strings.insert({ "b", "a" });
		CHECK((strings.keys() == std::vector<std::string>{ "a", "b" }));

		flat_set<int> numbers;
		numbers.insert({ 5 });
		numbers.insert({});
		CHECK((numbers.keys() == std::vector<int>{ 5 }));
	}
}

namespace {

	// How many of the three take two such arguments: insert(), insert_sorted() and the constructor
	template <typename Container, typename Argument>
	constexpr int range_function_count = (requires(Container& container, Argument first, Argument last) { container.insert(first, last); } ? 1 : 0)
		+ (requires(Container& container, Argument first, Argument last) { container.insert_sorted(first, last); } ? 1 : 0)
		+ (std::is_constructible_v<Container, Argument, Argument> ? 1 : 0);

}

TEST_CASE("flat containers take only iterators as a range", "[flat-map][flat-set]")
{
	// Two integers would select the count and value constructor of std::vector
	static_assert(range_function_count<flat_set<int>, int> == 0);
	static_assert(range_function_count<flat_map<int, int>, int> == 0);
	static_assert(range_function_count<flat_set<int>, const int*> == 3);
	static_assert(range_function_count<flat_set<int>, std::istream_iterator<int>> == 3);
	static_assert(range_function_count<flat_map<int, int>, std::map<int, int>::const_iterator> == 3);
	static_assert(range_function_count<flat_map<int, int>, flat_map<int, int>::iterator> == 3);

	std::istringstream input("3 1 2");
	const flat_set<int> set{ std::istream_iterator<int>(input), std::istream_iterator<int>() };
	CHECK((set.keys() == std::vector<int>{ 1, 2, 3 }));
}

namespace {

	struct map_tree_node
	{
		int value = 0;
		flat_map<int, map_tree_node> children;
	};

	struct set_tree_node;

	struct set_tree_node_less
	{
		bool operator()(const set_tree_node& left, const set_tree_node& right) const;
	};

	struct set_tree_node
	{
		int value = 0;
		flat_set<set_tree_node, set_tree_node_less> children;
	};

	bool set_tree_node_less::operator()(const set_tree_node& left, const set_tree_node& right) const { return left.value < right.value; }

}

TEST_CASE("flat containers can be members of the type they hold", "[flat-map][flat-set]")
{
	map_tree_node map_root;
	map_root.children[2].children[1].value = 5;
	map_root.children[1].value = 3;
	const auto map_copy = map_root;
	CHECK(map_copy.children.at(2).children.at(1).value == 5);
	CHECK(erase_if(map_root.children, [](const auto& entry) { return entry.second.value == 3; }) == 1);

	set_tree_node set_root;
	set_root.children.insert(set_tree_node{ .value = 2, .children = {} });
	set_root.children.insert(set_tree_node{ .value = 1, .children = set_root.children });
	CHECK(set_root.children.front().children.front().value == 2);
}

namespace functions_named_as_in_flat_map {

	struct key
	{
		int value;
	};

	struct less
	{
		bool operator()(const key& left, const key& right) const { return left.value < right.value; }
	};

	template <typename Compare, typename Left, typename Right>
	bool ordered_before(const Compare&, const Left&, const Right&) = delete;
	template <typename Vector>
	size_t capacity_for_append(const Vector&, typename Vector::size_type) = delete;
	template <typename T>
	void merge_in_place(std::vector<T>&, std::vector<T>&, const std::vector<FlatContainerInternal::insertion>&) = delete;
	template <typename T>
	void merge_into(std::vector<T>&, std::vector<T>&, std::vector<T>&, const std::vector<FlatContainerInternal::insertion>&) = delete;
	template <typename Key, typename Compare>
	bool sorted_and_unique(const std::vector<Key>&, const Compare&) = delete;
	template <typename Entry, typename Member, typename T>
	void forward_member(T&&) = delete;
	template <typename T>
	void found_by_argument(const T&);

}

template <typename T>
concept lookup_reaches_key_namespace = requires(const T& argument) { found_by_argument(argument); };

TEST_CASE("flat containers never call functions from the namespace of the key", "[flat-map][flat-set]")
{
	using namespace functions_named_as_in_flat_map;

	const std::vector<key> keys{ { 2 }, { 1 } };
	flat_set<key, functions_named_as_in_flat_map::less> set;
	set.insert(keys.begin(), keys.end());
	set.merge(flat_set<key, functions_named_as_in_flat_map::less>{ key{ 3 } });
	CHECK(set.size() == 3);
	CHECK(set.upper_bound(key{ 2 })->value == 3);

	const std::vector<std::pair<key, int>> entries{ { key{ 2 }, 20 }, { key{ 1 }, 10 } };
	flat_map<key, int, functions_named_as_in_flat_map::less> map(entries.begin(), entries.end());
	map.insert_sorted(entries.begin(), entries.begin() + 1);
	CHECK(map.size() == 2);

	// Or an operator there could replace those of the iterators
	static_assert(lookup_reaches_key_namespace<key>);
	static_assert(!lookup_reaches_key_namespace<decltype(map)::iterator> && !lookup_reaches_key_namespace<decltype(map)::const_iterator>);
}

TEST_CASE("erase_if() takes a predicate that can't be copied or moved", "[flat-map][flat-set]")
{
	struct pinned_predicate
	{
		explicit pinned_predicate(int limit): limit(limit) {}
		pinned_predicate(const pinned_predicate&) = delete;
		bool operator()(int key) const { return key < limit; }
		bool operator()(const flat_map<int, int>::const_reference& entry) const { return entry.first < limit; }

		int limit;
	};

	flat_set<int> set{ 1, 2, 3 };
	CHECK(erase_if(set, pinned_predicate(3)) == 2);
	flat_map<int, int> map{ { 1, 1 }, { 2, 2 }, { 3, 3 } };
	CHECK(erase_if(map, pinned_predicate(3)) == 2);
}

TEST_CASE("member functions of the flat containers can be passed as pointers", "[flat-map][flat-set]")
{
	flat_map<int, int> map{ { 1, 10 }, { 2, 20 } };
	CHECK(std::invoke(&flat_map<int, int>::size, map) == 2);
	void (flat_map<int, int>::*const clear)() = &flat_map<int, int>::clear;
	(map.*clear)();
	CHECK(map.empty());

	std::vector<flat_set<int>> sets{ { 1, 2, 3 }, {}, { 1 } };
	std::ranges::sort(sets, {}, &flat_set<int>::size);
	CHECK(sets.front().empty());
	CHECK(sets.back().size() == 3);
}

TEST_CASE("flat containers merge any two sets of keys with and without spare capacity", "[flat-map][flat-set]")
{
	// A container that is much larger than what is merged into it takes another path: here, one with other entries in front or behind
	const int other_entries = GENERATE(0, -64, 64);
	const int key_count = other_entries == 0 ? 6 : 4;
	CAPTURE(other_entries);

	std::vector<int> other_keys;
	for (int index = 0; index < std::abs(other_entries); ++index)
		other_keys.push_back(other_entries < 0 ? index - 1000 : index + 1000);

	// Bit k of a pattern: key k is present. The value tells which side an entry comes from.
	const auto make_keys = [&](unsigned pattern) {
		std::vector<int> keys;
		for (int key = 0; key < key_count; ++key) {
			if (((pattern >> key) & 1u) != 0)
				keys.push_back(key);
		}
		return keys;
	};
	const auto make_keys_with_others = [&](unsigned pattern) {
		auto keys = make_keys(pattern);
		keys.insert(other_entries < 0 ? keys.begin() : keys.end(), other_keys.begin(), other_keys.end());
		return keys;
	};

	int wrong_results = 0;
	int reallocations = 0;
	for (unsigned existing_pattern = 0; existing_pattern < (1u << key_count); ++existing_pattern) {
		for (unsigned incoming_pattern = 0; incoming_pattern < (1u << key_count); ++incoming_pattern) {
			const auto existing_keys = make_keys_with_others(existing_pattern);
			const auto incoming_keys = make_keys(incoming_pattern);
			const auto expected_keys = make_keys_with_others(existing_pattern | incoming_pattern);
			std::vector<std::string> expected_values;
			std::vector<bool> expected_flags;
			for (const int key : expected_keys) {
				const bool was_here = key < 0 || key >= key_count || ((existing_pattern >> key) & 1u) != 0;
				expected_values.push_back((was_here ? "existing " : "incoming ") + std::to_string(key));
				expected_flags.push_back(was_here);
			}

			for (const bool spare_capacity : { false, true }) {
				std::vector<std::string> existing_values;
				for (const int key : existing_keys)
					existing_values.push_back("existing " + std::to_string(key));
				flat_map<int, std::string> map(sorted_unique, existing_keys, std::move(existing_values));
				flat_map<int, bool> flag_map(sorted_unique, existing_keys, std::vector<bool>(existing_keys.size(), true));
				flat_set<int> set(sorted_unique, existing_keys);
				if (spare_capacity) {
					map.reserve(existing_keys.size() + key_count);
					flag_map.reserve(existing_keys.size() + key_count);
					set.reserve(existing_keys.size() + key_count);
				}
				flat_map<int, std::string> incoming_map;
				flat_map<int, bool> incoming_flags;
				for (const int key : incoming_keys) {
					incoming_map.try_emplace(key, "incoming " + std::to_string(key));
					incoming_flags.try_emplace(key, false);
				}

				const auto* const storage = map.keys().data();
				map.merge(std::move(incoming_map));
				flag_map.merge(std::move(incoming_flags));
				set.insert_sorted(incoming_keys.begin(), incoming_keys.end());

				wrong_results += map.keys() == expected_keys && map.values() == expected_values ? 0 : 1;
				wrong_results += flag_map.keys() == expected_keys && flag_map.values() == expected_flags ? 0 : 1;
				wrong_results += set.keys() == expected_keys ? 0 : 1;
				reallocations += map.keys().data() != storage ? 1 : 0;
				if (spare_capacity && other_entries != 0)
					REQUIRE(map.keys().data() == storage);
			}
		}
	}
	CHECK(wrong_results == 0);
	CHECK(reallocations > 0); // Without spare capacity
}

TEST_CASE("flat containers merge random batches as std::map does", "[flat-map][flat-set]")
{
	uint32_t random = 1;
	const auto next_random = [&random](uint32_t limit) {
		random = random * 1664525u + 1013904223u;
		return static_cast<int>((random >> 8) % limit);
	};

	for (int round = 0; round < 200; ++round) {
		CAPTURE(round);
		flat_map<int, int> map;
		std::map<int, int> expected;
		// Batches from one entry to several times the size of the map, with duplicates in them
		for (int batch = 0; batch < 6; ++batch) {
			std::vector<std::pair<int, int>> entries(static_cast<size_t>(1 + next_random(batch % 2 == 0 ? 120 : 8)));
			for (auto& entry : entries)
				entry = { next_random(500), next_random(1'000'000) };
			map.insert(entries.begin(), entries.end());
			expected.insert(entries.begin(), entries.end());
		}
		REQUIRE(std::equal(map.begin(), map.end(), expected.begin(), expected.end(), [](const auto& left, const auto& right) { return left.first == right.first && left.second == right.second; }));
	}
}

TEST_CASE("a failed move of a new entry that goes in front of all others leaves the flat container unchanged", "[flat-map][flat-set]")
{
	struct failure {};

	// The move of a negative value throws
	struct fragile
	{
		explicit fragile(int value): value(value) {}
		fragile(fragile&& other): value(other.value < 0 ? throw failure{} : other.value) {}
		fragile& operator=(fragile&& other) { value = other.value < 0 ? throw failure{} : other.value; return *this; }
		auto operator<=>(const fragile&) const = default;

		int value;
	};

	const auto make_vector = [](size_t capacity, const std::vector<int>& values) {
		std::vector<fragile> vector;
		vector.reserve(capacity);
		for (const int value : values)
			vector.emplace_back(value);
		return vector;
	};

	// Few and many new entries per existing one are merged differently
	const size_t existing_count = GENERATE(2u, 40u);
	const bool spare_capacity = GENERATE(true, false);
	CAPTURE(existing_count, spare_capacity);
	const size_t capacity = existing_count + (spare_capacity ? 2 : 0);
	std::vector<int> keys;
	for (size_t index = 0; index < existing_count; ++index)
		keys.push_back(static_cast<int>(index) * 2 + 1);

	flat_set<fragile> set(sorted_unique, make_vector(capacity, keys));
	CHECK_THROWS_AS(set.merge(flat_set<fragile>(sorted_unique, make_vector(2, { -1, 2 }))), failure);
	REQUIRE(set.size() == existing_count);
	CHECK(set.front().value == 1);
	CHECK(set.back().value == keys.back());

	flat_map<int, fragile> map(sorted_unique, keys, make_vector(capacity, keys));
	map.reserve(capacity);
	CHECK_THROWS_AS(map.merge(flat_map<int, fragile>(sorted_unique, { 0, 2 }, make_vector(2, { -1, 20 }))), failure);
	REQUIRE(map.size() == existing_count);
	CHECK(map.at(1).value == 1);
	CHECK(map.at(keys.back()).value == keys.back());
}

TEST_CASE("merging a few keys into a large flat container leaves the entries in front of them alone", "[flat-map][flat-set]")
{
	std::vector<counted_key> keys;
	std::vector<counted_move> values;
	for (int key = 0; key < 1000; ++key) {
		keys.push_back({ key * 2 });
		values.emplace_back(key);
	}
	flat_map<counted_key, counted_move, counted_less> map(sorted_unique, std::move(keys), std::move(values));
	map.reserve(1010);
	const auto* const entry_in_front = &map.keys()[989];

	flat_map<counted_key, counted_move, counted_less> incoming;
	CHECK(incoming.append_sorted_unique(counted_key{ 1980 }, counted_move(-3))); // Here already
	CHECK(incoming.append_sorted_unique(counted_key{ 1981 }, counted_move(-1)));
	CHECK(incoming.append_sorted_unique(counted_key{ 1985 }, counted_move(-2)));

	counted_less::calls = 0;
	counted_move::moves = 0;
	map.merge(std::move(incoming));
#ifdef NDEBUG
	CHECK(counted_less::calls <= 25); // In a debug build, the asserts compare too
#endif
	CHECK(counted_move::moves == 11); // Nine existing values and the two new ones, once each
	CHECK(&map.keys()[989] == entry_in_front);
	CHECK(map.size() == 1002);
	CHECK(map.keys()[990].value == 1980);
	CHECK(map.keys()[991].value == 1981);
	CHECK(map.values()[990].value == 990);
	CHECK(map.values()[991].value == -1);
	CHECK(map.values()[994].value == -2);
}

namespace {

	// As a query, equivalent to every string that starts with the prefix: one query can match several adjacent keys
	struct string_prefix
	{
		std::string_view prefix;

		[[nodiscard]] friend std::strong_ordering operator<=>(const std::string& text, const string_prefix& query)
		{
			return std::string_view{ text }.substr(0, query.prefix.size()) <=> query.prefix;
		}
	};

	struct small_id
	{
		int value;
		auto operator<=>(const small_id&) const = default;
		// As a query, a number is equivalent to one id
		[[nodiscard]] std::strong_ordering operator<=>(int number) const { return value <=> number; }
	};

	struct small_point
	{
		int x;
		int y;
		auto operator<=>(const small_point&) const = default;
	};

	// As a query, equivalent to every point with this x
	struct point_column
	{
		int x;
		[[nodiscard]] friend std::strong_ordering operator<=>(const small_point& point, const point_column& column) { return point.x <=> column.x; }
	};

	// Trivially copied, and larger than two pointers
	struct wide_id
	{
		uint64_t parts[3];
		auto operator<=>(const wide_id&) const = default;
	};

	[[nodiscard]] std::string padded_key(size_t rank)
	{
		std::string digits = std::to_string(rank);
		return "key-" + std::string(6 - digits.size(), '0') + digits;
	}

	// The keys of odd rank are present. The checks compare with a count over all keys, which shares no code with the searches
	// make_key must give a different key for every rank; to_query turns a key into the lookup argument
	template <typename Set, typename MakeKey, typename ToQuery>
	void check_searches_at_every_size(const MakeKey& make_key, const ToQuery& to_query)
	{
		for (const size_t size : { 0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 100, 1000 }) {
			std::vector<typename Set::key_type> present;
			for (size_t index = 0; index < size; ++index)
				present.push_back(make_key(2 * index + 1));

			const Set set(present.begin(), present.end());
			REQUIRE(set.size() == size);

			for (size_t rank = 0; rank <= 2 * size + 1; ++rank) {
				const typename Set::key_type key = make_key(rank);
				const auto keys_before = std::count_if(set.begin(), set.end(), [&](const auto& stored) { return set.key_comp()(stored, key); });
				const bool is_present = rank % 2 == 1 && rank < 2 * size;
				const auto& query = to_query(key);

				const bool bound_matches = set.lower_bound(query) - set.begin() == keys_before;
				const bool found_matches = is_present ? set.find(query) - set.begin() == keys_before : set.find(query) == set.end();
				// Not one CHECK per lookup: that is about 9'000 assertions for every key type
				if (!bound_matches || !found_matches || set.contains(query) != is_present) {
					CAPTURE(size, rank);
					CHECK(bound_matches);
					CHECK(found_matches);
					CHECK(set.contains(query) == is_present);
				}
			}
		}
	}

	template <typename Set, typename MakeKey>
	void check_searches_at_every_size(const MakeKey& make_key)
	{
		check_searches_at_every_size<Set>(make_key, [](const typename Set::key_type& key) -> const typename Set::key_type& { return key; });
	}

} // namespace

TEST_CASE("flat containers pick the search by the comparator and by the types of the key and the argument", "[flat-map][flat-set]")
{
	using namespace FlatContainerInternal;
	struct custom_less
	{
		bool operator()(int left, int right) const { return left < right; }
	};
	enum class color { red, green };

	static_assert(ComparesInRegisters<int, std::less<>, int>);
	static_assert(ComparesInRegisters<unsigned, std::less<>, int>);
	static_assert(ComparesInRegisters<double, std::greater<>, float>);
	static_assert(ComparesInRegisters<color, std::less<color>, color>);
	static_assert(ComparesInRegisters<const int*, std::ranges::less, const int*>);
	static_assert(!ComparesInRegisters<int, custom_less, int>);
	static_assert(!ComparesInRegisters<std::string, std::less<>, std::string>);

	static_assert(ThreeWaySearchWithJumps<std::string, std::less<>, std::string>);
	static_assert(ThreeWaySearchWithJumps<std::string, std::less<>, std::string_view>);
	static_assert(ThreeWaySearchWithJumps<std::string, std::less<>, char[4]>);
	static_assert(ThreeWaySearchWithJumps<std::string, std::greater<std::string>, std::string>);
	static_assert(ThreeWaySearchWithJumps<std::string, std::less<>, string_prefix>);
	static_assert(ThreeWaySearchWithJumps<std::pair<std::string, int>, std::less<>, std::pair<std::string, int>>);
	static_assert(ThreeWaySearchWithJumps<std::string_view, std::less<>, std::string_view>);
	static_assert(ThreeWaySearchWithJumps<std::string_view, std::less<>, std::string>);
	static_assert(ThreeWaySearchWithJumps<std::array<char, 16>, std::less<>, std::array<char, 16>>);
	static_assert(ThreeWaySearchWithJumps<std::array<char, 64>, std::less<>, std::array<char, 64>>);
	static_assert(!ThreeWaySearchWithJumps<std::string, std::less<>, int>);
	static_assert(!ThreeWaySearchWithJumps<std::string, first_member_less, std::string>);

	static_assert(ThreeWaySearchWithoutJumps<small_id, std::less<>, small_id>);
	static_assert(ThreeWaySearchWithoutJumps<small_id, std::greater<small_id>, small_id>);
	static_assert(ThreeWaySearchWithoutJumps<small_id, std::less<>, int>);
	static_assert(ThreeWaySearchWithoutJumps<small_point, std::ranges::less, small_point>);
	static_assert(ThreeWaySearchWithoutJumps<small_point, std::less<>, point_column>);
	static_assert(ThreeWaySearchWithoutJumps<std::pair<int, int>, std::less<>, std::pair<int, int>>);

	// Small keys that are not copied trivially: only if they are known to compare quickly
	struct shared_text
	{
		std::shared_ptr<const std::string> text;
		std::strong_ordering operator<=>(const shared_text& other) const { return *text <=> *other.text; }
		bool operator==(const shared_text& other) const { return *text == *other.text; }
	};
	static_assert(sizeof(shared_text) <= 2 * sizeof(void*));
	// Compares with nullptr, as a smart pointer does: by a conversion to const char*
	struct text_from_literal : shared_text
	{
		text_from_literal(const char* characters) : shared_text{ std::make_shared<const std::string>(characters) } {}
		std::strong_ordering operator<=>(const text_from_literal& other) const { return *text <=> *other.text; }
		bool operator==(const text_from_literal& other) const { return *text == *other.text; }
	};
	static_assert(requires(const text_from_literal& key) { key == nullptr; });
	static_assert(ThreeWaySearchWithJumps<text_from_literal, std::less<>, text_from_literal>);
	static_assert(ThreeWaySearchWithJumps<shared_text, std::less<>, shared_text>);
	static_assert(ThreeWaySearchWithJumps<std::tuple<shared_text>, std::less<>, std::tuple<shared_text>>);
	static_assert(ThreeWaySearchWithoutJumps<std::tuple<std::unique_ptr<int>>, std::less<>, std::tuple<std::unique_ptr<int>>>);
	static_assert(ThreeWaySearchWithoutJumps<std::shared_ptr<int>, std::less<>, std::shared_ptr<int>>);
	static_assert(ThreeWaySearchWithoutJumps<std::unique_ptr<int>, std::greater<>, std::unique_ptr<int>>);
	static_assert(ThreeWaySearchWithoutJumps<std::tuple<int, int>, std::less<>, std::tuple<int, int>>);
	static_assert(!ThreeWaySearchWithJumps<std::shared_ptr<int>, std::less<>, std::shared_ptr<int>>);
	static_assert(!ThreeWaySearchWithoutJumps<std::string_view, std::less<>, std::string_view>);
	static_assert(!ThreeWaySearchWithoutJumps<std::pair<int, int>, first_member_less, std::pair<int, int>>);

	// std::ranges::less does not take these arguments, though <=> does
	static_assert(!ThreeWayReplacesComparator<small_point, std::ranges::less, point_column>);
	static_assert(!ThreeWayReplacesComparator<std::string, std::ranges::less, string_prefix>);

	// By the comparator: large keys, partial orderings, and scalar keys with any argument
	static_assert(!ThreeWaySearchWithJumps<wide_id, std::less<>, wide_id> && !ThreeWaySearchWithoutJumps<wide_id, std::less<>, wide_id>);
	using partially_ordered = std::pair<double, int>;
	static_assert(!ThreeWaySearchWithJumps<partially_ordered, std::less<>, partially_ordered> && !ThreeWaySearchWithoutJumps<partially_ordered, std::less<>, partially_ordered>);
	static_assert(!ThreeWaySearchWithJumps<int, std::less<>, int> && !ThreeWaySearchWithoutJumps<int, std::less<>, int>);
	static_assert(!ThreeWaySearchWithJumps<int, std::less<>, small_id> && !ThreeWaySearchWithoutJumps<int, std::less<>, small_id>);
	static_assert(!ThreeWaySearchWithJumps<const char*, std::less<>, char[4]> && !ThreeWaySearchWithoutJumps<const char*, std::less<>, char[4]>);
}

TEST_CASE("flat containers search by the comparator when <=> returns a type of its own", "[flat-map][flat-set]")
{
	// Converts to a standard ordering, but can't be compared with 0 as one
	struct custom_ordering
	{
		int difference;
		operator std::weak_ordering() const { return difference <=> 0; }
	};
	struct key
	{
		int value;
		custom_ordering operator<=>(const key& other) const { return { value - other.value }; }
		bool operator<(const key& other) const { return value < other.value; }
	};
	static_assert(!FlatContainerInternal::ThreeWayReplacesComparator<key, std::less<>, key>);

	flat_set<key> set{ key{ 3 }, key{ 1 } };
	CHECK(set.contains(key{ 1 }));
	CHECK_FALSE(set.contains(key{ 2 }));
	CHECK(set.insert(key{ 2 }).second);
	CHECK(set.find(key{ 3 }) == set.begin() + 2);
}

TEST_CASE("flat container searches find every key and every place at every size", "[flat-map][flat-set]")
{
	SECTION("integers")
	{
		check_searches_at_every_size<flat_set<int>>([](size_t rank) { return static_cast<int>(rank) * 3 - 700; });
		check_searches_at_every_size<flat_set<int, std::greater<>>>([](size_t rank) { return static_cast<int>(rank) * 3 - 700; });
		check_searches_at_every_size<flat_set<uint64_t, std::less<uint64_t>>>([](size_t rank) { return uint64_t{ rank } << 40; });
		// A signed argument for unsigned keys, and the reverse
		check_searches_at_every_size<flat_set<unsigned>>([](size_t rank) { return static_cast<unsigned>(rank); }, [](unsigned key) { return static_cast<int>(key); });
		check_searches_at_every_size<flat_set<int>>([](size_t rank) { return static_cast<int>(rank); }, [](int key) { return static_cast<size_t>(key); });
	}

	SECTION("other scalars")
	{
		enum class level : int {};
		static const std::vector<int> targets(2002);

		check_searches_at_every_size<flat_set<double>>([](size_t rank) { return static_cast<double>(rank) * 0.25 - 100.0; });
		check_searches_at_every_size<flat_set<level>>([](size_t rank) { return static_cast<level>(rank); });
		check_searches_at_every_size<flat_set<const int*>>([](size_t rank) { return targets.data() + rank; });
		check_searches_at_every_size<flat_set<const int*, std::greater<>>>([](size_t rank) { return targets.data() + rank; });
	}

	SECTION("strings")
	{
		check_searches_at_every_size<flat_set<std::string>>(padded_key);
		check_searches_at_every_size<flat_set<std::string, std::greater<>>>(padded_key);
		check_searches_at_every_size<flat_set<std::string, std::less<std::string>>>(padded_key);
		check_searches_at_every_size<flat_set<std::string, std::ranges::greater>>(padded_key);
	}

	SECTION("strings, with an argument of another type")
	{
		check_searches_at_every_size<flat_set<std::string>>(padded_key, [](const std::string& key) { return std::string_view{ key }; });
		check_searches_at_every_size<flat_set<std::string>>(padded_key, [](const std::string& key) { return key.c_str(); });
		check_searches_at_every_size<flat_set<std::string, std::greater<>>>(padded_key, [](const std::string& key) { return std::string_view{ key }; });
	}

	SECTION("small classes")
	{
		const auto make_id = [](size_t rank) { return small_id{ static_cast<int>(rank) * 3 - 700 }; };
		check_searches_at_every_size<flat_set<small_id>>(make_id);
		check_searches_at_every_size<flat_set<small_id, std::greater<>>>(make_id);
		check_searches_at_every_size<flat_set<small_id, std::less<small_id>>>(make_id);
		check_searches_at_every_size<flat_set<small_id>>(make_id, [](const small_id& key) { return key.value; });
		check_searches_at_every_size<flat_set<small_id, std::greater<>>>(make_id, [](const small_id& key) { return key.value; });

		// Keys that differ in the second member only, and in both
		check_searches_at_every_size<flat_set<small_point>>([](size_t rank) { return small_point{ static_cast<int>(rank / 3) - 100, static_cast<int>(rank % 3) }; });
		check_searches_at_every_size<flat_set<std::pair<int, int>, std::ranges::greater>>([](size_t rank) { return std::pair{ static_cast<int>(rank / 3), static_cast<int>(rank % 3) }; });

		check_searches_at_every_size<flat_set<std::tuple<int, int>>>([](size_t rank) { return std::tuple{ static_cast<int>(rank / 3), static_cast<int>(rank % 3) }; });

		static const auto numbers = std::make_shared<std::vector<int>>(2002);
		const auto make_pointer = [](size_t rank) { return std::shared_ptr<int>(numbers, numbers->data() + rank); };
		check_searches_at_every_size<flat_set<std::shared_ptr<int>>>(make_pointer);
		check_searches_at_every_size<flat_set<std::shared_ptr<int>, std::greater<>>>(make_pointer);
	}

	SECTION("ranges that are copied trivially")
	{
		static const std::vector<std::string> texts = [] {
			std::vector<std::string> keys;
			for (size_t rank = 0; rank <= 2001; ++rank)
				keys.push_back(padded_key(rank));
			return keys;
		}();
		const auto make_view = [](size_t rank) { return std::string_view{ texts[rank] }; };
		check_searches_at_every_size<flat_set<std::string_view>>(make_view);
		check_searches_at_every_size<flat_set<std::string_view, std::greater<>>>(make_view);
		check_searches_at_every_size<flat_set<std::string_view>>(make_view, [](std::string_view key) { return std::string{ key }; });
		check_searches_at_every_size<flat_set<std::array<char, 16>>>([](size_t rank) {
			std::array<char, 16> key{};
			std::ranges::copy(texts[rank], key.begin());
			return key;
		});
	}

	SECTION("large keys that are copied trivially")
	{
		check_searches_at_every_size<flat_set<wide_id>>([](size_t rank) { return wide_id{ { rank / 9, rank / 3 % 3, rank % 3 } }; });
	}

	SECTION("keys that <=> orders only partially")
	{
		using key = std::pair<double, int>;
		check_searches_at_every_size<flat_set<key>>([](size_t rank) { return key{ static_cast<double>(rank / 3), static_cast<int>(rank % 3) }; });
	}
}

TEST_CASE("flat containers insert single string keys at their places", "[flat-map][flat-set]")
{
	// 37 is coprime to 1000, so every rank comes up once, in no order
	const auto scattered_rank = [](size_t index) { return index * 37 % 1000; };

	flat_map<std::string, size_t> map;
	flat_set<std::string> set;
	flat_set<std::string, std::greater<>> descending_set;
	for (size_t index = 0; index < 1000; ++index) {
		const size_t rank = scattered_rank(index);
		const std::string key = padded_key(rank);
		// Every other key as an argument of another type
		if (index % 2 == 0) {
			REQUIRE(map.try_emplace(key, rank).second);
			REQUIRE(set.insert(key).second);
		} else {
			REQUIRE(map.try_emplace(std::string_view{ key }, rank).second);
			REQUIRE(set.insert(std::string_view{ key }).second);
		}
		REQUIRE(descending_set.insert(key).second);
	}

	CHECK(map.size() == 1000);
	CHECK(std::is_sorted(map.keys().begin(), map.keys().end()));
	CHECK(std::is_sorted(set.begin(), set.end()));
	CHECK(std::is_sorted(descending_set.begin(), descending_set.end(), std::greater<>{}));

	for (size_t rank = 0; rank < 1000; ++rank) {
		const std::string key = padded_key(rank);
		const auto [position, inserted] = map.try_emplace(key, size_t{ 0 });
		const auto [view_position, view_inserted] = map.try_emplace(std::string_view{ key }, size_t{ 0 });
		if (inserted || view_inserted || position != map.begin() + static_cast<std::ptrdiff_t>(rank) || view_position != position || position->second != rank) {
			CAPTURE(rank);
			FAIL_CHECK("an existing key was inserted again, or found at another place");
		}

		if (set.insert(key).second || set.insert(std::string_view{ key }).second || descending_set.insert(key).second) {
			CAPTURE(rank);
			FAIL_CHECK("an existing key was inserted again");
		}
	}

	CHECK(map.size() == 1000);
	CHECK(set.size() == 1000);
	CHECK(descending_set.size() == 1000);
}

TEST_CASE("flat containers insert single small class keys at their places", "[flat-map][flat-set]")
{
	// 37 is coprime to 1000, so every rank comes up once, in no order
	const auto scattered_point = [](size_t index) {
		const int rank = static_cast<int>(index * 37 % 1000);
		return small_point{ rank / 10, rank % 10 };
	};

	flat_map<small_point, size_t> map;
	flat_set<small_point, std::greater<>> descending_set;
	for (size_t index = 0; index < 1000; ++index) {
		REQUIRE(map.try_emplace(scattered_point(index), index).second);
		REQUIRE(descending_set.insert(scattered_point(index)).second);
	}
	CHECK(std::ranges::is_sorted(map.keys()));
	CHECK(std::ranges::is_sorted(descending_set, std::greater<>{}));

	for (size_t index = 0; index < 1000; ++index) {
		REQUIRE(map.at(scattered_point(index)) == index);
		REQUIRE_FALSE(map.try_emplace(scattered_point(index), size_t{ 0 }).second);
		REQUIRE_FALSE(descending_set.insert(scattered_point(index)).second);
	}
	CHECK(map.size() == 1000);
	CHECK(descending_set.size() == 1000);
}

TEST_CASE("flat containers find the first of several keys that a <=> argument matches", "[flat-map][flat-set]")
{
	const flat_set<std::string> set{ "a1", "a2", "b1", "b2", "b3", "b4", "b5", "c1" };
	CHECK(set.find(string_prefix{ "b" }) == set.begin() + 2);
	CHECK(set.find(string_prefix{ "a" }) == set.begin());
	CHECK(set.find(string_prefix{ "c" }) == set.begin() + 7);
	CHECK(set.find(string_prefix{ "b3" }) == set.begin() + 4);
	CHECK(set.find(string_prefix{ "d" }) == set.end());
	CHECK(set.find(string_prefix{ "" }) == set.begin());
	CHECK(set.contains(string_prefix{ "b" }));
	CHECK_FALSE(set.contains(string_prefix{ "b6" }));
	CHECK(set.count(string_prefix{ "b" }) == 5);
	CHECK(set.lower_bound(string_prefix{ "b" }) == set.begin() + 2);
	CHECK(set.upper_bound(string_prefix{ "b" }) == set.begin() + 7);

	const flat_set<std::string, std::greater<>> descending_set{ "a1", "a2", "b1", "b2", "b3", "c1" };
	CHECK(descending_set.find(string_prefix{ "b" }) == descending_set.begin() + 1);
	CHECK(descending_set.find(string_prefix{ "a" }) == descending_set.begin() + 4);
	CHECK(descending_set.count(string_prefix{ "b" }) == 3);

	flat_map<std::string, int> map{ { "a1", 1 }, { "b1", 2 }, { "b2", 3 }, { "c1", 4 } };
	CHECK(map.find(string_prefix{ "b" }) == map.begin() + 1);
	CHECK(map.at(string_prefix{ "b" }) == 2);
	CHECK(map.erase(string_prefix{ "b" }) == 2);
	CHECK((map.keys() == std::vector<std::string>{ "a1", "c1" }));

	// Every position and length of the matching keys, for the search that compares nothing after its loop
	for (int size = 0; size <= 12; ++size) {
		for (int first = 0; first <= size; ++first) {
			for (int last = first; last <= size; ++last) {
				flat_set<small_point> points;
				flat_set<small_point, std::greater<>> descending_points;
				for (int index = 0; index < size; ++index) {
					points.insert(small_point{ index < first ? 1 : index < last ? 2 : 3, index });
					descending_points.insert(small_point{ index < first ? 3 : index < last ? 2 : 1, -index });
				}

				const bool found = points.find(point_column{ 2 }) == (first == last ? points.end() : points.begin() + first);
				const bool found_descending = descending_points.find(point_column{ 2 }) == (first == last ? descending_points.end() : descending_points.begin() + first);
				if (!found || !found_descending) {
					CAPTURE(size, first, last);
					CHECK(found);
					CHECK(found_descending);
				}
			}
		}
	}
}
