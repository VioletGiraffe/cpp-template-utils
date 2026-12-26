#pragma once

#include "flat_map.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace FlatContainerInternal {

	// Counterparts of key_storage and key_value_storage with a fixed size: only what the lookups need, since nothing changes after construction
	template <typename Key, std::size_t N>
	struct static_key_storage
	{
		std::array<Key, N> _keys;

		[[nodiscard]] constexpr bool vectors_in_step() const noexcept { return true; }
	};

	template <typename Key, typename Mapped, std::size_t N>
	struct static_key_value_storage
	{
		using key_type = Key;
		using mapped_type = Mapped;
		using mapped_reference = const Mapped&;
		using const_mapped_reference = const Mapped&;
		using size_type = std::size_t;
		using difference_type = std::ptrdiff_t;

		std::array<Key, N> _keys;
		std::array<Mapped, N> _values;

		[[nodiscard]] constexpr bool vectors_in_step() const noexcept { return true; }
	};

	// A key listed twice fails the compilation: a throw is not a constant expression
	template <typename Entry, std::size_t N, typename Compare, typename GetKey>
	consteval void sort_distinct(std::array<Entry, N>& entries, const Compare& compare, GetKey get_key)
	{
		std::ranges::sort(entries, compare, get_key);
		for (std::size_t i = 1; i < N; ++i)
			if (!compare(std::invoke(get_key, entries[i - 1]), std::invoke(get_key, entries[i])))
				throw std::invalid_argument("The same key is listed twice");
	}

	// Not a std::pair, which converts a constant such as 1 to a uint16_t with a warning and cuts one that is too large
	// Here a constant that fits is accepted. One that doesn't fit fails the compilation, and so does an entry without a value
	template <typename Key, typename Mapped>
	struct static_map_entry
	{
		Key key;
		Mapped value = []() -> Mapped { throw std::invalid_argument("An entry has no value"); }();
	};

	template <typename Key, typename Mapped, std::size_t N, std::size_t... Index>
	[[nodiscard]] consteval std::array<std::pair<Key, Mapped>, N> pairs_of(const static_map_entry<Key, Mapped> (&entries)[N], std::index_sequence<Index...>)
	{
		return { { std::pair<Key, Mapped>(entries[Index].key, entries[Index].value)... } };
	}

} // namespace FlatContainerInternal

// A read-only flat_map built at compile time: takes no memory from the heap and no time at startup
// Entries can be listed in any order. A key listed twice does not compile
// Keys and values must work in constant expressions, such as numbers, enumerations and std::string_view, but not std::string
template <typename Key, typename Mapped, std::size_t N, typename Compare = std::less<>>
class static_flat_map : private FlatContainerInternal::flat_container_base<Key, Compare, FlatContainerInternal::static_key_value_storage<Key, Mapped, N>>
{
	using storage = FlatContainerInternal::static_key_value_storage<Key, Mapped, N>;
	using base = FlatContainerInternal::flat_container_base<Key, Compare, storage>;
	using iterators = FlatContainerInternal::flat_map_iterators<static_flat_map, storage>;
	friend iterators;

public:
	using key_type = Key;
	using mapped_type = Mapped;
	using value_type = std::pair<Key, Mapped>;
	using key_compare = Compare;
	using size_type = typename storage::size_type;
	using difference_type = typename storage::difference_type;
	using mapped_reference = const Mapped&;
	using const_mapped_reference = const Mapped&;
	using const_iterator = typename iterators::template basic_iterator<true>;
	using iterator = const_iterator;
	using const_reverse_iterator = std::reverse_iterator<const_iterator>;
	using reverse_iterator = const_reverse_iterator;
	using const_reference = typename const_iterator::reference;
	using reference = const_reference;

	consteval explicit static_flat_map(std::array<std::pair<Key, Mapped>, N> entries, Compare compare = Compare()): base(sorted_storage(entries, compare), compare) {}

