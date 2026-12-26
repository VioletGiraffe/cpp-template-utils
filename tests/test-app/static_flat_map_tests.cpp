#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "container/static_flat_map.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace std::string_view_literals;

namespace {

	enum class color { red, green, blue };

	// Searched with <=>
	constexpr auto colors = make_static_flat_map<std::string_view, color>({ { "red", color::red }, { "green", color::green }, { "blue", color::blue } });
	// Searched without a jump on the comparison
	constexpr auto squares = make_static_flat_map<int, int>({ { 3, 9 }, { -2, 4 }, { 5, 25 }, { 1, 1 } });
	constexpr auto primes = make_static_flat_set<int>({ 7, 2, 5, 3 });
	constexpr auto names = make_static_flat_set<std::string_view>({ "b", "c", "a" });

	struct point
	{
		int x;
		int y;
		auto operator<=>(const point&) const = default;
	};

	struct longer_first
	{
		constexpr bool operator()(std::string_view left, std::string_view right) const { return left.size() > right.size(); }
	};

	// The lookups are constant expressions
	static_assert(colors.size() == 3 && !colors.empty());
	static_assert(colors.contains("green"sv) && !colors.contains("pink"sv) && colors.count("red"sv) == 1);
	static_assert(*colors.find_value("blue"sv) == color::blue && colors.find_value("pink"sv) == nullptr);
	static_assert(colors.at("red"sv) == color::red);
	static_assert(colors.find("green"sv)->second == color::green && colors.find("pink"sv) == colors.end());
	static_assert(squares.lower_bound(2).key() == 3 && squares.upper_bound(3).key() == 5);
	static_assert(squares.equal_range(3).second - squares.equal_range(3).first == 1);
	static_assert(squares.front().first == -2 && squares.back().value() == 25);
	static_assert(primes.contains(5) && !primes.contains(4) && *primes.find(7) == 7 && primes.find(4) == primes.end());

	static_assert(std::random_access_iterator<decltype(squares)::const_iterator>);
	static_assert(std::ranges::random_access_range<decltype(squares)>);
	static_assert(std::ranges::random_access_range<decltype(primes)>);
	static_assert(std::is_trivially_destructible_v<decltype(squares)>);

	template <typename Map>
	concept can_change = requires(Map& map) { map.clear(); } || requires(Map& map) { map.begin_batch(); } || requires(Map& map) { map.reserve(1); };
	static_assert(can_change<flat_map<int, int>> && !can_change<std::remove_const_t<decltype(squares)>> && !can_change<std::remove_const_t<decltype(primes)>>);

	template <std::array Keys>
	concept compiles_as_set = requires { typename std::integral_constant<std::size_t, static_flat_set{ Keys }.size()>; };
	static_assert(compiles_as_set<std::array{ 2, 1, 3 }>);
	static_assert(!compiles_as_set<std::array{ 2, 1, 3, 2 }>, "A key is listed twice");

	// Constants that fit a type narrower than int need no cast
	constexpr auto narrow = make_static_flat_map<uint16_t, uint8_t>({ { 0xFFFF, 255 }, { 1, 0 } });
	static_assert(narrow.at(0xFFFF) == 255 && narrow.at(1) == 0);
	template <int Key, int Value>
	concept compiles_as_narrow_map = requires { make_static_flat_map<uint16_t, uint8_t>({ { Key, Value } }); };
	static_assert(compiles_as_narrow_map<0xFFFF, 255>);
	static_assert(!compiles_as_narrow_map<0x10000, 255> && !compiles_as_narrow_map<-1, 255> && !compiles_as_narrow_map<0xFFFF, 256>);

	template <int... KeyAndValue>
	concept compiles_as_entry = requires { typename std::integral_constant<std::size_t, make_static_flat_map<int, int>({ { KeyAndValue... } }).size()>; };
	static_assert(compiles_as_entry<1, 2>);
	static_assert(!compiles_as_entry<1>, "The entry has no value");

	// Built in a function, and returned by a move
	constexpr auto returned = [] {
		auto map = static_flat_map{ std::array{ std::pair{ 2, 20 }, std::pair{ 1, 10 } } };
		return map;
	}();
	static_assert(returned.at(1) == 10);
	static_assert(std::is_move_constructible_v<decltype(primes)> && !std::is_assignable_v<std::remove_const_t<decltype(primes)>&, decltype(primes)>);
	static_assert(!std::is_assignable_v<std::remove_const_t<decltype(squares)>&, std::remove_const_t<decltype(squares)>>);

	constexpr static_flat_map no_entries{ std::array<std::pair<std::string_view, int>, 0>{} };
	static_assert(no_entries.empty() && !no_entries.contains(""sv) && no_entries.find_value("a"sv) == nullptr && no_entries.begin() == no_entries.end());

	// The interface shared with flat_map
	template <typename Map>
	int sum_of_keys_and_values(const Map& map)
	{
		int sum = 0;
		for (const auto& [key, value] : map)
			sum += key + value;
		return sum;
	}

}

TEST_CASE("static_flat_map sorts its entries by key", "[static-flat-map]")
{
	CHECK(std::ranges::equal(squares.keys(), std::array{ -2, 1, 3, 5 }));
	CHECK(std::ranges::equal(squares.values(), std::array{ 4, 1, 9, 25 }));
	CHECK(std::ranges::equal(colors.keys(), std::array{ "blue"sv, "green"sv, "red"sv }));
}

