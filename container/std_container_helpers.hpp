#pragma once

#include <algorithm>
#include <concepts>
#include <functional>
#include <iterator>
#include <set>
#include <utility>

// The argument is evaluated twice: never pass a call that returns a container by value
#define begin_to_end(container) std::begin(container), std::end(container)
#define cbegin_to_end(container) std::cbegin(container), std::cend(container)

// std::set with a transparent comparator
template <typename value_type>
using transparent_set = std::set<value_type, std::less<>>;

// push_back() if the container has it, otherwise insert()
template <class Container, typename ItemType>
void add_item(Container& container, ItemType&& item)
	requires (requires { container.push_back(std::forward<ItemType>(item)); } || requires { container.insert(std::forward<ItemType>(item)); })
{
	if constexpr (requires { container.push_back(std::forward<ItemType>(item)); })
		container.push_back(std::forward<ItemType>(item));
	else
		container.insert(std::forward<ItemType>(item));
}

// The return type excludes std::string, whose find() returns an index
template <class Container, typename ItemType>
auto container_aware_find(const Container& c, ItemType&& item) requires requires { { c.find(std::forward<ItemType>(item)) } -> std::same_as<decltype(c.end())>; }
{
	return c.find(std::forward<ItemType>(item));
}

template <class Container, typename ItemType>
auto container_aware_find(const Container& c, ItemType&& item)
{
	static_assert(!requires { typename Container::key_type; }, "The container's find() does not take this argument, and a linear search would be slow: convert the argument, or make the comparator transparent");
	return std::find(std::begin(c), std::end(c), item);
}
