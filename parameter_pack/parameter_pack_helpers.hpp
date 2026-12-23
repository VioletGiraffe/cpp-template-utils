#pragma once

#include "../utility/optional_consteval.hpp"

#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

// consteval is intentional here, see optional_consteval.hpp
namespace pack {

	template <size_t index, typename... Args>
	using type_by_index = std::tuple_element_t<index, std::tuple<Args...>>;

	template <typename T, typename... Args>
	[[nodiscard]] consteval optional_consteval<size_t> index_for_type() noexcept
	{
		constexpr bool matches[] { std::is_same_v<T, Args>..., false }; // The extra item: an array can't be empty
		for (size_t i = 0; i < sizeof...(Args); ++i)
		{
			if (matches[i])
				return i;
		}

		return {};
	}

	namespace detail {
		template <typename T, typename... Args>
		[[nodiscard]] consteval size_t index_for_type_strict() noexcept
		{
			constexpr auto index = index_for_type<T, Args...>();
			static_assert (index.has_value(), "Type not found in pack");
			return *index;
		}
	} // namespace detail

	template <typename T, typename... Args>
	constexpr size_t index_for_type_v = detail::index_for_type_strict<T, Args...>();

	template <typename T, typename... Args>
	constexpr bool has_type_v = static_cast<bool>(index_for_type<T, Args...>());

	template <typename T, typename... Args>
	[[nodiscard]] consteval size_t type_count() noexcept
	{
		return (size_t{ 0 } + ... + size_t{ std::is_same_v<T, Args> });
	}

	template <typename... Args>
	using first_type = type_by_index<0, Args...>;

	template <typename Functor, typename... Args>
	constexpr void for_value([[maybe_unused]] Functor&& f, Args&&... args) noexcept {
		(static_cast<void>(f(std::forward<Args>(args))), ...);
	}

	template <typename... Args, typename Functor>
	consteval void for_type([[maybe_unused]] Functor&& f) noexcept {
		(static_cast<void>(f.template operator()<Args>()), ...);
	}
} // namespace pack

template <typename... Pack>
struct type_pack
{
	static constexpr size_t type_count = sizeof...(Pack);

	template <auto index>
	using Type = pack::type_by_index<index, Pack...>;

	template <typename T>
	static constexpr auto index_of = pack::detail::index_for_type_strict<T, Pack...>();

	template <typename... NewArgs>
	using Append = type_pack<Pack..., NewArgs...>;

	template <template <typename...> class T>
	using Construct = T<Pack...>;

	using Tuple = std::tuple<Pack...>;
};
