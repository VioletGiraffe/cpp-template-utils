#pragma once

#include "std_container_helpers.hpp"

#include <algorithm>
#include <functional>
#include <iterator>
#include <memory>
#include <ranges>
#include <set>
#include <type_traits>
#include <vector>

namespace SetOperations {

//
// For a container of containers, returns the range containing the longest starting sequence that's common for all the child sets (or empty range)
//

template <template <typename...> class SupersetType,
		  typename OrderedContainerType, typename ... OtherTypes>
OrderedContainerType longestCommonStart(SupersetType<OrderedContainerType, OtherTypes...> const & superset)
{
	if (superset.empty())
		return OrderedContainerType();

	const auto& firstSubset = superset.front();
	size_t commonLength = firstSubset.size();

	// The four-argument mismatch stops at the end of the shorter range, so a subset shorter than the prefix clamps it instead of being read past its end
	for (auto subset = superset.cbegin() + 1, end = superset.cend(); subset != end && commonLength != 0; ++subset)
	{
		const auto mismatchPoint = std::mismatch(firstSubset.cbegin(), firstSubset.cbegin() + commonLength, subset->cbegin(), subset->cend()).first;
		commonLength = size_t(mismatchPoint - firstSubset.cbegin());
	}

	return OrderedContainerType(firstSubset.cbegin(), firstSubset.cbegin() + commonLength);
}

//
// Returns the container of the same type as the argument, containing only the unique elements from the argument.
// Preserves order (if allowed by the container type).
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
} // namespace detail

template <ItemOrder order = ItemOrder::KeepFirstOccurrence, class ContainerType>
[[nodiscard]] ContainerType uniqueElements(const ContainerType& c)
{
	using ConstIterator = typename ContainerType::const_iterator;

	struct ItemRef {
		ConstIterator it;

		inline bool operator<(const ItemRef& other) const {
			return *it < *other.it;
		}
	};

	ContainerType result;
	std::set<ItemRef> helperSet; // Tells whether an equal item has already been seen

	if constexpr (order == ItemOrder::KeepFirstOccurrence)
	{
		// c.size() is an upper bound for the result: capacity for the duplicates is the price of not reallocating
		if constexpr (detail::HasReserve<ContainerType>)
			result.reserve(c.size());

		for (auto it = c.cbegin(), end = c.cend(); it != end; ++it)
		{
			if (helperSet.emplace(ItemRef{ it }).second)
				result.insert(result.end(), *it);
		}
	}
	else
	{
		// From the end, the last occurrence is the first one seen
		std::vector<ConstIterator> uniqueIterators;
		for (auto it = c.cend(), begin = c.cbegin(); it != begin; )
		{
			--it;
			if (helperSet.emplace(ItemRef{ it }).second)
				uniqueIterators.push_back(it);
		}

		if constexpr (detail::HasReserve<ContainerType>)
			result.reserve(uniqueIterators.size());

		for (auto it = uniqueIterators.crbegin(), end = uniqueIterators.crend(); it != end; ++it)
			result.insert(result.end(), **it);
	}

	return result;
}

// Unique by the set's own comparator, whatever operator< of its items says
template <ItemOrder order = ItemOrder::KeepFirstOccurrence, typename ItemType, typename Comparator, typename Allocator>
[[nodiscard]] const std::set<ItemType, Comparator, Allocator>& uniqueElements(const std::set<ItemType, Comparator, Allocator>& set)
{
	return set;
}

// Returns a reference to its argument, so a temporary would leave the caller with a dangling one
template <ItemOrder order = ItemOrder::KeepFirstOccurrence, typename ItemType, typename Comparator, typename Allocator>
void uniqueElements(const std::set<ItemType, Comparator, Allocator>&&) = delete;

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
} // namespace detail

//
// Returns the items of c1 that are not in c2, each of them once, ordered by comp.
// Items that comp does not tell apart count as the same item: which of them is returned is unspecified.
//

template <template<typename...> class OutputContainerType, class ContainerType1, class ContainerType2, typename ComparatorType = std::less<>>
[[nodiscard]] OutputContainerType<typename ContainerType1::value_type, std::allocator<typename ContainerType1::value_type>>
 setTheoreticDifference(
	ContainerType1 c1,
	ContainerType2 c2,
	ComparatorType comp = ComparatorType{})
{
	static_assert(std::is_same_v<typename ContainerType1::value_type, typename ContainerType2::value_type>, "The comparator may order two item types differently: convert one of them");
	static_assert(std::random_access_iterator<typename ContainerType1::iterator> && std::random_access_iterator<typename ContainerType2::iterator>,
		"std::sort needs random access iterators");
	static_assert(!std::ranges::enable_view<ContainerType1> && !std::ranges::enable_view<ContainerType2>,
		"A copy of a view refers to the caller's items, and they would be reordered and moved from");

	OutputContainerType<typename ContainerType1::value_type, std::allocator<typename ContainerType1::value_type>> result;
	std::sort(c1.begin(), c1.end(), comp);
	std::sort(c2.begin(), c2.end(), comp);

	// std::set_difference subtracts the numbers of occurrences: with duplicates in c1, an item of c2 could remain
	const auto uniqueEnd = std::unique(c1.begin(), c1.end(), [&comp](const auto& left, const auto& right) { return !comp(left, right); });
	std::set_difference(c1.begin(), uniqueEnd, c2.begin(), c2.end(), std::inserter(result, result.end()), comp);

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
// That comparator is default-constructed: a function pointer would be null.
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

	Diff<ResultContainerType> diff;

	for (const auto& item: a)
	{
		if (isFirstOccurrence(sortedA, item) && !contains(sortedB, item))
			add_item(diff.elements_from_a_not_in_b, item);
	}

	for (const auto& item: b)
	{
		if (isFirstOccurrence(sortedB, item))
			add_item(contains(sortedA, item) ? diff.common_elements : diff.elements_from_b_not_in_a, item);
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
