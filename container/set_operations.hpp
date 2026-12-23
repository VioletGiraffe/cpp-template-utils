#pragma once

#include "std_container_helpers.hpp"

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <functional>
#include <iterator>
#include <memory>
#include <ranges>
#include <set>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace SetOperations {

namespace detail {
	template <class Container1, class Container2>
	concept SameComparator = std::same_as<typename Container1::key_compare, typename Container2::key_compare>;

	template <class Container1, class Container2>
	concept SameHash = std::same_as<typename Container1::hasher, typename Container2::hasher>
		&& std::same_as<typename Container1::key_equal, typename Container2::key_equal>;

	// Default-constructed, such a comparator or hash can't be called: a function pointer or a std::function
	template <typename Function>
	concept NullByDefault = std::constructible_from<Function, std::nullptr_t> && requires(const Function& function) { function == nullptr; };

	template <class ContainerType>
	concept ComparesByNull = NullByDefault<typename ContainerType::key_compare>
		|| NullByDefault<typename ContainerType::hasher> || NullByDefault<typename ContainerType::key_equal>;

	// An empty container. If it has a comparator or a hash, that is a copy of the one in the first source that has the same type.
	template <class ResultType>
	[[nodiscard]] ResultType makeEmptyLike()
	{
		static_assert(!ComparesByNull<ResultType>, "The result's comparator or hash would be null: pass a comparator of the same type");
		return ResultType();
	}

	template <class ResultType, class Source, class... OtherSources>
	[[nodiscard]] ResultType makeEmptyLike(const Source& source, [[maybe_unused]] const OtherSources&... otherSources)
	{
		if constexpr (SameComparator<ResultType, Source>)
			return ResultType(source.key_comp());
		else if constexpr (SameHash<ResultType, Source>)
			return ResultType(0, source.hash_function(), source.key_eq());
		else
			return detail::makeEmptyLike<ResultType>(otherSources...);
	}

	// comp comes before the sources: sorted by the comparator of a source, the result could drop items that comp tells apart
	template <class ResultType, typename Comparator, class... Sources>
	[[nodiscard]] ResultType makeEmptyResult(const Comparator& comp, [[maybe_unused]] const Sources&... sources)
	{
		if constexpr (requires { requires std::same_as<typename ResultType::key_compare, Comparator>; })
			return ResultType(comp);
		else
			return detail::makeEmptyLike<ResultType>(sources...);
	}
} // namespace detail

//
// For a container of containers, returns the range containing the longest starting sequence that's common for all the child containers (or empty range).
// Items are compared by operator==, also those of a set.
//

template <template <typename...> class SupersetType,
		  typename OrderedContainerType, typename ... OtherTypes>
OrderedContainerType longestCommonStart(SupersetType<OrderedContainerType, OtherTypes...> const & superset)
{
	static_assert(!requires { typename OrderedContainerType::hasher; }, "The items of an unordered container have no meaningful order");

	if (superset.empty())
		return OrderedContainerType();

	const auto& firstSubset = *superset.cbegin();
	auto commonEnd = firstSubset.cend();

	// The four-argument mismatch stops at the end of the shorter range, so a subset shorter than the prefix clamps it instead of being read past its end
	for (auto subset = std::next(superset.cbegin()), end = superset.cend(); subset != end && commonEnd != firstSubset.cbegin(); ++subset)
		commonEnd = std::mismatch(firstSubset.cbegin(), commonEnd, subset->cbegin(), subset->cend()).first;

	if constexpr (requires { firstSubset.key_comp(); })
		return OrderedContainerType(firstSubset.cbegin(), commonEnd, firstSubset.key_comp());
	else
		return OrderedContainerType(firstSubset.cbegin(), commonEnd);
}

//
// Returns the container of the same type as the argument, containing only the unique elements from the argument.
// Preserves order (if allowed by the container type).
// A container with its own comparator or hash compares keys by that one. Everything else is compared by operator<,
// except the values of a std::unordered_multimap: by operator==, in quadratic time for the different values of one key.
//

enum class ItemOrder {
	KeepFirstOccurrence,
	KeepLastOccurrence
};

namespace detail {
	template<typename T>
	concept HasReserve = requires(T t, size_t n) {
		t.reserve(n);
	};