	// A move copies too: the base class can only move and assign storage that can be emptied
	static_flat_map(const static_flat_map&) = default;
	static_flat_map& operator=(const static_flat_map&) = delete;

	using base::empty;
	using base::size;
	using base::key_comp;
	using base::contains;
	using base::count;

	[[nodiscard]] constexpr const_iterator begin() const noexcept { return const_iterator(this, 0); }
	[[nodiscard]] constexpr const_iterator cbegin() const noexcept { return begin(); }
	[[nodiscard]] constexpr const_iterator end() const noexcept { return const_iterator(this, size()); }
	[[nodiscard]] constexpr const_iterator cend() const noexcept { return end(); }

	[[nodiscard]] constexpr const_reverse_iterator rbegin() const noexcept { return const_reverse_iterator(end()); }
	[[nodiscard]] constexpr const_reverse_iterator crbegin() const noexcept { return rbegin(); }
	[[nodiscard]] constexpr const_reverse_iterator rend() const noexcept { return const_reverse_iterator(begin()); }
	[[nodiscard]] constexpr const_reverse_iterator crend() const noexcept { return rend(); }

	[[nodiscard]] constexpr const_reference front() const noexcept { return *begin(); }
	[[nodiscard]] constexpr const_reference back() const noexcept { return *(end() - 1); }

	// Index-aligned: keys()[i] is the key of values()[i]
	[[nodiscard]] constexpr const std::array<Key, N>& keys() const noexcept { return _keys; }
	[[nodiscard]] constexpr const std::array<Mapped, N>& values() const noexcept { return _values; }

	template <typename Query = Key>
	[[nodiscard]] constexpr const_iterator find(const Query& key) const { return const_iterator(this, find_index(key)); }

	// Null when there is no such key
	template <typename Query = Key>
	[[nodiscard]] constexpr const Mapped* find_value(const Query& key) const
	{
		const auto [index, found] = position_of_key(key);
		return found ? _values.data() + index : nullptr;
	}

	template <typename Query = Key>
	[[nodiscard]] constexpr const Mapped& at(const Query& key) const
	{
		const auto* const value = find_value(key);
		if (!value)
			throw std::out_of_range("static_flat_map::at");
		return *value;
	}

