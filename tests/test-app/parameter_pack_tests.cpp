#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "parameter_pack/parameter_pack_helpers.hpp"

#include <limits>
#include <memory>
#include <stdint.h>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

TEST_CASE("pack::type_by_index", "[pack]") {
	static_assert (std::is_same_v<pack::type_by_index<0, int>, int>);

	static_assert (std::is_same_v<pack::type_by_index<0, int, double, std::string, std::string&>, int>);
	static_assert (std::is_same_v<pack::type_by_index<1, int, double, std::string, std::string&>, double>);
	static_assert (std::is_same_v<pack::type_by_index<2, int, double, std::string, std::string&>, std::string>);
	static_assert (!std::is_same_v<pack::type_by_index<2, int, double, std::string, std::string&>, std::string&>);
	static_assert (std::is_same_v<pack::type_by_index<3, int, double, std::string, std::string&>, std::string&>);

	static_assert (std::is_same_v<pack::first_type<class S, int, double, std::string, std::string&>, class S>);

	CHECK(std::is_same_v<pack::type_by_index<3, int, double, std::string, std::string&>, std::string&>);
}

TEST_CASE("pack::index_for_type", "[pack]") {
	static_assert (pack::index_for_type<int, float, int, std::string, std::string&>() == 1);
	static_assert (pack::index_for_type<float, float, int, std::string, std::string&>() == 0);
	static_assert (pack::index_for_type<float, float, int, float, std::string, std::string&>() == 0); // Returning the first occurrence of the type
	static_assert (pack::index_for_type<std::string, float, int, std::string, std::string&>() == 2);
	static_assert (pack::index_for_type<std::string&, float, int, std::string, std::string&>() == 3);
	static_assert (!pack::index_for_type<const std::string&, float, int, std::string, std::string&>());
	static_assert (!pack::index_for_type<const std::string&>());
	static_assert (static_cast<bool>(pack::index_for_type<std::string&, float, int, std::string, std::string&>()));

	CHECK(pack::index_for_type_v<std::string&, float, int, std::string, std::string&> == 3);
}

TEST_CASE("pack::type_count", "[pack]") {
	static_assert (pack::type_count<int, float, int, std::string, std::string&>() == 1);
	static_assert (pack::type_count<std::string, float, std::string, int, std::string, std::string&>() == 2);
	static_assert (pack::type_count<std::string&, float, std::string, int, std::string, std::string&>() == 1);
	static_assert (pack::type_count<std::string&, float, std::string, int, std::string, std::string>() == 0);
	static_assert (pack::type_count<std::string&>() == 0);

	CHECK(pack::type_count<class S, float, std::string, int, std::string, std::string&, int, class S>() == 1);
}

TEST_CASE("pack::for_value", "[pack]") {
	{ // 0 items
		std::vector<int> v;
		pack::for_value([&](auto&& value){
			v.push_back(value);
		});

		CHECK(v.empty());
	}

	{ // 1 item
		std::vector<int> v;
		pack::for_value([&](auto&& value){
			v.push_back(value);
		}, -116);

		CHECK(v.size() == 1);
		CHECK(v[0] == -116);
	}

	{ // More items
		using VariantType = std::variant<float, std::string, int, double>;
		std::vector<VariantType> v;

		pack::for_value([&](auto&& value){
			v.emplace_back(value);
		}, -3.14f, "123", -116, std::numeric_limits<double>::min());

		CHECK(v.size() == 4);
		CHECK(v[0] == VariantType{-3.14f});
		CHECK(v[0] != VariantType{-3.15f});
		CHECK(v[1] == VariantType{std::string{"123"}});
		CHECK(v[2] == VariantType{-116});
		CHECK(v[3] == VariantType{std::numeric_limits<double>::min()});
		CHECK(v[3] != VariantType{0.0});
	}
}

namespace {
	namespace with_own_for_value {
		struct Item {};

		template <typename Functor>
		void for_value(Functor&&, const Item&) = delete;
	}

	template <size_t>
	struct Numbered {};

	template <size_t... I>
	consteval bool lookupWorksInLargePack(std::index_sequence<I...>)
	{
		constexpr size_t last = sizeof...(I) - 1;
		return pack::index_for_type_v<Numbered<last>, Numbered<I>...> == last && pack::type_count<Numbered<last>, Numbered<I>...>() == 1;
	}
}

TEST_CASE("pack::for_value never calls a for_value from the namespace of an argument", "[pack]") {
	int nCalls = 0;
	const with_own_for_value::Item item;
	pack::for_value([&](auto&&) { ++nCalls; }, 1, item);
	CHECK(nCalls == 2);
}

TEST_CASE("pack::for_value forwards its arguments", "[pack]") {
	std::unique_ptr<int> moved;
	pack::for_value([&](std::unique_ptr<int>&& value) { moved = std::move(value); }, std::make_unique<int>(5));
	REQUIRE(moved);
	CHECK(*moved == 5);
}

TEST_CASE("pack::for_type", "[pack]") {
	constexpr auto sizes = []() consteval {
		std::pair<size_t, size_t> result{}; // The number of types, and their sizes as digits in the order of the calls
		pack::for_type<char, int32_t, int16_t>([&]<typename T>() {
			++result.first;
			result.second = result.second * 10 + sizeof(T);
		});
		return result;
	}();
	static_assert(sizes.first == 3);
	static_assert(sizes.second == 142);

	pack::for_type<>([]<typename T>() {});
	SUCCEED();
}

TEST_CASE("pack: type lookup among unusual types", "[pack]") {
	struct Incomplete;
	static_assert(pack::has_type_v<void, int, void>);
	static_assert(pack::has_type_v<Incomplete, void, Incomplete>);
	static_assert(!pack::has_type_v<int, void, const int, int&, int[], int()>);
	static_assert(!pack::has_type_v<int>);
	static_assert(pack::index_for_type_v<int(), void, int[], int()> == 2);
	static_assert(pack::type_count<int[], int[], void, int[]>() == 2);

	// No more than 256: older versions of Clang limit a fold to that many items
	static_assert(lookupWorksInLargePack(std::make_index_sequence<250>{}));
	SUCCEED();
}

TEST_CASE("type_pack", "[pack]") {
	using Pack = type_pack<int, char, int&>;
	static_assert(Pack::type_count == 3);
	static_assert(std::is_same_v<Pack::Type<1>, char>);
	static_assert(Pack::index_of<int&> == 2);
	static_assert(std::is_same_v<Pack::Append<float, int>, type_pack<int, char, int&, float, int>>);
	static_assert(std::is_same_v<Pack::Tuple, std::tuple<int, char, int&>>);
	static_assert(std::is_same_v<type_pack<int, char>::Construct<std::pair>, std::pair<int, char>>);

	static_assert(type_pack<>::type_count == 0);
	static_assert(std::is_same_v<type_pack<>::Append<int>, type_pack<int>>);
	SUCCEED();
}