	// Sets and maps other than the multi- variants: their insert() tells whether the item was new
	template <class ContainerType>
	concept HasUniqueKeys = requires(ContainerType c, const typename ContainerType::value_type& item) {
		typename ContainerType::key_type;
		{ c.insert(item).second } -> std::convertible_to<bool>;
	};

	template <class ContainerType>
	concept IsMap = requires { typename ContainerType::mapped_type; };

	// An empty set of iterators into c, in which two iterators are equal if their items are
	template <class ContainerType>
	[[nodiscard]] auto makeSeenItems(const ContainerType& c)
	{
		using ConstIterator = typename ContainerType::const_iterator;

		if constexpr (requires { c.key_comp(); })
		{
			auto less = [comp = c.key_comp()](const ConstIterator& left, const ConstIterator& right) {
				if constexpr (IsMap<ContainerType>)
				{
					if (comp(left->first, right->first))
						return true;
					return !comp(right->first, left->first) && std::less<>{}(left->second, right->second);
				}
				else
					return comp(*left, *right);
			};
			return std::set<ConstIterator, decltype(less)>(std::move(less));
		}
		else if constexpr (requires { c.key_eq(); })
		{
			auto hash = [hashKey = c.hash_function()](const ConstIterator& it) {
				if constexpr (IsMap<ContainerType>)
					return hashKey(it->first);
				else
					return hashKey(*it);
			};
			auto equal = [equalKeys = c.key_eq()](const ConstIterator& left, const ConstIterator& right) {
				if constexpr (IsMap<ContainerType>)
					return equalKeys(left->first, right->first) && left->second == right->second;
				else
					return equalKeys(*left, *right);
			};
			return std::unordered_set<ConstIterator, decltype(hash), decltype(equal)>(0, std::move(hash), std::move(equal));
		}
		else
		{
			auto less = [](const ConstIterator& left, const ConstIterator& right) { return *left < *right; };
			return std::set<ConstIterator, decltype(less)>(std::move(less));
		}
	}
} // namespace detail

template <ItemOrder order = ItemOrder::KeepFirstOccurrence, class ContainerType>
	requires (!detail::HasUniqueKeys<ContainerType>)
[[nodiscard]] ContainerType uniqueElements(const ContainerType& c)
{
	using ConstIterator = typename ContainerType::const_iterator;

	auto result = detail::makeEmptyLike<ContainerType>(c);
	auto seenItems = detail::makeSeenItems(c);

	if constexpr (order == ItemOrder::KeepFirstOccurrence)
	{
		// c.size() is an upper bound for the result: capacity for the duplicates is the price of not reallocating
		if constexpr (detail::HasReserve<ContainerType>)
			result.reserve(c.size());

		for (auto it = c.cbegin(), end = c.cend(); it != end; ++it)
		{
			if (seenItems.insert(it).second)
				result.insert(result.end(), *it);
		}
	}
	else
	{
		// The iterators of MSVC's unordered containers have operator--
		static_assert(requires(ConstIterator it) { --it; } && !requires { typename ContainerType::hasher; }, "The last occurrence is found from the end: unordered containers have none");

		// From the end, the last occurrence is the first one seen
		std::vector<ConstIterator> uniqueIterators;
		for (auto it = c.cend(), begin = c.cbegin(); it != begin; )
		{
			--it;
			if (seenItems.insert(it).second)
				uniqueIterators.push_back(it);
		}

		if constexpr (detail::HasReserve<ContainerType>)
			result.reserve(uniqueIterators.size());

		for (auto it = uniqueIterators.crbegin(), end = uniqueIterators.crend(); it != end; ++it)
			result.insert(result.end(), **it);
	}

	return result;
}

// Already unique: a reference to the argument, or for a temporary, a container moved from it
template <ItemOrder order = ItemOrder::KeepFirstOccurrence, class ContainerType>
	requires detail::HasUniqueKeys<std::remove_cvref_t<ContainerType>>
[[nodiscard]] ContainerType uniqueElements(ContainerType&& c)
{
	return std::forward<ContainerType>(c);
}