	template <typename Query = Key>
	[[nodiscard]] constexpr const_iterator lower_bound(const Query& key) const { return const_iterator(this, lower_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] constexpr const_iterator upper_bound(const Query& key) const { return const_iterator(this, upper_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] constexpr std::pair<const_iterator, const_iterator> equal_range(const Query& key) const
	{
		const auto [first, last] = equal_range_indices(key);
		return { const_iterator(this, first), const_iterator(this, last) };
	}

private:
	using base::_keys;
	using base::_values;
	using base::lower_bound_index;
	using base::upper_bound_index;
	using base::find_index;
	using base::position_of_key;
	using base::equal_range_indices;

	[[nodiscard]] static consteval storage sorted_storage(std::array<value_type, N>& entries, const Compare& compare)
	{
		FlatContainerInternal::sort_distinct(entries, compare, &value_type::first);
		return [&]<std::size_t... Index>(std::index_sequence<Index...>) {
			return storage{ { entries[Index].first... }, { entries[Index].second... } };
		}(std::make_index_sequence<N>{});
	}
};

// A read-only flat_set built at compile time, see static_flat_map
template <typename Key, std::size_t N, typename Compare = std::less<>>
class static_flat_set : private FlatContainerInternal::flat_container_base<Key, Compare, FlatContainerInternal::static_key_storage<Key, N>>
{
	using storage = FlatContainerInternal::static_key_storage<Key, N>;
	using base = FlatContainerInternal::flat_container_base<Key, Compare, storage>;

public:
	using key_type = Key;
	using value_type = Key;
	using key_compare = Compare;
	using value_compare = Compare;
	using size_type = std::size_t;
	using difference_type = std::ptrdiff_t;
	using reference = const Key&;
	using const_reference = const Key&;
	using const_iterator = typename std::array<Key, N>::const_iterator;
	using iterator = const_iterator;
	using const_reverse_iterator = typename std::array<Key, N>::const_reverse_iterator;
	using reverse_iterator = const_reverse_iterator;

	consteval explicit static_flat_set(std::array<Key, N> keys, Compare compare = Compare()): base(sorted_storage(keys, compare), compare) {}

	// See static_flat_map
	static_flat_set(const static_flat_set&) = default;
	static_flat_set& operator=(const static_flat_set&) = delete;

	using base::empty;
	using base::size;
	using base::key_comp;
	using base::contains;
	using base::count;

	[[nodiscard]] constexpr const Compare& value_comp() const noexcept { return key_comp(); }

	[[nodiscard]] constexpr const_iterator begin() const noexcept { return _keys.begin(); }
	[[nodiscard]] constexpr const_iterator cbegin() const noexcept { return begin(); }
	[[nodiscard]] constexpr const_iterator end() const noexcept { return _keys.end(); }
	[[nodiscard]] constexpr const_iterator cend() const noexcept { return end(); }

	[[nodiscard]] constexpr const_reverse_iterator rbegin() const noexcept { return _keys.rbegin(); }
	[[nodiscard]] constexpr const_reverse_iterator crbegin() const noexcept { return rbegin(); }
	[[nodiscard]] constexpr const_reverse_iterator rend() const noexcept { return _keys.rend(); }
	[[nodiscard]] constexpr const_reverse_iterator crend() const noexcept { return rend(); }

	[[nodiscard]] constexpr const_reference front() const noexcept { return _keys.front(); }
	[[nodiscard]] constexpr const_reference back() const noexcept { return _keys.back(); }

	[[nodiscard]] constexpr const std::array<Key, N>& keys() const noexcept { return _keys; }

	template <typename Query = Key>
	[[nodiscard]] constexpr const_iterator find(const Query& key) const { return iterator_at(find_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] constexpr const_iterator lower_bound(const Query& key) const { return iterator_at(lower_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] constexpr const_iterator upper_bound(const Query& key) const { return iterator_at(upper_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] constexpr std::pair<const_iterator, const_iterator> equal_range(const Query& key) const
	{
		const auto [first, last] = equal_range_indices(key);
		return { iterator_at(first), iterator_at(last) };
	}

private:
	using base::_keys;
	using base::lower_bound_index;
	using base::upper_bound_index;
	using base::find_index;
	using base::equal_range_indices;

	[[nodiscard]] constexpr const_iterator iterator_at(size_type index) const noexcept { return _keys.begin() + static_cast<difference_type>(index); }

	[[nodiscard]] static consteval storage sorted_storage(std::array<Key, N>& keys, const Compare& compare)
	{
		FlatContainerInternal::sort_distinct(keys, compare, std::identity{});
		return storage{ keys };
	}
};

// The count of entries is deduced: make_static_flat_map<std::string_view, int>({ { "one", 1 }, { "two", 2 } })
// Compare(), not {}: MSVC 14.44 can't parse the function otherwise
template <typename Key, typename Mapped, typename Compare = std::less<>, std::size_t N>
[[nodiscard]] consteval static_flat_map<Key, Mapped, N, Compare> make_static_flat_map(const FlatContainerInternal::static_map_entry<Key, Mapped> (&entries)[N], Compare compare = Compare())
{
	return static_flat_map<Key, Mapped, N, Compare>(FlatContainerInternal::pairs_of(entries, std::make_index_sequence<N>{}), compare);
}

template <typename Key, typename Compare = std::less<>, std::size_t N>
[[nodiscard]] consteval static_flat_set<Key, N, Compare> make_static_flat_set(const Key (&keys)[N], Compare compare = Compare())
{
	return static_flat_set<Key, N, Compare>(std::to_array(keys), compare);
}
