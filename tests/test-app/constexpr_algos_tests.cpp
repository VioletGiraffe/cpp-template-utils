#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "tuple/tuple_helpers.hpp"
#include "utility/constexpr_algorithms.hpp"
#include "utility/template_magic.hpp"

#include <limits>
#include <numeric>
#include <optional>
#include <stdint.h>
#include <tuple>
#include <type_traits>
#include <vector>

TEST_CASE("constexpr_for_fold (size_t)", "[constexpr-algos]")
{
	// Range backwards
	{
		std::vector<size_t> v;
		static_for<5, 0>([&v]<auto index>() {
			static_assert(std::is_same_v<decltype(index), size_t>);
			v.push_back(index);
		});

		CHECK(v.empty());
	}

	// Empty range
	{
		std::vector<size_t> v;
		static_for<1, 1>([&v]<auto index>() {
			static_assert(std::is_same_v<decltype(index), size_t>);
			v.push_back(index);
		});

		static_for<0, 0>([&v]<auto index>() {
			static_assert(std::is_same_v<decltype(index), size_t>);
			v.push_back(index);
		});

		CHECK(v.empty());
	}

	// Positive range
	{
		std::vector<size_t> v;
		static_for<0, 5>([&v]<auto index>() {
			static_assert(std::is_same_v<decltype(index), size_t>);
			v.push_back(index);
		});

		CHECK(v.size() == 5);
		std::vector<size_t> testVector(5, 0);
		std::iota(testVector.begin(), testVector.end(), 0);
		CHECK(v == testVector);
	}
}

namespace {
	struct RefQualifiedFunctor {
		std::vector<int>& calls;

		template <auto> void operator()() & { calls.push_back(1); }
		template <auto> void operator()() && { calls.push_back(2); }
	};
}

TEST_CASE("constexpr_for_fold calls a temporary functor as an lvalue", "[constexpr-algos]")
{
	std::vector<int> calls;
	static_for<0, 3>(RefQualifiedFunctor{ calls });
	CHECK(calls == std::vector<int>{ 1, 1, 1 });
}

TEST_CASE("constexpr_for_fold - compile-time operation", "[constexpr-algos]")
{
	constexpr_for_fold<0, 1>([]<auto index>() {
		static_assert(std::is_same_v<decltype(index), size_t>);
		static_assert(index == 0);
	});

	constexpr_for_fold<2, 3>([]<auto index>() {
		static_assert(std::is_same_v<decltype(index), size_t>);
		static_assert(index != 0);
		static_assert(index == 2);
	});

	static constexpr auto t = std::tuple{ 'a', 3.14f, 15};
	constexpr_for_fold<0, tuple::size(t)>([]<auto index>() {
		static_assert(std::is_same_v<decltype(index), size_t>);

		if constexpr (index == 0)
			static_assert(std::get<index>(t) == 'a');
		else if constexpr (index == 1)
			static_assert(std::get<index>(t) == 3.14f);
		else if constexpr (index == 2)
			static_assert(std::get<index>(t) == 15);
		else
			FAIL_COMPILATION_WITH_MSG("This shouldn't happen!");
	});

	SUCCEED();
}

TEST_CASE("consteval_for - compile-time operation", "[constexpr-algos]")
{
	consteval_for<0, 1>([]<auto index>() consteval {
		static_assert(std::is_same_v<decltype(index), size_t>);
		static_assert(index == 0);
	});

	consteval_for<2, 3>([]<auto index>() {
		static_assert(std::is_same_v<decltype(index), size_t>);
		static_assert(index == 2);
	});

	static constexpr auto t = std::tuple{ 'a', 3.14f, 15 };
	consteval_for<0, tuple::size(t)>([]<auto index>() {
		static_assert(std::is_same_v<decltype(index), size_t>);

		if constexpr (index == 0)
			static_assert(std::get<index>(t) == 'a');
		else if constexpr (index == 1)
			static_assert(std::get<index>(t) == 3.14f);
		else if constexpr (index == 2)
			static_assert(std::get<index>(t) == 15);
		else
			FAIL_COMPILATION_WITH_MSG("This shouldn't happen!");
	});

	// Reverse range
	consteval_for<3, 2>([]<auto index>() {
		FAIL_COMPILATION; // Shouldn't be called!
	});

	SUCCEED();
}