namespace detail {
	template <typename Comparator>
	[[nodiscard]] auto pointeeLess(Comparator& comp)
	{
		return [&comp](const auto* left, const auto* right) { return comp(*left, *right); };
	}

	// Equivalent items keep their order in c
	template <class ContainerType, typename Comparator>
	[[nodiscard]] std::vector<const typename ContainerType::value_type*> sortedPointers(const ContainerType& c, Comparator& comp)
	{
		static_assert(std::is_reference_v<decltype(*c.begin())>,
			"The iterators must refer to stored items: std::vector<bool> and flat_map return temporaries");

		std::vector<const typename ContainerType::value_type*> pointers;
		pointers.reserve(c.size());
		for (const auto& item: c)
			pointers.push_back(std::addressof(item));

		if (!std::is_sorted(pointers.begin(), pointers.end(), pointeeLess(comp)))
			std::stable_sort(pointers.begin(), pointers.end(), pointeeLess(comp));

		return pointers;
	}

	// A copy of a view would refer to the caller's items
	template <class ContainerType>
	concept SortableCopy = !std::ranges::enable_view<ContainerType> && std::random_access_iterator<std::ranges::iterator_t<ContainerType>>
		&& std::is_assignable_v<std::ranges::range_reference_t<ContainerType>, typename ContainerType::value_type>;

	// The items of c, sorted: a copy of c (moved from a temporary), or references if c itself can't be sorted
	template <class ContainerType, typename Comparator>
	[[nodiscard]] auto sortedItems(ContainerType&& c, Comparator& comp)
	{
		using Container = std::remove_cvref_t<ContainerType>;
		using Item = typename Container::value_type;
		if constexpr (SortableCopy<Container>)
		{
			Container items(std::forward<ContainerType>(c));
			// comp is not wrapped: libc++ sorts numbers faster by a comparator that it recognizes, such as std::less
			std::sort(items.begin(), items.end(), comp);
			return items;
		}
		else
		{
			static_assert(std::is_reference_v<decltype(*c.begin())>, "The iterators must refer to stored items: flat_map returns temporaries");
			std::vector<std::reference_wrapper<const Item>> items(c.begin(), c.end());
			// The parameter types convert a std::reference_wrapper before comp is called
			std::sort(items.begin(), items.end(), [&comp](const Item& left, const Item& right) { return comp(left, right); });
			return items;
		}
	}
} // namespace detail

//
// Returns the items of c1 that are not in c2, each of them once, ordered by comp.
// Items that comp does not tell apart count as the same item: which of them is returned is unspecified.
// If the result has a comparator, as std::set does, that one decides the order and drops the items it finds equal.
// That comparator is a copy of comp, or else of the one in c1 or c2, whichever first has the same type, or else default-constructed.
//

template <template<typename...> class OutputContainerType, class ContainerType1, class ContainerType2, typename ComparatorType = std::less<>>
[[nodiscard]] auto setTheoreticDifference(ContainerType1&& c1, ContainerType2&& c2, ComparatorType comp = ComparatorType{})
	-> OutputContainerType<typename std::remove_cvref_t<ContainerType1>::value_type>
{
	using Item = typename std::remove_cvref_t<ContainerType1>::value_type;
	static_assert(std::is_same_v<Item, typename std::remove_cvref_t<ContainerType2>::value_type>, "The comparator may order two item types differently: convert one of them");

	auto result = detail::makeEmptyResult<OutputContainerType<Item>>(comp, c1, c2);

	auto items1 = detail::sortedItems(std::forward<ContainerType1>(c1), comp);
	auto items2 = detail::sortedItems(std::forward<ContainerType2>(c2), comp);

	// The parameter types convert a std::reference_wrapper before comp is called
	const auto less = [&comp](const Item& left, const Item& right) { return comp(left, right); };

	auto it2 = items2.begin();
	for (auto it1 = items1.begin(); it1 != items1.end(); )
	{
		const Item& item = *it1;
		it2 = std::find_if_not(it2, items2.end(), [&](const Item& other) { return less(other, item); });
		if (it2 == items2.end() || less(item, *it2))
			::add_item(result, item);

		// The next item that comp tells apart from this one
		it1 = std::find_if(std::next(it1), items1.end(), [&](const Item& other) { return less(item, other); });
	}

	return result;
}

