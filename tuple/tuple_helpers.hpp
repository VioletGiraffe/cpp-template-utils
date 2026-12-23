#pragma once

#include "../parameter_pack/parameter_pack_helpers.hpp"
#include "../utility/constexpr_algorithms.hpp"

#include <tuple>
#include <type_traits>
#include <utility>

namespace tuple {
	template <class Tuple>
	inline constexpr size_t tuple_size_v_omnivorous = std::tuple_size_v<std::remove_reference_t<Tuple>>;

	template <typename T, typename... Args>
	[[nodiscard]] consteval size_t indexForType(const std::tuple<Args...>&) noexcept {
		return ::pack::index_for_type_v<T, Args...>;
	}

	template <class Tuple>
	[[nodiscard]] consteval size_t size(Tuple&&) noexcept
	{
		return tuple_size_v_omnivorous<Tuple>;
	}

	template<class Tuple, class F>
	void for_each(Tuple&& tuple, F&& func) noexcept {
		static_for<0, tuple_size_v_omnivorous<Tuple>>([&]<auto I>() {
			func(std::get<I>(std::forward<Tuple>(tuple)));
		});
	}
} // namespace tuple