TEST_CASE("consteval_for - early exit", "[constexpr-algos]")
{
	consteval_for<5, 200>([]<auto index>() consteval {
		static_assert(std::is_same_v<decltype(index), size_t>);
		static_assert(index >= 5 && index <= 7);

		return index < 7;
	});

	SUCCEED();
}

namespace {
	enum class ScopedEnum : signed char { A = -1, B, C };
	void enum_to_underlying(ScopedEnum) = delete; // The library must call its own function of this name
	enum UnscopedEnum { UnscopedA = 3, UnscopedB, UnscopedEnd };

	// The argument the functor was called with, or nothing if it was not called
	template <auto first, auto last, typename T>
	constexpr std::optional<T> dispatched(const T value)
	{
		std::optional<T> result;
		const bool called = constexpr_from_runtime_value<first, last>(value, [&]<auto v>() {
			static_assert(std::is_same_v<decltype(v), T>);
			result = v;
		});

		return called == result.has_value() ? result : throw "The returned value is wrong";
	}
}

TEST_CASE("constexpr_from_runtime_value - integers", "[constexpr-algos]")
{
	CHECK(dispatched<2, 5>(2) == 2);
	CHECK(dispatched<2, 5>(4) == 4);
	CHECK(!dispatched<2, 5>(1));
	CHECK(!dispatched<2, 5>(5));
	CHECK(!dispatched<2, 5>(-1));

	CHECK(dispatched<-3, 2>(-3) == -3);
	CHECK(dispatched<-3, 2>(1) == 1);
	CHECK(!dispatched<-3, 2>(-4));
	CHECK(!dispatched<-3, 2>(2));

	// Empty range
	CHECK(!dispatched<2, 2>(2));

	// Bounds of different signedness
	CHECK(dispatched<-1, 3u>(-1) == -1);
	CHECK(dispatched<-1, 3u>(2) == 2);
	CHECK(!dispatched<-1, 3u>(3));

	// Bounds of another type than the value
	CHECK(dispatched<0, 5>(size_t{ 4 }) == size_t{ 4 });
	CHECK(!dispatched<0, 5>(std::numeric_limits<size_t>::max()));

	// Every value of the type
	CHECK(dispatched<0, 256>(uint8_t{ 0 }) == uint8_t{ 0 });
	CHECK(dispatched<0, 256>(uint8_t{ 255 }) == uint8_t{ 255 });
	CHECK(dispatched<0, 2>(true) == true);

	// A range that continues past the largest value of the type: 259 is 3 when cast to uint8_t
	CHECK(!dispatched<250, 260>(uint8_t{ 3 }));

	// Unsigned and signed values that are equal only after a conversion
	CHECK(!dispatched<-1, 3>(std::numeric_limits<size_t>::max()));
	CHECK(!dispatched<-1, 3>(std::numeric_limits<uint32_t>::max()));
	CHECK(!dispatched<4294967290u, 4294967295u>(-3));

	// The type of the first bound can't represent the last one
	CHECK(dispatched<2147483645, 2147483649LL>(2147483648LL) == 2147483648LL);
	CHECK(dispatched<4294967293u, 4294967297LL>(4294967296LL) == 4294967296LL);

	static_assert(dispatched<0, 5>(3) == 3);
	static_assert(!dispatched<0, 5>(5));
}

TEST_CASE("constexpr_from_runtime_value instantiates the functor only for values in the range", "[constexpr-algos]")
{
	int offset = -1;
	CHECK(constexpr_from_runtime_value<250, 260>(uint8_t{ 251 }, [&]<auto v>() {
		static_assert(v >= 250); // 256 is 0 when cast to uint8_t
		offset = v - 250;
	}));
	CHECK(offset == 1);
}

TEST_CASE("constexpr_from_runtime_value - enums", "[constexpr-algos]")
{
	CHECK(dispatched<ScopedEnum::A, ScopedEnum::C>(ScopedEnum::A) == ScopedEnum::A);
	CHECK(dispatched<ScopedEnum::A, ScopedEnum::C>(ScopedEnum::B) == ScopedEnum::B);
	CHECK(!dispatched<ScopedEnum::A, ScopedEnum::C>(ScopedEnum::C));

	// Including the last enumerator
	CHECK(dispatched<ScopedEnum::A, static_cast<int>(ScopedEnum::C) + 1>(ScopedEnum::C) == ScopedEnum::C);

	CHECK(dispatched<UnscopedA, UnscopedEnd>(UnscopedB) == UnscopedB);
	CHECK(!dispatched<UnscopedA, UnscopedEnd>(UnscopedEnd));
}