template <class ContainerType>
struct Diff
{
	ContainerType common_elements;
	ContainerType elements_from_a_not_in_b;
	ContainerType elements_from_b_not_in_a;
};

//
// Compares by comp only, never by a comparator that a or b has.
// Requires items that comp can order: a NaN among floating-point numbers is undefined behavior, as in std::sort.
// Each result holds an item once, in the order of the container it comes from. The common items come from b.
// If ResultContainerType has a comparator, as the type of b may, that one decides the order and drops the items it finds equal.
// That comparator is a copy of comp, or else of the one in b or a, whichever first has the same type, or else default-constructed.
//

template <class ContainerType1, class ContainerType2, class ResultContainerType = ContainerType2, typename ComparatorType = std::less<>>
[[nodiscard]] Diff<ResultContainerType> calculateDiff(const ContainerType1& a, const ContainerType2& b, ComparatorType comp = {})
{
	static_assert(std::is_same_v<typename ContainerType1::value_type, typename ContainerType2::value_type>, "The comparator may order two item types differently: convert one of them");

	const auto sortedA = detail::sortedPointers(a, comp);
	const auto sortedB = detail::sortedPointers(b, comp);
	const auto less = detail::pointeeLess(comp);

	const auto contains = [&less](const auto& sorted, const auto& item) {
		return std::binary_search(sorted.begin(), sorted.end(), std::addressof(item), less);
	};
	// The sort is stable: the first of several equivalent items is their first occurrence
	const auto isFirstOccurrence = [&less](const auto& sorted, const auto& item) {
		return *std::lower_bound(sorted.begin(), sorted.end(), std::addressof(item), less) == std::addressof(item);
	};

	const auto emptyResult = [&] { return detail::makeEmptyResult<ResultContainerType>(comp, b, a); };
	Diff<ResultContainerType> diff{ emptyResult(), emptyResult(), emptyResult() };

	for (const auto& item: a)
	{
		if (isFirstOccurrence(sortedA, item) && !contains(sortedB, item))
			::add_item(diff.elements_from_a_not_in_b, item);
	}

	for (const auto& item: b)
	{
		if (isFirstOccurrence(sortedB, item))
			::add_item(contains(sortedA, item) ? diff.common_elements : diff.elements_from_b_not_in_a, item);
	}

	return diff;
}

//
// True if every item of each container has an equal one in the other: neither the order nor the number of duplicates matters.
// Items that are equal by eqComp must be equivalent by sortComp. The reverse is not required, but slow:
// up to quadratic in the number of items, duplicates included, that sortComp does not tell apart.
//

template <class ContainerType1, class ContainerType2, typename SortComp = std::less<>, typename EqualComp = std::equal_to<>>
[[nodiscard]] bool is_equal_sets(const ContainerType1& c1, const ContainerType2& c2, SortComp sortComp = {}, EqualComp eqComp = {})
{
	static_assert(std::is_same_v<typename ContainerType1::value_type, typename ContainerType2::value_type>, "The comparator may order two item types differently: convert one of them");

	const auto pointers1 = detail::sortedPointers(c1, sortComp);
	const auto pointers2 = detail::sortedPointers(c2, sortComp);

	const auto endOfEquivalent = [&sortComp](auto first, auto end) {
		return std::find_if(first, end, [&sortComp, first](const auto* item) { return sortComp(**first, *item); });
	};

	auto first1 = pointers1.begin();
	auto first2 = pointers2.begin();
	while (first1 != pointers1.end() && first2 != pointers2.end())
	{
		const auto last1 = endOfEquivalent(first1, pointers1.end());
		const auto last2 = endOfEquivalent(first2, pointers2.end());

		const bool equal =
			std::all_of(first1, last1, [&](const auto* item1) { return std::any_of(first2, last2, [&](const auto* item2) { return eqComp(*item1, *item2); }); }) &&
			std::all_of(first2, last2, [&](const auto* item2) { return std::any_of(first1, last1, [&](const auto* item1) { return eqComp(*item1, *item2); }); });
		if (!equal)
			return false;

		first1 = last1;
		first2 = last2;
	}

	return first1 == pointers1.end() && first2 == pointers2.end();
}

} // namespace SetOperations
