#pragma once

#include <cstddef>
#include <stdint.h>
#include <type_traits>
#include <utility>

// The functors take the index as a template argument: []<auto i>() { ... }
// A functor that throws terminates the program.

// Calls f.template operator()<i>() for each i in [First, Last).
// Stops when f returns false; later indices are not instantiated. A result of any other type than bool is ignored.
// A bool result must not depend on captured or stored state: it has to be a constant expression.
// Clang rejects a lambda with an explicit "-> bool" (https://github.com/llvm/llvm-project/issues/107018): let it be deduced.
template <size_t First, size_t Last, typename Functor>
consteval void consteval_for([[maybe_unused]] Functor f) noexcept
{
	if constexpr (First < Last)
	{
		if constexpr (std::is_same_v<bool, decltype(f.template operator()<First>())>)
		{
			if constexpr (f.template operator()<First>())
				::consteval_for<First + 1, Last>(f);
		}
		else
		{
			f.template operator()<First>();
			::consteval_for<First + 1, Last>(f);
		}
	}
}

namespace constexpr_algorithms_detail {
	template <size_t First, size_t... Indices, typename Functor>
	constexpr void constexpr_for_fold_impl(Functor& f, std::index_sequence<Indices...>) noexcept
	{
		static_assert((std::is_void_v<decltype(f.template operator()<First + Indices>())> && ...), "This implementation does not take return value into account!");
		(f.template operator()<First + Indices>(), ...);
	}

	template <typename T>
	constexpr auto enum_to_underlying(const T value) noexcept
	{
		if constexpr (std::is_enum_v<T>)
			return static_cast<std::underlying_type_t<T>>(value);
		else
			return value;
	}

	template <typename ValueType, auto Current, auto Last, typename T, typename Functor>
	constexpr bool constexpr_from_runtime_value_impl([[maybe_unused]] const T value, [[maybe_unused]] Functor& f) noexcept
	{
		if constexpr (std::cmp_less(Current, Last))
		{
			// Skips the integers that T can't represent: a cast would turn them into other values
			if constexpr (std::cmp_equal(+static_cast<T>(Current), Current))
			{
				static_assert(std::is_void_v<decltype(f.template operator()<static_cast<ValueType>(Current)>())>, "The functor must not return a value");
				if (static_cast<T>(Current) == value)
				{
					f.template operator()<static_cast<ValueType>(Current)>();
					return true;
				}
			}

			return ::constexpr_algorithms_detail::constexpr_from_runtime_value_impl<ValueType, Current + 1, Last>(value, f);
		}
		else
			return false;
	}

	template <typename Bound, typename ValueType>
	inline constexpr bool is_bound_for = !std::is_enum_v<Bound> || !std::is_enum_v<ValueType> || std::is_same_v<Bound, ValueType>;
} // namespace constexpr_algorithms_detail

// Calls f.template operator()<i>() for each i in [First, Last). f must not return a value.
template <size_t First, size_t Last, typename Functor>
constexpr void constexpr_for_fold([[maybe_unused]] Functor&& f) noexcept
{
	if constexpr (First < Last)
		::constexpr_algorithms_detail::constexpr_for_fold_impl<First>(f, std::make_index_sequence<Last - First>{});
}

// A macro, to switch implementations quickly when a compiler has problems with one
#define static_for constexpr_for_fold

// Calls f.template operator()<value>() if value is in [first, last). Returns whether it was called. f must not return a value.
// value is an integer or an enumerator, and the template argument has its type.
// The bounds may be enumerators, or integers for a value of an enum type: <E::first, static_cast<int>(E::last) + 1>
template <auto first, auto last, typename Functor, typename ValueType>
[[nodiscard]] constexpr bool constexpr_from_runtime_value(const ValueType value, Functor&& f) noexcept
{
	namespace detail = ::constexpr_algorithms_detail;
	static_assert(detail::is_bound_for<decltype(first), ValueType> && detail::is_bound_for<decltype(last), ValueType>, "The bounds belong to another enum");

	// The unary plus promotes bool and character types, which std::cmp_less() rejects
	constexpr auto begin = +detail::enum_to_underlying(first);
	constexpr auto end = +detail::enum_to_underlying(last);
	static_assert(std::cmp_less_equal(begin, end), "The range is reversed");

	using Counter = std::conditional_t<std::cmp_less(begin, 0), intmax_t, uintmax_t>; // The type of begin may be too narrow to reach end
	return detail::constexpr_from_runtime_value_impl<ValueType, Counter{ begin }, end>(detail::enum_to_underlying(value), f);
}