TEST_CASE("static_flat_map finds every key and nothing else", "[static-flat-map]")
{
	for (int key = -10; key <= 10; ++key) {
		const bool present = key == 3 || key == -2 || key == 5 || key == 1;
		CAPTURE(key);
		CHECK(squares.contains(key) == present);
		CHECK((squares.find(key) != squares.end()) == present);
		const int* const value = squares.find_value(key);
		REQUIRE((value != nullptr) == present);
		if (present) {
			CHECK(*value == key * key);
			CHECK(squares.at(key) == key * key);
			CHECK(squares.find(key).value() == key * key);
		} else {
			CHECK_THROWS_AS(squares.at(key), std::out_of_range);
		}
	}

	// Not literals: the search must read these characters
	CHECK(colors.at(std::string{ "gr" } + "een") == color::green);
	CHECK_FALSE(colors.contains(std::string{ "gree" }));
	CHECK_FALSE(colors.contains(std::string{ "greens" }));
	CHECK_FALSE(colors.contains(std::string{}));
}

TEST_CASE("static flat containers of every small size find their keys", "[static-flat-map][static-flat-set]")
{
	const auto check = []<std::size_t N>(std::integral_constant<std::size_t, N>) {
		static constexpr static_flat_map map{ [] {
			std::array<std::pair<int, std::size_t>, N> entries{};
			for (std::size_t i = 0; i < N; ++i)
				entries[i] = { static_cast<int>((N - i) * 2), i }; // Even keys, in descending order
			return entries;
		}() };
		static_assert(map.size() == N);
		for (int key = 0; key <= static_cast<int>(N) * 2 + 1; ++key) {
			const bool present = key != 0 && key % 2 == 0;
			CAPTURE(N, key);
			REQUIRE(map.contains(key) == present);
			if (present)
				REQUIRE(*map.find_value(key) == N - static_cast<std::size_t>(key) / 2);
		}
	};
	[&]<std::size_t... Index>(std::index_sequence<Index...>) {
		(check(std::integral_constant<std::size_t, Index + 1>{}), ...);
	}(std::make_index_sequence<33>{});
}

TEST_CASE("static_flat_map iterates like flat_map", "[static-flat-map]")
{
	const flat_map<int, int> runtime_squares{ { 3, 9 }, { -2, 4 }, { 5, 25 }, { 1, 1 } };
	CHECK(sum_of_keys_and_values(squares) == sum_of_keys_and_values(runtime_squares));
	CHECK(std::ranges::equal(squares, runtime_squares, [](const auto& left, const auto& right) { return left.first == right.first && left.second == right.second; }));

	const std::vector<std::pair<int, int>> reversed(squares.rbegin(), squares.rend());
	CHECK(reversed == std::vector<std::pair<int, int>>{ { 5, 25 }, { 3, 9 }, { 1, 1 }, { -2, 4 } });
	CHECK(squares.begin()[2].first == 3);
	CHECK(squares.end() - squares.begin() == 4);
}

TEST_CASE("static flat containers take a comparator", "[static-flat-map][static-flat-set]")
{
	static constexpr auto descending = make_static_flat_map<int, char>({ { 1, 'a' }, { 9, 'b' }, { 4, 'c' } }, std::greater<>{});
	CHECK(std::ranges::equal(descending.keys(), std::array{ 9, 4, 1 }));
	CHECK(descending.at(4) == 'c');
	CHECK_FALSE(descending.contains(5));

	// Not a standard comparator: keys of one length are the same key
	static constexpr auto by_length = make_static_flat_set<std::string_view>({ "a", "ccc", "bb" }, longer_first{});
	CHECK(by_length.front() == "ccc");
	CHECK(*by_length.find("xx"sv) == "bb");
	CHECK_FALSE(by_length.contains("four"sv));
}

TEST_CASE("static flat containers compare signed and unsigned integers by value", "[static-flat-map][static-flat-set]")
{
	CHECK_FALSE(squares.contains(static_cast<unsigned>(-2)));
	CHECK(squares.contains(3u));
	CHECK(primes.contains(7ull));
}

TEST_CASE("static flat containers accept classes as keys", "[static-flat-map][static-flat-set]")
{
	static constexpr auto points = make_static_flat_map<point, int>({ { { 2, 1 }, 21 }, { { 1, 2 }, 12 }, { { 1, 1 }, 11 } });
	CHECK(points.at({ 1, 2 }) == 12);
	CHECK(points.find_value({ 2, 2 }) == nullptr);

	static constexpr auto point_set = make_static_flat_set<point>({ { 2, 1 }, { 1, 2 } });
	CHECK(point_set.contains({ 1, 2 }));
	CHECK_FALSE(point_set.contains({ 1, 1 }));
}

TEST_CASE("static_flat_set iterates in order and finds its keys", "[static-flat-set]")
{
	CHECK(std::vector<int>(primes.begin(), primes.end()) == std::vector<int>{ 2, 3, 5, 7 });
	CHECK(std::vector<int>(primes.rbegin(), primes.rend()) == std::vector<int>{ 7, 5, 3, 2 });
	CHECK(primes.front() == 2);
	CHECK(primes.back() == 7);
	CHECK(primes.lower_bound(4) == primes.begin() + 2);
	CHECK(primes.upper_bound(5) == primes.begin() + 3);
	const auto [first, last] = primes.equal_range(5);
	CHECK(last - first == 1);

	CHECK(names.contains(std::string{ "b" }));
	CHECK_FALSE(names.contains(std::string{ "d" }));
}

TEST_CASE("static_flat_map holds bool values", "[static-flat-map]")
{
	static constexpr auto flags = make_static_flat_map<int, bool>({ { 2, false }, { 1, true } });
	REQUIRE(flags.find_value(2) != nullptr);
	CHECK_FALSE(*flags.find_value(2));
	CHECK(flags.at(1));
}
