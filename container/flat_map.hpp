#pragma once

#include "../compiler/compiler_hints.h"

#include <algorithm>
#include <assert.h>
#include <compare>
#include <concepts>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace FlatContainerInternal {

	template <typename Left, typename Right>
	concept EqualityComparable = requires(const Left& left, const Right& right) {
		{ left == right } -> std::convertible_to<bool>;
	};

	template <typename Compare>
	concept Transparent = requires { typename Compare::is_transparent; };

	// Unscoped enumerations included: unary plus promotes them as it does the narrow integer types
	template <typename T>
	concept PromotesToInteger = (std::is_integral_v<T> || std::is_enum_v<T>) && requires(const T& value) { +value; };

	template <typename T>
	concept Number = std::is_floating_point_v<T> || PromotesToInteger<T>;

	template <typename Left, typename Right>
	[[nodiscard]] consteval bool signedness_differs()
	{
		if constexpr (PromotesToInteger<Left> && PromotesToInteger<Right>)
			return std::is_signed_v<decltype(+std::declval<const Left&>())> != std::is_signed_v<decltype(+std::declval<const Right&>())>;
		else
			return false;
	}

	// Weaker than std::input_iterator on purpose: a flat_map iterator over move-only values does not satisfy that
	template <typename T>
	concept Iterator = requires(T iterator) { *iterator; ++iterator; };

	template <typename T, typename... Types>
	concept OneOf = (std::same_as<T, Types> || ...);

	// The standard comparators convert a negative integer to a huge unsigned one when the other side is unsigned
	template <typename Compare, typename Left, typename Right>
	[[nodiscard]] bool ordered_before(const Compare& compare, const Left& left, const Right& right)
	{
		if constexpr (OneOf<Compare, std::less<>, std::ranges::less> && signedness_differs<Left, Right>())
			return std::cmp_less(+left, +right);
		else if constexpr (OneOf<Compare, std::greater<>, std::ranges::greater> && signedness_differs<Left, Right>())
			return std::cmp_greater(+left, +right);
		else
			return compare(left, right);
	}

	// What a lookup argument is searched as: a comparator that is not transparent takes keys only
	// Bound as const search_type<...>&, so a Key, or a type derived from it, is not copied
	template <typename Key, typename Compare, typename Query>
	using search_type = std::conditional_t<Transparent<Compare>, Query, Key>;

	// True for an argument that must become a Key before the search for its place, and not only when it is stored
	// Numbers: the conversion may change the value, so the original can belong elsewhere than the stored key
	// The pointer test is false for a Key and for a type derived from it: both are compared as they are
	// Must be converted from const: an argument that is not inserted stays usable, even when it was passed as an rvalue
	template <typename Key, typename Compare, typename KeyArgument, typename Argument = std::remove_cvref_t<KeyArgument>>
	concept ConvertedBeforeInsertion = !std::convertible_to<const Argument*, const Key*>
		&& (!Transparent<Compare> || (Number<Key> && Number<Argument>));

	// For a type that is cheaper to copy than to test whether the copy is needed
	template <typename T>
	concept CheapToCopy = std::is_trivially_copyable_v<T> && sizeof(T) <= 2 * sizeof(void*);

	template <typename T>
	concept NothrowMovable = std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>;

	// False for a type that std::vector can neither copy nor move without a throw: such a throw while the vector grows damages its elements
	template <typename T>
	concept RelocatesSafely = std::is_nothrow_move_constructible_v<T> || std::is_copy_constructible_v<T>;

	// The capacity to reserve before appending: by at least half, as std::vector grows, so that repeated small ranges don't reallocate every time
	template <typename Vector>
	[[nodiscard]] typename Vector::size_type capacity_for_append(const Vector& vector, typename Vector::size_type appended_count)
	{
		const auto required = vector.size() + appended_count;
		const auto capacity = vector.capacity();
		if (required <= capacity)
			return capacity;
		return (std::max)(required, (std::min)(capacity + capacity / 2, vector.max_size()));
	}

	template <typename Key, typename Compare>
	[[nodiscard]] bool sorted_and_unique(const std::vector<Key>& keys, const Compare& compare)
	{
		return std::adjacent_find(keys.begin(), keys.end(), [&](const Key& left, const Key& right) { return !compare(left, right); }) == keys.end();
	}

	template <typename T>
	concept SynthThreeWayComparable = std::three_way_comparable<T> || requires(const T& left, const T& right) {
		{ left < right } -> std::convertible_to<bool>;
	};

	// Mirrors the standard's exposition-only synth-three-way, so a type carrying only operator< still orders
	template <typename T> requires SynthThreeWayComparable<T>
	[[nodiscard]] constexpr auto synth_three_way(const T& left, const T& right)
	{
		if constexpr (std::three_way_comparable<T>)
			return left <=> right;
		else {
			if (left < right)
				return std::weak_ordering::less;
			if (right < left)
				return std::weak_ordering::greater;
			return std::weak_ordering::equivalent;
		}
	}

	template <typename T>
	using synth_three_way_result = decltype(synth_three_way(std::declval<const T&>(), std::declval<const T&>()));

	// The deduction guides' key and mapped types, read through .first and .second as insert(first, last) does
	// remove_const_t matters: a std::map iterator yields pair<const Key, Mapped>
	template <typename InputIterator>
	using iterator_key_type = std::remove_const_t<decltype(std::declval<typename std::iterator_traits<InputIterator>::value_type>().first)>;

	template <typename InputIterator>
	using iterator_mapped_type = decltype(std::declval<typename std::iterator_traits<InputIterator>::value_type>().second);

	// Tests what the conversion to a pair constructs: a copy constructor may accept a mutable value only
	template <typename Key, typename Mapped, typename MappedReference>
	concept CopyableEntry = std::is_copy_constructible_v<Key> && std::is_constructible_v<Mapped, const MappedReference&>;

	template <typename Key, typename Mapped, typename MappedReference>
	struct flat_map_reference
	{
		const Key& first;
		MappedReference second;

		[[nodiscard]] const Key& key() const noexcept { return first; }
		// By value for std::vector<bool>, whose reference is an object: a reference to second would dangle with the entry
		[[nodiscard]] std::remove_const_t<MappedReference> value() const noexcept { return second; }

		operator std::pair<Key, Mapped>() const requires CopyableEntry<Key, Mapped, MappedReference> { return { first, second }; }
		operator std::pair<const Key, Mapped>() const requires CopyableEntry<Key, Mapped, MappedReference> { return { first, second }; }

		// From a mutable entry to a read-only one
		template <typename OtherMappedReference>
			requires (!std::same_as<OtherMappedReference, MappedReference> && std::convertible_to<MappedReference, OtherMappedReference>)
		operator flat_map_reference<Key, Mapped, OtherMappedReference>() const noexcept { return { first, second }; }

		template <typename OtherMappedReference>
		[[nodiscard]] friend bool operator==(const flat_map_reference& left, const flat_map_reference<Key, Mapped, OtherMappedReference>& right)
		{
			return left.first == right.first && left.second == right.second;
		}

		template <typename OtherKey, typename OtherMapped>
		[[nodiscard]] friend bool operator==(const flat_map_reference& left, const std::pair<OtherKey, OtherMapped>& right)
		{
			return left.first == right.first && left.second == right.second;
		}

		template <typename OtherKey, typename OtherMapped>
		[[nodiscard]] friend bool operator==(const std::pair<OtherKey, OtherMapped>& left, const flat_map_reference& right)
		{
			return right == left;
		}
	};

	template <typename Reference>
	class flat_map_arrow_proxy
	{
	public:
		explicit flat_map_arrow_proxy(Reference reference): _reference(std::move(reference)) {}

		[[nodiscard]] Reference* operator->() noexcept { return &_reference; }
		[[nodiscard]] const Reference* operator->() const noexcept { return &_reference; }

	private:
		Reference _reference;
	};

} // namespace FlatContainerInternal

// Marks the overloads that adopt a caller's vectors as they are: ordered by the container's comparator, no duplicate keys
struct sorted_unique_t { explicit sorted_unique_t() = default; };
inline constexpr sorted_unique_t sorted_unique{};

template <typename Key, typename Mapped, typename Compare = std::less<>>
class flat_map
{
	static_assert(!std::is_same_v<Key, bool>, "flat_map: bool keys are not supported, std::vector<bool> stores no bool that a key reference could refer to");

public:
	using key_type = Key;
	using mapped_type = Mapped;
	using value_type = std::pair<Key, Mapped>;
	using key_compare = Compare;
	using size_type = typename std::vector<Key>::size_type;
	using difference_type = typename std::vector<Key>::difference_type;
	using mapped_reference = typename std::vector<Mapped>::reference;
	using const_mapped_reference = typename std::vector<Mapped>::const_reference;

private:
	template <bool IsConst>
	class basic_iterator
	{
	private:
		using container_type = std::conditional_t<IsConst, const flat_map, flat_map>;
		using mapped_reference = std::conditional_t<IsConst, typename std::vector<Mapped>::const_reference, typename std::vector<Mapped>::reference>;

	public:
		using iterator_category = std::random_access_iterator_tag;
		using iterator_concept = std::random_access_iterator_tag;
		using value_type = typename flat_map::value_type;
		using difference_type = typename flat_map::difference_type;
		// The const matters for std::vector<bool>, whose const_reference can be a plain bool: a write to it would be lost
		using reference = FlatContainerInternal::flat_map_reference<Key, Mapped, std::conditional_t<IsConst, const mapped_reference, mapped_reference>>;
		using pointer = FlatContainerInternal::flat_map_arrow_proxy<reference>;

		basic_iterator() noexcept = default;

		template <bool OtherConst> requires (IsConst && !OtherConst)
		basic_iterator(const basic_iterator<OtherConst>& other) noexcept: _container(other._container), _index(other._index) {}

		[[nodiscard]] reference operator*() const
		{
			assert_dereferenceable();
			return { _container->_keys[_index], _container->_values[_index] };
		}

		[[nodiscard]] pointer operator->() const { return pointer(**this); }
		[[nodiscard]] reference operator[](difference_type offset) const { return *(*this + offset); }

		[[nodiscard]] const Key& key() const
		{
			assert_dereferenceable();
			return _container->_keys[_index];
		}

		[[nodiscard]] mapped_reference value() const
		{
			assert_dereferenceable();
			return _container->_values[_index];
		}

		basic_iterator& operator++() noexcept { ++_index; return *this; }
		basic_iterator operator++(int) noexcept { const auto old = *this; ++*this; return old; }
		basic_iterator& operator--() noexcept { --_index; return *this; }
		basic_iterator operator--(int) noexcept { const auto old = *this; --*this; return old; }
		basic_iterator& operator+=(difference_type offset) noexcept { _index = static_cast<size_type>(static_cast<difference_type>(_index) + offset); return *this; }
		basic_iterator& operator-=(difference_type offset) noexcept { return *this += -offset; }

		[[nodiscard]] friend basic_iterator operator+(basic_iterator iterator, difference_type offset) noexcept { iterator += offset; return iterator; }
		[[nodiscard]] friend basic_iterator operator+(difference_type offset, basic_iterator iterator) noexcept { iterator += offset; return iterator; }
		[[nodiscard]] friend basic_iterator operator-(basic_iterator iterator, difference_type offset) noexcept { iterator -= offset; return iterator; }

		template <bool OtherConst>
		[[nodiscard]] difference_type operator-(const basic_iterator<OtherConst>& other) const noexcept
		{
			assert(_container == other._container);
			return static_cast<difference_type>(_index) - static_cast<difference_type>(other._index);
		}

		template <bool OtherConst>
		[[nodiscard]] bool operator==(const basic_iterator<OtherConst>& other) const noexcept
		{
			assert(_container == other._container);
			return _index == other._index;
		}

		template <bool OtherConst>
		[[nodiscard]] bool operator!=(const basic_iterator<OtherConst>& other) const noexcept { return !(*this == other); }

		template <bool OtherConst>
		[[nodiscard]] bool operator<(const basic_iterator<OtherConst>& other) const noexcept
		{
			assert(_container == other._container);
			return _index < other._index;
		}

		template <bool OtherConst>
		[[nodiscard]] bool operator>(const basic_iterator<OtherConst>& other) const noexcept { return other < *this; }

		template <bool OtherConst>
		[[nodiscard]] bool operator<=(const basic_iterator<OtherConst>& other) const noexcept { return !(other < *this); }

		template <bool OtherConst>
		[[nodiscard]] bool operator>=(const basic_iterator<OtherConst>& other) const noexcept { return !(*this < other); }

	private:
		friend class flat_map;
		template <bool> friend class basic_iterator;

		// A template, so that a literal 0 is not taken for a pointer: in erase({ 0, 1 }), the braces are a key
		template <std::convertible_to<container_type*> Container>
		basic_iterator(Container container, size_type index) noexcept: _container(container), _index(index) {}

		void assert_dereferenceable() const
		{
			assert(_container != nullptr);
			assert(!_container->batch_open());
			assert(_index < _container->size());
		}

		container_type* _container = nullptr;
		size_type _index = 0;
	};

public:
	using iterator = basic_iterator<false>;
	using const_iterator = basic_iterator<true>;
	using reverse_iterator = std::reverse_iterator<iterator>;
	using const_reverse_iterator = std::reverse_iterator<const_iterator>;
	using reference = typename iterator::reference;
	using const_reference = typename const_iterator::reference;

	// The storage extract() hands over and replace() takes back, index-aligned as keys() and values() are
	struct containers
	{
		std::vector<Key> keys;
		std::vector<Mapped> values;
	};

	flat_map() = default;
	flat_map(const flat_map&) = default;

	// The comparator moves too: other needs a new one if a moved-from comparator does not work, as with std::function
	flat_map(flat_map&& other) noexcept(std::is_nothrow_move_constructible_v<Compare>)
		: _keys(std::move(other._keys)), _values(std::move(other._values)), _compare(std::move(other._compare)), _batch_start(std::exchange(other._batch_start, no_batch)) {}

	flat_map& operator=(const flat_map& other) requires std::is_copy_assignable_v<Compare>
	{
		_compare = other._compare;
		clear_on_throw([&] {
			_keys = other._keys;
			_values = other._values;
		});
		_batch_start = other._batch_start;
		return *this;
	}

	flat_map& operator=(flat_map&& other) noexcept(std::is_nothrow_move_assignable_v<Compare>) requires std::is_move_assignable_v<Compare>
	{
		if (this != &other) {
			_compare = std::move(other._compare);
			_keys = std::move(other._keys);
			_values = std::move(other._values);
			_batch_start = other._batch_start;
			other.clear();
		}
		return *this;
	}

	~flat_map() = default;

	explicit flat_map(Compare compare): _compare(std::move(compare)) {}

	template <FlatContainerInternal::Iterator InputIterator>
	flat_map(InputIterator first, InputIterator last, Compare compare = {}): _compare(std::move(compare)) { insert(first, last); }

	flat_map(std::initializer_list<value_type> values, Compare compare = {}): _compare(std::move(compare)) { insert(values); }

	// Adopts the vectors untouched: the caller's ordering and uniqueness are asserted, never established
	flat_map(sorted_unique_t, std::vector<Key> keys, std::vector<Mapped> values, Compare compare = {})
		: _keys(std::move(keys)), _values(std::move(values)), _compare(std::move(compare))
	{
		assert(_keys.size() == _values.size());
		assert(FlatContainerInternal::sorted_and_unique(_keys, _compare));
	}

	// Sorts and deduplicates in place: the entries never leave the vectors handed in
	flat_map(std::vector<Key> keys, std::vector<Mapped> values, Compare compare = {})
		: _keys(std::move(keys)), _values(std::move(values)), _compare(std::move(compare))
	{
		assert(_keys.size() == _values.size());
		merge_appended_tail(0);
	}

	[[nodiscard]] bool empty() const noexcept { return _keys.empty(); }
	[[nodiscard]] size_type size() const noexcept { return _keys.size(); }
	[[nodiscard]] bool batch_open() const noexcept { return _batch_start != no_batch; }
	[[nodiscard]] const Compare& key_comp() const noexcept { return _compare; }

	// Constrained so equality_comparable reports false rather than the body failing on use
	[[nodiscard]] friend bool operator==(const flat_map& left, const flat_map& right)
		requires FlatContainerInternal::EqualityComparable<Key, Key> && FlatContainerInternal::EqualityComparable<Mapped, Mapped>
	{
		left.assert_not_batching();
		right.assert_not_batching();
		return left._keys == right._keys && left._values == right._values;
	}

	// Lexicographic over (key, mapped) pairs, as std::map orders: Compare arranges storage, it does not order containers
	// The result type stays out of the signature: naming it would hard-error at instantiation for a comparator-only Key
	[[nodiscard]] friend auto operator<=>(const flat_map& left, const flat_map& right)
		requires FlatContainerInternal::SynthThreeWayComparable<Key> && FlatContainerInternal::SynthThreeWayComparable<Mapped>
	{
		left.assert_not_batching();
		right.assert_not_batching();

		using result_type = std::common_comparison_category_t<
			FlatContainerInternal::synth_three_way_result<Key>, FlatContainerInternal::synth_three_way_result<Mapped>>;

		const auto common_size = (std::min)(left.size(), right.size());
		for (size_type index = 0; index < common_size; ++index) {
			if (const auto keys = FlatContainerInternal::synth_three_way(left._keys[index], right._keys[index]); keys != 0)
				return static_cast<result_type>(keys);
			if (const auto values = FlatContainerInternal::synth_three_way(left._values[index], right._values[index]); values != 0)
				return static_cast<result_type>(values);
		}
		return static_cast<result_type>(left.size() <=> right.size());
	}

	[[nodiscard]] iterator begin() noexcept { assert_not_batching(); return iterator(this, 0); }
	[[nodiscard]] const_iterator begin() const noexcept { assert_not_batching(); return const_iterator(this, 0); }
	[[nodiscard]] const_iterator cbegin() const noexcept { return begin(); }
	[[nodiscard]] iterator end() noexcept { assert_not_batching(); return iterator(this, size()); }
	[[nodiscard]] const_iterator end() const noexcept { assert_not_batching(); return const_iterator(this, size()); }
	[[nodiscard]] const_iterator cend() const noexcept { return end(); }

	[[nodiscard]] reverse_iterator rbegin() noexcept { return reverse_iterator(end()); }
	[[nodiscard]] const_reverse_iterator rbegin() const noexcept { return const_reverse_iterator(end()); }
	[[nodiscard]] const_reverse_iterator crbegin() const noexcept { return rbegin(); }
	[[nodiscard]] reverse_iterator rend() noexcept { return reverse_iterator(begin()); }
	[[nodiscard]] const_reverse_iterator rend() const noexcept { return const_reverse_iterator(begin()); }
	[[nodiscard]] const_reverse_iterator crend() const noexcept { return rend(); }

	[[nodiscard]] reference front() noexcept { return *begin(); }
	[[nodiscard]] const_reference front() const noexcept { return *begin(); }
	[[nodiscard]] reference back() noexcept { return *(end() - 1); }
	[[nodiscard]] const_reference back() const noexcept { return *(end() - 1); }

	// Index-aligned: keys()[i] is the key of values()[i]
	// Const only: a write through a mutable handle could break the sort order or desynchronize the two vectors
	[[nodiscard]] const std::vector<Key>& keys() const noexcept { assert_not_batching(); return _keys; }
	[[nodiscard]] const std::vector<Mapped>& values() const noexcept { assert_not_batching(); return _values; }

	// Empties the container: the vectors leave with their capacity, ready to be reworked and handed back
	[[nodiscard]] containers extract() &&
	{
		assert_not_batching();
		containers extracted{ std::move(_keys), std::move(_values) };
		clear();
		return extracted;
	}

	// Keeps this container's comparator, which assigning a whole new container would replace
	void replace(sorted_unique_t, std::vector<Key>&& keys, std::vector<Mapped>&& values)
	{
		assert_not_batching();
		assert(keys.size() == values.size());
		assert(FlatContainerInternal::sorted_and_unique(keys, _compare));
		_keys = std::move(keys);
		_values = std::move(values);
	}

	void replace(std::vector<Key>&& keys, std::vector<Mapped>&& values)
	{
		assert_not_batching();
		assert(keys.size() == values.size());
		_keys = std::move(keys);
		_values = std::move(values);
		clear_on_throw([&] { merge_appended_tail(0); });
	}

	// Consumes other entirely: a colliding entry is dropped, not left behind as std::map::merge leaves it
	// Entries already here win a collision, as they do when a batch ends
	void merge(flat_map&& other)
	{
		assert(this != &other);
		assert_not_batching();
		other.assert_not_batching();
		assert(FlatContainerInternal::sorted_and_unique(other._keys, _compare));
		// Emptying other up front keeps it empty even when the merge throws partway through moving the entries out
		auto [keys, values] = std::move(other).extract();
		merge_sorted(std::move(keys), std::move(values));
	}

	// Ends an open batch as well
	void clear() noexcept
	{
		_keys.clear();
		_values.clear();
		_batch_start = no_batch;
	}

	void reserve(size_type count)
	{
		relocate([&] {
			_keys.reserve(count);
			_values.reserve(count);
		});
	}

	void shrink_to_fit()
	{
		assert_not_batching();
		relocate([&] {
			_keys.shrink_to_fit();
			_values.shrink_to_fit();
		});
	}

	// An open batch survives: _batch_start travels with the vectors it indexes into
	void swap(flat_map& other) noexcept(std::is_nothrow_swappable_v<Compare>)
	{
		using std::swap;
		swap(_compare, other._compare); // First: only this can throw
		_keys.swap(other._keys);
		_values.swap(other._values);
		std::swap(_batch_start, other._batch_start);
	}

	friend void swap(flat_map& left, flat_map& right) noexcept(noexcept(left.swap(right))) { left.swap(right); }

	template <typename Query = Key>
	[[nodiscard]] iterator find(const Query& key)
	{
		const auto index = find_index(key);
		return iterator(this, index);
	}

	template <typename Query = Key>
	[[nodiscard]] const_iterator find(const Query& key) const
	{
		const auto index = find_index(key);
		return const_iterator(this, index);
	}

	template <typename Query = Key>
	[[nodiscard]] bool contains(const Query& key) const { return find_index(key) != size(); }

	template <typename Query = Key>
	[[nodiscard]] size_type count(const Query& key) const
	{
		const auto [first, last] = equal_range_indices(key);
		return last - first;
	}

	template <typename Query = Key>
	[[nodiscard]] iterator lower_bound(const Query& key) { return iterator(this, lower_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] const_iterator lower_bound(const Query& key) const { return const_iterator(this, lower_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] iterator upper_bound(const Query& key) { return iterator(this, upper_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] const_iterator upper_bound(const Query& key) const { return const_iterator(this, upper_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] std::pair<iterator, iterator> equal_range(const Query& key)
	{
		const auto [first, last] = equal_range_indices(key);
		return { iterator(this, first), iterator(this, last) };
	}

	template <typename Query = Key>
	[[nodiscard]] std::pair<const_iterator, const_iterator> equal_range(const Query& key) const
	{
		const auto [first, last] = equal_range_indices(key);
		return { const_iterator(this, first), const_iterator(this, last) };
	}

	template <typename Query = Key>
	[[nodiscard]] mapped_reference at(const Query& key)
	{
		const auto index = find_index(key);
		if (index == size())
			throw std::out_of_range("flat_map::at");
		return _values[index];
	}

	template <typename Query = Key>
	[[nodiscard]] const_mapped_reference at(const Query& key) const
	{
		const auto index = find_index(key);
		if (index == size())
			throw std::out_of_range("flat_map::at");
		return _values[index];
	}

	mapped_reference operator[](const Key& key) { return try_emplace(key).first.value(); }
	mapped_reference operator[](Key&& key) { return try_emplace(std::move(key)).first.value(); }

	std::pair<iterator, bool> insert(const value_type& value) { return try_emplace(value.first, value.second); }
	std::pair<iterator, bool> insert(value_type&& value) { return try_emplace(std::move(value.first), std::move(value.second)); }

	// Accepts any order: insert_sorted() is the cheaper path for an already-ordered range
	template <FlatContainerInternal::Iterator InputIterator>
	void insert(InputIterator first, InputIterator last)
	{
		if constexpr (std::forward_iterator<InputIterator>)
			reserve_for_append(static_cast<size_type>(std::distance(first, last)));

		begin_batch();
		try {
			for (; first != last; ++first) {
				auto&& entry = *first; // Read once: the iterator may compute it
				append_unsorted(std::forward<decltype(entry)>(entry).first, std::forward<decltype(entry)>(entry).second);
			}
			end_batch();
		} catch (...) {
			if (batch_open()) // Closed when the throw has cleared the container
				abort_batch();
			throw;
		}
	}

	void insert(std::initializer_list<value_type> values) { insert(values.begin(), values.end()); }

	// Consumes its arguments only when it inserts: insert_or_assign forwards the same value again after a false result
	template <typename KeyArgument = Key, typename... MappedArguments>
	std::pair<iterator, bool> try_emplace(KeyArgument&& key, MappedArguments&&... mapped_arguments)
	{
		assert_not_batching();
		if constexpr (FlatContainerInternal::ConvertedBeforeInsertion<Key, Compare, KeyArgument>) {
			Key converted_key = std::as_const(key);
			return try_emplace(std::move(converted_key), std::forward<MappedArguments>(mapped_arguments)...);
		} else {
			const auto [existing_index, insertion_index] = find_or_insertion_index(key);
			if (existing_index != size())
				return { iterator(this, existing_index), false };

			insert_entry(insertion_index, std::forward<KeyArgument>(key), std::forward<MappedArguments>(mapped_arguments)...);
			return { iterator(this, insertion_index), true };
		}
	}

	template <typename KeyArgument = Key, typename MappedArgument>
	std::pair<iterator, bool> insert_or_assign(KeyArgument&& key, MappedArgument&& value)
	{
		auto [position, inserted] = try_emplace(std::forward<KeyArgument>(key), std::forward<MappedArgument>(value));
		if (!inserted)
			position.value() = std::forward<MappedArgument>(value);
		return { position, inserted };
	}

	iterator erase(iterator position) { return erase(const_iterator(position)); }

	iterator erase(const_iterator position)
	{
		assert_not_batching();
		assert(position._container == this && position._index < size());
		const auto index = position._index;
		move_entries([&] {
			_keys.erase(_keys.begin() + static_cast<difference_type>(index));
			_values.erase(_values.begin() + static_cast<difference_type>(index));
		});
		return iterator(this, index);
	}

	iterator erase(const_iterator first, const_iterator last)
	{
		assert_not_batching();
		assert(first._container == this && last._container == this && first._index <= last._index && last._index <= size());
		const auto first_index = first._index;
		move_entries([&] {
			_keys.erase(_keys.begin() + static_cast<difference_type>(first._index), _keys.begin() + static_cast<difference_type>(last._index));
			_values.erase(_values.begin() + static_cast<difference_type>(first._index), _values.begin() + static_cast<difference_type>(last._index));
		});
		return iterator(this, first_index);
	}

	// For a braced key: not a default template argument, because braces that also fit an iterator would then select the iterator overload
	size_type erase(const Key& key) { return erase<Key>(key); }

	template <typename Query>
	size_type erase(const Query& key)
	{
		const auto [first, last] = equal_range_indices(key);
		erase(const_iterator(this, first), const_iterator(this, last));
		return last - first;
	}

	// Compacts both vectors in a single pass: erasing one at a time relocates the tail once per removal
	// The predicate takes the same const proxy dereferencing an iterator yields, so it can read but not reorder
	// It must not keep a reference to an entry it has already seen: kept entries move, and others are written over them, while it runs
	template <typename Predicate>
	friend size_type erase_if(flat_map& container, Predicate predicate)
	{
		container.assert_not_batching();

		const auto original_size = container.size();
		const auto rejected = [&](size_type index) { return static_cast<bool>(predicate(const_reference{ container._keys[index], container._values[index] })); };
		const auto next_kept = [&](size_type index) {
			while (index < original_size && rejected(index))
				++index;
			return index;
		};

		auto kept = size_type{ 0 };
		while (kept < original_size && !rejected(kept))
			++kept;

		// Up to the first move, a throw from the predicate leaves every entry in place
		auto index = next_kept(kept + 1);
		try {
			if constexpr (FlatContainerInternal::CheapToCopy<Key> && FlatContainerInternal::CheapToCopy<Mapped>) {
				if (index < original_size) {
					container._keys[kept] = std::move(container._keys[index]);
					container._values[kept] = std::move(container._values[index]);
					++kept;
					++index;
				}
				// Moves the rejected entries too, for the next kept one to overwrite: when the matches follow no pattern, a branch is mispredicted
				for (; index < original_size; ++index) {
					const bool is_rejected = rejected(index);
					container._keys[kept] = std::move(container._keys[index]);
					container._values[kept] = std::move(container._values[index]);
					kept += static_cast<size_type>(!is_rejected);
				}
			} else {
				for (; index < original_size; index = next_kept(index + 1)) {
					container._keys[kept] = std::move(container._keys[index]);
					container._values[kept] = std::move(container._values[index]);
					++kept;
				}
			}
		} catch (...) {
			container.clear();
			throw;
		}

		container.truncate(kept);
		return original_size - kept;
	}

	// Move iterators over another flat_map copy its entries, because dereferencing gives an entry of references: merge() moves them
	template <FlatContainerInternal::Iterator InputIterator>
	void insert_sorted(InputIterator first, InputIterator last)
	{
		assert_not_batching();
		std::vector<Key> incoming_keys;
		std::vector<Mapped> incoming_values;
		if constexpr (std::forward_iterator<InputIterator>) {
			const auto count = static_cast<size_type>(std::distance(first, last));
			incoming_keys.reserve(count);
			incoming_values.reserve(count);
		}
		for (; first != last; ++first) {
			auto&& entry = *first; // Read once: the iterator may compute it
			incoming_keys.emplace_back(std::forward<decltype(entry)>(entry).first);
			incoming_values.emplace_back(std::forward<decltype(entry)>(entry).second);
		}
		assert(std::is_sorted(incoming_keys.begin(), incoming_keys.end(), _compare));
		merge_sorted(std::move(incoming_keys), std::move(incoming_values));
	}

	template <typename KeyArgument = Key, typename MappedArgument>
	[[nodiscard]] bool append_sorted_unique(KeyArgument&& key, MappedArgument&& value)
	{
		assert_not_batching();
		if constexpr (FlatContainerInternal::ConvertedBeforeInsertion<Key, Compare, KeyArgument>) {
			Key converted_key = std::as_const(key);
			return append_sorted_unique(std::move(converted_key), std::forward<MappedArgument>(value));
		} else {
			if (!empty() && !_compare(_keys.back(), key))
				return false;
			insert_entry(size(), std::forward<KeyArgument>(key), std::forward<MappedArgument>(value));
			return true;
		}
	}

	// Ordered operations and iteration are invalid until the batch ends: only the prefix before it stays sorted
	// Three ways out: end_batch() merges the appended tail, abort_batch() discards it, clear() discards everything
	// A batch left open silently breaks lookups wherever the asserts are compiled out: the appended keys are unsorted
	void begin_batch()
	{
		assert_not_batching();
		_batch_start = size();
	}

	template <typename KeyArgument = Key, typename MappedArgument>
	void append_unsorted(KeyArgument&& key, MappedArgument&& value)
	{
		assert(batch_open());
		insert_entry(size(), std::forward<KeyArgument>(key), std::forward<MappedArgument>(value));
	}

	void append_unsorted(const value_type& value) { append_unsorted(value.first, value.second); }
	void append_unsorted(value_type&& value) { append_unsorted(std::move(value.first), std::move(value.second)); }

	// Existing entries win a key collision with the appended tail
	// A throw before any existing entry has moved leaves the batch open: abort_batch() then restores the state from before begin_batch()
	// A later throw clears the container, which ends the batch
	void end_batch()
	{
		assert(batch_open());
		assert(_batch_start <= size());
		const auto batch_start = _batch_start;
		_batch_start = no_batch;
		try {
			merge_appended_tail(batch_start);
		} catch (...) {
			if (batch_start <= size()) // False once cleared: the entries from before the batch are gone
				_batch_start = batch_start;
			throw;
		}
	}

	// Restores exactly what begin_batch() saw: the appended tail is erased, everything older is kept
	// The way out when an append throws or the caller gives up: end_batch() would commit the partial batch
	void abort_batch()
	{
		assert(batch_open());
		assert(_batch_start <= size());
		truncate(_batch_start);
		_batch_start = no_batch;
	}

private:
	static constexpr size_type no_batch = (std::numeric_limits<size_type>::max)();

	void assert_not_batching() const { assert(!batch_open()); }

	// For an operation that moves existing entries: a throw from it would leave them unsorted or half moved
	// Not for a loop: variables captured by reference would stay in memory instead of registers
	template <typename Operation>
	decltype(auto) clear_on_throw(Operation&& operation)
	{
		try {
			return operation();
		} catch (...) {
			clear();
			throw;
		}
	}

	// For an operation in which only the moves of existing entries can throw
	// Without a try block for the types that can't: MSVC doesn't inline a function that has one, not even with __forceinline
	template <typename Operation>
	decltype(auto) move_entries(Operation&& operation)
	{
		if constexpr (FlatContainerInternal::NothrowMovable<Key> && FlatContainerInternal::NothrowMovable<Mapped>)
			return operation();
		else
			return clear_on_throw(operation);
	}

	// For an operation that may reallocate, without changing any entry
	template <typename Operation>
	void relocate(Operation&& operation)
	{
		if constexpr (FlatContainerInternal::RelocatesSafely<Key> && FlatContainerInternal::RelocatesSafely<Mapped>)
			operation();
		else
			clear_on_throw(operation);
	}

	void reserve_for_append(size_type count)
	{
		relocate([&] {
			_keys.reserve(FlatContainerInternal::capacity_for_append(_keys, count));
			_values.reserve(FlatContainerInternal::capacity_for_append(_values, count));
		});
	}

	// For the handler of a failed append: true when it can't have damaged any existing entry
	[[nodiscard]] bool existing_entries_intact(size_type original_size, size_type appended_count) const noexcept
	{
		if constexpr (FlatContainerInternal::NothrowMovable<Key> && FlatContainerInternal::NothrowMovable<Mapped>)
			return true;
		else
			return (std::min)(_keys.capacity(), _values.capacity()) - original_size >= appended_count; // Appended without reallocating
	}

	// ValueIsDetached: the value has already been checked not to be one of this map's own
	template <bool ValueIsDetached = false, typename KeyArgument, typename... MappedArguments>
	void insert_entry(size_type index, KeyArgument&& key, MappedArguments&&... mapped_arguments)
	{
		constexpr bool value_is_moved_in = sizeof...(MappedArguments) == 1 && (std::same_as<MappedArguments, Mapped> && ...);
		// A value that is moved in can't be a key: keys are only exposed as const
		constexpr bool value_may_refer_to_a_key = sizeof...(MappedArguments) != 0 && !value_is_moved_in;
		// A small trivial value is always built: that is free, and cheaper than checking where the argument is stored
		constexpr bool build_value = value_may_refer_to_a_key || FlatContainerInternal::CheapToCopy<Mapped>;
		// A copied key is built too: std::vector makes no promise when a copy constructor throws in the middle of it
		constexpr bool build_key = value_may_refer_to_a_key || (std::same_as<std::remove_cvref_t<KeyArgument>, Key> && !std::same_as<KeyArgument, Key>);

		// Whatever is built must be built before either vector changes: the arguments may refer to entries of this map
		// The key must be built first: its argument may refer to a part of the object the value is moved from
		std::conditional_t<build_key, Key, KeyArgument&&> new_key(std::forward<KeyArgument>(key));

		if constexpr (build_value) {
			Mapped new_value(std::forward<MappedArguments>(mapped_arguments)...);
			try {
				_keys.emplace(_keys.begin() + static_cast<difference_type>(index), std::forward<decltype(new_key)>(new_key));
				_values.emplace(_values.begin() + static_cast<difference_type>(index), std::move(new_value));
			} catch (...) {
				undo_failed_insertion(index);
				throw;
			}
		} else {
			// std::vector::emplace() may shift its elements before it reads an rvalue of their own type, as libstdc++ does
			if constexpr (value_is_moved_in && !ValueIsDetached) {
				if (index != size() && (is_own_value(mapped_arguments) && ...)) {
					Key detached_key(std::forward<decltype(new_key)>(new_key));
					Mapped detached_value(std::forward<MappedArguments>(mapped_arguments)...);
					try {
						insert_entry<true>(index, std::move(detached_key), std::move(detached_value));
					} catch (...) {
						if (!empty()) // Not cleared, so _values has not changed and the argument still refers to its entry
							((mapped_arguments = std::move(detached_value)), ...);
						throw;
					}
					return;
				}
			}

			try {
				_keys.emplace(_keys.begin() + static_cast<difference_type>(index), std::forward<decltype(new_key)>(new_key));
				_values.emplace(_values.begin() + static_cast<difference_type>(index), std::forward<MappedArguments>(mapped_arguments)...);
			} catch (...) {
				undo_failed_insertion(index);
				throw;
			}
		}
	}

	[[nodiscard]] bool is_own_value(const Mapped& value) const noexcept
	{
		const std::less<const Mapped*> before;
		const Mapped* const address = std::addressof(value);
		return !before(address, _values.data()) && before(address, _values.data() + _values.size());
	}

	// For the handler of a throw from placing the entry at index into the two vectors
	void undo_failed_insertion(size_type index)
	{
		if constexpr (FlatContainerInternal::NothrowMovable<Key> && FlatContainerInternal::NothrowMovable<Mapped>) {
			if (_keys.size() != _values.size()) // Only _values has failed
				_keys.erase(_keys.begin() + static_cast<difference_type>(index));
		} else {
			constexpr bool grows_safely = FlatContainerInternal::RelocatesSafely<Key> && FlatContainerInternal::RelocatesSafely<Mapped>;
			if (index == _values.size() && (grows_safely || existing_entries_intact(index, 1)))
				truncate(index);
			else
				clear();
		}
	}

	// Drops the entries from new_size on, also when only one of the vectors has them
	void truncate(size_type new_size)
	{
		_keys.erase(_keys.begin() + static_cast<difference_type>(new_size), _keys.end());
		_values.erase(_values.begin() + static_cast<difference_type>(new_size), _values.end());
	}

	template <typename Query>
	using search_type = FlatContainerInternal::search_type<Key, Compare, Query>;

	template <typename Query>
	[[nodiscard]] size_type lower_bound_index(const Query& query) const
	{
		assert_not_batching();
		const search_type<Query>& key = query;
		return static_cast<size_type>(std::lower_bound(_keys.begin(), _keys.end(), key,
			[this](const Key& stored_key, const auto& searched_key) { return FlatContainerInternal::ordered_before(_compare, stored_key, searched_key); }) - _keys.begin());
	}

	template <typename Query>
	[[nodiscard]] size_type upper_bound_index(const Query& query) const
	{
		assert_not_batching();
		const search_type<Query>& key = query;
		return static_cast<size_type>(std::upper_bound(_keys.begin(), _keys.end(), key,
			[this](const auto& searched_key, const Key& stored_key) { return FlatContainerInternal::ordered_before(_compare, searched_key, stored_key); }) - _keys.begin());
	}

	// Requires index to be at or after the key's lower bound, so only one direction is left to compare
	template <typename SearchedKey>
	[[nodiscard]] bool matches_at(size_type index, const SearchedKey& key) const
	{
		return index < size() && !FlatContainerInternal::ordered_before(_compare, key, _keys[index]);
	}

	template <typename Query>
	[[nodiscard]] size_type find_index(const Query& query) const
	{
		const search_type<Query>& key = query;
		const auto index = lower_bound_index(key);
		return matches_at(index, key) ? index : size();
	}

	template <typename Query>
	[[nodiscard]] std::pair<size_type, size_type> find_or_insertion_index(const Query& query) const
	{
		const search_type<Query>& key = query;
		const auto index = lower_bound_index(key);
		return { matches_at(index, key) ? index : size(), index };
	}

	// A transparent comparator can match one query to several adjacent keys
	// Linear in the number of matches: there is usually at most one, and a second binary search would cost more
	template <typename Query>
	[[nodiscard]] std::pair<size_type, size_type> equal_range_indices(const Query& query) const
	{
		const search_type<Query>& key = query;
		const auto first = lower_bound_index(key);
		auto last = first;
		if constexpr (std::same_as<search_type<Query>, Key>) {
			if (matches_at(first, key))
				++last;
		} else {
			while (matches_at(last, key))
				++last;
		}
		return { first, last };
	}

	// Never touches _batch_start: end_batch() owns that transition, including restoring it when this throws
	// True when sorting the appended tail on its own leaves the whole container ordered and collision-free
	// An empty prefix qualifies trivially: there is nothing in front for the tail to collide with
	[[nodiscard]] bool tail_sorts_after_prefix(size_type batch_start) const
	{
		if (batch_start == 0)
			return true;

		const Key& last_existing = _keys[batch_start - 1];
		return std::all_of(_keys.begin() + static_cast<difference_type>(batch_start), _keys.end(),
			[&](const Key& key) { return _compare(last_existing, key); });
	}

	void merge_appended_tail(size_type batch_start)
	{
		if (batch_start == size()) // Nothing was appended, so there is no tail to place
			return;

		// Sorting the tail where it already lies is the whole job: nothing before it moves, and no temporaries are built
		if (tail_sorts_after_prefix(batch_start)) {
			sort_and_deduplicate(batch_start);
			return;
		}

		std::vector<size_type> order(size() - batch_start);
		for (size_type index = 0; index < order.size(); ++index)
			order[index] = batch_start + index;
		sort_indices_by_key(order);

		std::vector<Key> incoming_keys;
		std::vector<Mapped> incoming_values;
		incoming_keys.reserve(order.size());
		incoming_values.reserve(order.size());
		for (const auto index : order) {
			incoming_keys.emplace_back(std::move(_keys[index]));
			incoming_values.emplace_back(std::move(_values[index]));
		}

		truncate(batch_start);
		merge_sorted(std::move(incoming_keys), std::move(incoming_values));
	}

	void merge_sorted(std::vector<Key>&& incoming_keys, std::vector<Mapped>&& incoming_values)
	{
		assert(incoming_keys.size() == incoming_values.size());
		if (incoming_keys.empty())
			return;
		if (empty()) {
			deduplicate_sorted(incoming_keys, incoming_values);
			_keys = std::move(incoming_keys);
			_values = std::move(incoming_values);
			return;
		}

		// Everything incoming sorts past the last existing key, so no existing entry moves and none can collide
		// Deduplication runs after the test: it never changes front(), and the merge path below deduplicates as it goes
		if (_compare(_keys.back(), incoming_keys.front())) {
			deduplicate_sorted(incoming_keys, incoming_values);
			const auto original_size = size();
			try {
				_keys.insert(_keys.end(), std::make_move_iterator(incoming_keys.begin()), std::make_move_iterator(incoming_keys.end()));
				_values.insert(_values.end(), std::make_move_iterator(incoming_values.begin()), std::make_move_iterator(incoming_values.end()));
			} catch (...) {
				if (existing_entries_intact(original_size, incoming_keys.size()))
					truncate(original_size);
				else
					clear();
				throw;
			}
			return;
		}

		std::vector<Key> merged_keys;
		std::vector<Mapped> merged_values;
		merged_keys.reserve((std::max)(size() + incoming_keys.size(), _keys.capacity())); // The caller may have reserved more
		merged_values.reserve((std::max)(size() + incoming_values.size(), _values.capacity()));

		auto append_existing = [&](size_type index) {
			merged_keys.emplace_back(std::move(_keys[index]));
			merged_values.emplace_back(std::move(_values[index]));
		};
		auto append_incoming = [&](size_type index) {
			if (merged_keys.empty() || _compare(merged_keys.back(), incoming_keys[index])) {
				merged_keys.emplace_back(std::move(incoming_keys[index]));
				merged_values.emplace_back(std::move(incoming_values[index]));
			}
		};

		auto incoming_index = size_type{ 0 };

		// Everything up to the first existing entry is settled before that entry moves: until then, a throw leaves the container unchanged
		while (incoming_index < incoming_keys.size() && _compare(incoming_keys[incoming_index], _keys.front()))
			append_incoming(incoming_index++);
		if (incoming_index < incoming_keys.size() && !_compare(_keys.front(), incoming_keys[incoming_index])) // A collision: the existing entry wins
			++incoming_index;

		try {
			auto existing_index = size_type{ 0 };
			append_existing(existing_index++);
			while (existing_index < size() && incoming_index < incoming_keys.size()) {
				if (_compare(_keys[existing_index], incoming_keys[incoming_index])) {
					append_existing(existing_index++);
				} else if (_compare(incoming_keys[incoming_index], _keys[existing_index])) {
					append_incoming(incoming_index++);
				} else {
					append_existing(existing_index++);
					++incoming_index;
				}
			}
			while (existing_index < size())
				append_existing(existing_index++);
			while (incoming_index < incoming_keys.size())
				append_incoming(incoming_index++);
		} catch (...) {
			clear();
			throw;
		}

		_keys = std::move(merged_keys);
		_values = std::move(merged_values);
	}

	// Keeps the first of each group of equivalent keys, considering only [from, size())
	void deduplicate_sorted(std::vector<Key>& keys, std::vector<Mapped>& values, size_type from = 0) const
	{
		assert(keys.size() == values.size());
		auto unique_size = from;
		for (size_type index = from; index < keys.size(); ++index) {
			if (unique_size != from && !_compare(keys[unique_size - 1], keys[index]))
				continue;
			if (unique_size != index) {
				keys[unique_size] = std::move(keys[index]);
				values[unique_size] = std::move(values[index]);
			}
			++unique_size;
		}
		keys.erase(keys.begin() + static_cast<difference_type>(unique_size), keys.end());
		values.erase(values.begin() + static_cast<difference_type>(unique_size), values.end());
	}

	// Stable: deduplication then keeps the earliest of several equivalent appended keys
	void sort_indices_by_key(std::vector<size_type>& indices) const
	{
		std::stable_sort(indices.begin(), indices.end(), [this](size_type left, size_type right) { return _compare(_keys[left], _keys[right]); });
	}

	// Sorts and deduplicates [from, size()) in place, leaving anything before it untouched
	// Requires every key at or after from to be greater than the one before it, so no duplicate straddles the boundary
	// order is indexed relative to from but stores absolute indices: order[j] names the element belonging at from + j
	void sort_and_deduplicate(size_type from)
	{
		std::vector<size_type> order(size() - from);
		for (size_type index = 0; index < order.size(); ++index)
			order[index] = from + index;
		sort_indices_by_key(order);

		for (size_type start = 0; start < order.size(); ++start) {
			if (order[start] == from + start)
				continue;

			Key key = std::move(_keys[from + start]);
			Mapped value = std::move(_values[from + start]);
			auto destination = start;
			for (;;) {
				const auto source = order[destination];
				order[destination] = from + destination;
				if (source == from + start) {
					_keys[from + destination] = std::move(key);
					_values[from + destination] = std::move(value);
					break;
				}
				_keys[from + destination] = std::move(_keys[source]);
				_values[from + destination] = std::move(_values[source]);
				destination = source - from;
			}
		}

		deduplicate_sorted(_keys, _values, from);
	}

	std::vector<Key> _keys;
	std::vector<Mapped> _values;
	NO_UNIQUE_ADDRESS Compare _compare{};
	// The number of entries from before begin_batch(): only these are ordered until the batch ends
	size_type _batch_start = no_batch;
};

// Compare defaults to the class's transparent std::less<>, not to std::map's std::less<key>: deduction keeps heterogeneous lookup
template <typename InputIterator, typename Compare = std::less<>>
flat_map(InputIterator, InputIterator, Compare = Compare())
	-> flat_map<FlatContainerInternal::iterator_key_type<InputIterator>, FlatContainerInternal::iterator_mapped_type<InputIterator>, Compare>;

template <typename Key, typename Mapped, typename Compare = std::less<>>
flat_map(std::initializer_list<std::pair<Key, Mapped>>, Compare = Compare()) -> flat_map<Key, Mapped, Compare>;

template <typename Key, typename Compare = std::less<>>
class flat_set
{
	static_assert(!std::is_same_v<Key, bool>, "flat_set: bool keys are not supported, std::vector<bool> stores no bool that a key reference could refer to");

public:
	using key_type = Key;
	using value_type = Key;
	using key_compare = Compare;
	using value_compare = Compare;
	using size_type = typename std::vector<Key>::size_type;
	using difference_type = typename std::vector<Key>::difference_type;
	using reference = const Key&;
	using const_reference = const Key&;
	using const_iterator = typename std::vector<Key>::const_iterator;
	using iterator = const_iterator;
	using const_reverse_iterator = typename std::vector<Key>::const_reverse_iterator;
	using reverse_iterator = const_reverse_iterator;

	flat_set() = default;
	flat_set(const flat_set&) = default;

	// The comparator moves too: other needs a new one if a moved-from comparator does not work, as with std::function
	flat_set(flat_set&& other) noexcept(std::is_nothrow_move_constructible_v<Compare>)
		: _keys(std::move(other._keys)), _compare(std::move(other._compare)), _batch_start(std::exchange(other._batch_start, no_batch)) {}

	flat_set& operator=(const flat_set& other) requires std::is_copy_assignable_v<Compare>
	{
		_compare = other._compare;
		clear_on_throw([&] {
			_keys = other._keys;
		});
		_batch_start = other._batch_start;
		return *this;
	}

	flat_set& operator=(flat_set&& other) noexcept(std::is_nothrow_move_assignable_v<Compare>) requires std::is_move_assignable_v<Compare>
	{
		if (this != &other) {
			_compare = std::move(other._compare);
			_keys = std::move(other._keys);
			_batch_start = other._batch_start;
			other.clear();
		}
		return *this;
	}

	~flat_set() = default;

	explicit flat_set(Compare compare): _compare(std::move(compare)) {}

	template <FlatContainerInternal::Iterator InputIterator>
	flat_set(InputIterator first, InputIterator last, Compare compare = {}): _compare(std::move(compare)) { insert(first, last); }

	flat_set(std::initializer_list<Key> values, Compare compare = {}): _compare(std::move(compare)) { insert(values); }

	// Adopts the vector untouched: the caller's ordering and uniqueness are asserted, never established
	flat_set(sorted_unique_t, std::vector<Key> keys, Compare compare = {}): _keys(std::move(keys)), _compare(std::move(compare))
	{
		assert(FlatContainerInternal::sorted_and_unique(_keys, _compare));
	}

	// Sorts and deduplicates in place: the keys never leave the vector handed in
	explicit flat_set(std::vector<Key> keys, Compare compare = {}): _keys(std::move(keys)), _compare(std::move(compare))
	{
		merge_appended_tail(0);
	}

	[[nodiscard]] bool empty() const noexcept { return _keys.empty(); }
	[[nodiscard]] size_type size() const noexcept { return _keys.size(); }
	[[nodiscard]] bool batch_open() const noexcept { return _batch_start != no_batch; }
	[[nodiscard]] const Compare& key_comp() const noexcept { return _compare; }
	[[nodiscard]] const Compare& value_comp() const noexcept { return _compare; }

	// Constrained so equality_comparable reports false rather than the body failing on use
	[[nodiscard]] friend bool operator==(const flat_set& left, const flat_set& right)
		requires FlatContainerInternal::EqualityComparable<Key, Key>
	{
		left.assert_not_batching();
		right.assert_not_batching();
		return left._keys == right._keys;
	}

	// Lexicographic over keys, as std::set orders: Compare arranges storage, it does not order containers
	// The result type stays out of the signature: naming it would hard-error at instantiation for a comparator-only Key
	[[nodiscard]] friend auto operator<=>(const flat_set& left, const flat_set& right)
		requires FlatContainerInternal::SynthThreeWayComparable<Key>
	{
		left.assert_not_batching();
		right.assert_not_batching();
		return left._keys <=> right._keys;
	}

	[[nodiscard]] const_iterator begin() const noexcept { assert_not_batching(); return _keys.begin(); }
	[[nodiscard]] const_iterator cbegin() const noexcept { return begin(); }
	[[nodiscard]] const_iterator end() const noexcept { assert_not_batching(); return _keys.end(); }
	[[nodiscard]] const_iterator cend() const noexcept { return end(); }

	[[nodiscard]] const_reverse_iterator rbegin() const noexcept { return const_reverse_iterator(end()); }
	[[nodiscard]] const_reverse_iterator crbegin() const noexcept { return rbegin(); }
	[[nodiscard]] const_reverse_iterator rend() const noexcept { return const_reverse_iterator(begin()); }
	[[nodiscard]] const_reverse_iterator crend() const noexcept { return rend(); }

	[[nodiscard]] const_reference front() const noexcept { assert_not_batching(); assert(!empty()); return _keys.front(); }
	[[nodiscard]] const_reference back() const noexcept { assert_not_batching(); assert(!empty()); return _keys.back(); }

	// Const only: a write through a mutable handle could break the sort order
	[[nodiscard]] const std::vector<Key>& keys() const noexcept { assert_not_batching(); return _keys; }

	// Empties the container: the vector leaves with its capacity, ready to be reworked and handed back
	[[nodiscard]] std::vector<Key> extract() &&
	{
		assert_not_batching();
		auto extracted = std::move(_keys);
		clear();
		return extracted;
	}

	// Keeps this container's comparator, which assigning a whole new container would replace
	void replace(sorted_unique_t, std::vector<Key>&& keys)
	{
		assert_not_batching();
		assert(FlatContainerInternal::sorted_and_unique(keys, _compare));
		_keys = std::move(keys);
	}

	void replace(std::vector<Key>&& keys)
	{
		assert_not_batching();
		_keys = std::move(keys);
		clear_on_throw([&] { merge_appended_tail(0); });
	}

	// Consumes other entirely: a colliding key is dropped, not left behind as std::set::merge leaves it
	// Keys already here win a collision, as they do when a batch ends
	void merge(flat_set&& other)
	{
		assert(this != &other);
		assert_not_batching();
		other.assert_not_batching();
		assert(FlatContainerInternal::sorted_and_unique(other._keys, _compare));
		// Emptying other up front keeps it empty even when the merge throws partway through moving the keys out
		merge_sorted(std::move(other).extract());
	}

	// Ends an open batch as well
	void clear() noexcept { _keys.clear(); _batch_start = no_batch; }
	void reserve(size_type count) { relocate([&] { _keys.reserve(count); }); }
	void shrink_to_fit() { assert_not_batching(); relocate([&] { _keys.shrink_to_fit(); }); }

	// An open batch survives: _batch_start travels with the vector it indexes into
	void swap(flat_set& other) noexcept(std::is_nothrow_swappable_v<Compare>)
	{
		using std::swap;
		swap(_compare, other._compare); // First: only this can throw
		_keys.swap(other._keys);
		std::swap(_batch_start, other._batch_start);
	}

	friend void swap(flat_set& left, flat_set& right) noexcept(noexcept(left.swap(right))) { left.swap(right); }

	template <typename Query = Key>
	[[nodiscard]] const_iterator find(const Query& key) const
	{
		const auto index = find_index(key);
		return _keys.begin() + static_cast<difference_type>(index);
	}

	template <typename Query = Key>
	[[nodiscard]] bool contains(const Query& key) const { return find_index(key) != size(); }

	template <typename Query = Key>
	[[nodiscard]] size_type count(const Query& key) const
	{
		const auto [first, last] = equal_range_indices(key);
		return last - first;
	}

	template <typename Query = Key>
	[[nodiscard]] const_iterator lower_bound(const Query& key) const { return _keys.begin() + static_cast<difference_type>(lower_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] const_iterator upper_bound(const Query& key) const { return _keys.begin() + static_cast<difference_type>(upper_bound_index(key)); }

	template <typename Query = Key>
	[[nodiscard]] std::pair<const_iterator, const_iterator> equal_range(const Query& key) const
	{
		const auto [first, last] = equal_range_indices(key);
		return { _keys.begin() + static_cast<difference_type>(first), _keys.begin() + static_cast<difference_type>(last) };
	}

	template <typename KeyArgument = Key>
	std::pair<const_iterator, bool> insert(KeyArgument&& key)
	{
		assert_not_batching();
		if constexpr (FlatContainerInternal::ConvertedBeforeInsertion<Key, Compare, KeyArgument>) {
			Key converted_key = std::as_const(key);
			return insert(std::move(converted_key));
		} else {
			const auto [existing_index, insertion_index] = find_or_insertion_index(key);
			if (existing_index != size())
				return { _keys.begin() + static_cast<difference_type>(existing_index), false };

			insert_key(insertion_index, std::forward<KeyArgument>(key));
			return { _keys.begin() + static_cast<difference_type>(insertion_index), true };
		}
	}

	// Accepts any order: insert_sorted() is the cheaper path for an already-ordered range
	template <FlatContainerInternal::Iterator InputIterator>
	void insert(InputIterator first, InputIterator last)
	{
		if constexpr (std::forward_iterator<InputIterator>)
			reserve_for_append(static_cast<size_type>(std::distance(first, last)));

		begin_batch();
		try {
			for (; first != last; ++first)
				append_unsorted(*first);
			end_batch();
		} catch (...) {
			if (batch_open()) // Closed when the throw has cleared the container
				abort_batch();
			throw;
		}
	}

	void insert(std::initializer_list<value_type> values) { insert(values.begin(), values.end()); }

	const_iterator erase(const_iterator position)
	{
		assert_not_batching();
		return move_entries([&] { return _keys.erase(position); });
	}

	const_iterator erase(const_iterator first, const_iterator last)
	{
		assert_not_batching();
		return move_entries([&] { return _keys.erase(first, last); });
	}

	// For a braced key: not a default template argument, because braces that also fit an iterator would then select the iterator overload
	size_type erase(const Key& key) { return erase<Key>(key); }

	template <typename Query>
	size_type erase(const Query& key)
	{
		const auto [first, last] = equal_range(key);
		const auto erased_count = static_cast<size_type>(last - first);
		erase(first, last);
		return erased_count;
	}

	// Compacts the vector in a single pass: erasing one at a time relocates the tail once per removal
	// The predicate takes a const key, so it can read but not reorder
	// It must not keep a reference to an entry it has already seen: kept entries move, and others are written over them, while it runs
	template <typename Predicate>
	friend size_type erase_if(flat_set& container, Predicate predicate)
	{
		container.assert_not_batching();

		const auto original_size = container.size();
		const auto rejected = [&](size_type index) { return static_cast<bool>(predicate(std::as_const(container._keys[index]))); };
		const auto next_kept = [&](size_type index) {
			while (index < original_size && rejected(index))
				++index;
			return index;
		};

		auto kept = size_type{ 0 };
		while (kept < original_size && !rejected(kept))
			++kept;

		// Up to the first move, a throw from the predicate leaves every entry in place
		auto index = next_kept(kept + 1);
		try {
			if constexpr (FlatContainerInternal::CheapToCopy<Key>) {
				if (index < original_size) {
					container._keys[kept] = std::move(container._keys[index]);
					++kept;
					++index;
				}
				// Moves the rejected entries too, for the next kept one to overwrite: when the matches follow no pattern, a branch is mispredicted
				for (; index < original_size; ++index) {
					const bool is_rejected = rejected(index);
					container._keys[kept] = std::move(container._keys[index]);
					kept += static_cast<size_type>(!is_rejected);
				}
			} else {
				for (; index < original_size; index = next_kept(index + 1)) {
					container._keys[kept] = std::move(container._keys[index]);
					++kept;
				}
			}
		} catch (...) {
			container.clear();
			throw;
		}

		container._keys.erase(container._keys.begin() + static_cast<difference_type>(kept), container._keys.end());
		return original_size - kept;
	}

	template <FlatContainerInternal::Iterator InputIterator>
	void insert_sorted(InputIterator first, InputIterator last)
	{
		assert_not_batching();
		std::vector<Key> incoming_keys(first, last);
		assert(std::is_sorted(incoming_keys.begin(), incoming_keys.end(), _compare));
		merge_sorted(std::move(incoming_keys));
	}

	template <typename KeyArgument = Key>
	[[nodiscard]] bool append_sorted_unique(KeyArgument&& key)
	{
		assert_not_batching();
		if constexpr (FlatContainerInternal::ConvertedBeforeInsertion<Key, Compare, KeyArgument>) {
			Key converted_key = std::as_const(key);
			return append_sorted_unique(std::move(converted_key));
		} else {
			if (!empty() && !_compare(_keys.back(), key))
				return false;
			append_key(std::forward<KeyArgument>(key));
			return true;
		}
	}

	// Ordered operations and iteration are invalid until the batch ends: only the prefix before it stays sorted
	// Three ways out: end_batch() merges the appended tail, abort_batch() discards it, clear() discards everything
	// A batch left open silently breaks lookups wherever the asserts are compiled out: the appended keys are unsorted
	void begin_batch()
	{
		assert_not_batching();
		_batch_start = size();
	}

	template <typename KeyArgument = Key>
	void append_unsorted(KeyArgument&& key)
	{
		assert(batch_open());
		append_key(std::forward<KeyArgument>(key));
	}

	// Existing entries win a key collision with the appended tail
	// A throw before any existing entry has moved leaves the batch open: abort_batch() then restores the state from before begin_batch()
	// A later throw clears the container, which ends the batch
	void end_batch()
	{
		assert(batch_open());
		assert(_batch_start <= size());
		const auto batch_start = _batch_start;
		_batch_start = no_batch;
		try {
			merge_appended_tail(batch_start);
		} catch (...) {
			if (batch_start <= size()) // False once cleared: the entries from before the batch are gone
				_batch_start = batch_start;
			throw;
		}
	}

	// Restores exactly what begin_batch() saw: the appended tail is erased, everything older is kept
	// The way out when an append throws or the caller gives up: end_batch() would commit the partial batch
	void abort_batch()
	{
		assert(batch_open());
		assert(_batch_start <= size());
		_keys.erase(_keys.begin() + static_cast<difference_type>(_batch_start), _keys.end());
		_batch_start = no_batch;
	}

private:
	static constexpr size_type no_batch = (std::numeric_limits<size_type>::max)();

	void assert_not_batching() const { assert(!batch_open()); }

	// For an operation that moves existing entries: a throw from it would leave them unsorted or half moved
	// Not for a loop: variables captured by reference would stay in memory instead of registers
	template <typename Operation>
	decltype(auto) clear_on_throw(Operation&& operation)
	{
		try {
			return operation();
		} catch (...) {
			clear();
			throw;
		}
	}

	// For an operation in which only the moves of existing entries can throw
	// Without a try block for the types that can't: MSVC doesn't inline a function that has one, not even with __forceinline
	template <typename Operation>
	decltype(auto) move_entries(Operation&& operation)
	{
		if constexpr (FlatContainerInternal::NothrowMovable<Key>)
			return operation();
		else
			return clear_on_throw(operation);
	}

	// For an operation that may reallocate, without changing any entry
	template <typename Operation>
	void relocate(Operation&& operation)
	{
		if constexpr (FlatContainerInternal::RelocatesSafely<Key>)
			operation();
		else
			clear_on_throw(operation);
	}

	void reserve_for_append(size_type count) { relocate([&] { _keys.reserve(FlatContainerInternal::capacity_for_append(_keys, count)); }); }

	// For the handler of a failed append: true when it can't have damaged any existing key
	[[nodiscard]] bool existing_keys_intact(size_type original_size, size_type appended_count) const noexcept
	{
		if constexpr (FlatContainerInternal::NothrowMovable<Key>)
			return true;
		else
			return _keys.capacity() - original_size >= appended_count; // Appended without reallocating
	}

	template <typename KeyArgument>
	void insert_key(size_type index, KeyArgument&& key)
	{
		if constexpr (FlatContainerInternal::NothrowMovable<Key>) { // No try block for the common types, see move_entries()
			_keys.emplace(_keys.begin() + static_cast<difference_type>(index), std::forward<KeyArgument>(key));
		} else {
			try {
				_keys.emplace(_keys.begin() + static_cast<difference_type>(index), std::forward<KeyArgument>(key));
			} catch (...) {
				if (index != size() || !(FlatContainerInternal::RelocatesSafely<Key> || existing_keys_intact(index, 1)))
					clear();
				throw;
			}
		}
	}

	template <typename KeyArgument>
	void append_key(KeyArgument&& key)
	{
		if constexpr (FlatContainerInternal::RelocatesSafely<Key>) { // No try block for the common types, see move_entries()
			_keys.emplace_back(std::forward<KeyArgument>(key));
		} else {
			try {
				_keys.emplace_back(std::forward<KeyArgument>(key));
			} catch (...) {
				if (!existing_keys_intact(size(), 1))
					clear();
				throw;
			}
		}
	}

	template <typename Query>
	using search_type = FlatContainerInternal::search_type<Key, Compare, Query>;

	template <typename Query>
	[[nodiscard]] size_type lower_bound_index(const Query& query) const
	{
		assert_not_batching();
		const search_type<Query>& key = query;
		return static_cast<size_type>(std::lower_bound(_keys.begin(), _keys.end(), key,
			[this](const Key& stored_key, const auto& searched_key) { return FlatContainerInternal::ordered_before(_compare, stored_key, searched_key); }) - _keys.begin());
	}

	template <typename Query>
	[[nodiscard]] size_type upper_bound_index(const Query& query) const
	{
		assert_not_batching();
		const search_type<Query>& key = query;
		return static_cast<size_type>(std::upper_bound(_keys.begin(), _keys.end(), key,
			[this](const auto& searched_key, const Key& stored_key) { return FlatContainerInternal::ordered_before(_compare, searched_key, stored_key); }) - _keys.begin());
	}

	// Requires index to be at or after the key's lower bound, so only one direction is left to compare
	template <typename SearchedKey>
	[[nodiscard]] bool matches_at(size_type index, const SearchedKey& key) const
	{
		return index < size() && !FlatContainerInternal::ordered_before(_compare, key, _keys[index]);
	}

	template <typename Query>
	[[nodiscard]] size_type find_index(const Query& query) const
	{
		const search_type<Query>& key = query;
		const auto index = lower_bound_index(key);
		return matches_at(index, key) ? index : size();
	}

	template <typename Query>
	[[nodiscard]] std::pair<size_type, size_type> find_or_insertion_index(const Query& query) const
	{
		const search_type<Query>& key = query;
		const auto index = lower_bound_index(key);
		return { matches_at(index, key) ? index : size(), index };
	}

	// A transparent comparator can match one query to several adjacent keys
	// Linear in the number of matches: there is usually at most one, and a second binary search would cost more
	template <typename Query>
	[[nodiscard]] std::pair<size_type, size_type> equal_range_indices(const Query& query) const
	{
		const search_type<Query>& key = query;
		const auto first = lower_bound_index(key);
		auto last = first;
		if constexpr (std::same_as<search_type<Query>, Key>) {
			if (matches_at(first, key))
				++last;
		} else {
			while (matches_at(last, key))
				++last;
		}
		return { first, last };
	}

	// Keeps the first of each group of equivalent keys, considering only [from, size())
	void deduplicate_sorted(std::vector<Key>& keys, size_type from = 0) const
	{
		keys.erase(std::unique(keys.begin() + static_cast<difference_type>(from), keys.end(),
			[this](const Key& left, const Key& right) { return !_compare(left, right); }), keys.end());
	}

	// Never touches _batch_start: end_batch() owns that transition, including restoring it when this throws
	void merge_appended_tail(size_type batch_start)
	{
		if (batch_start == size()) // Nothing was appended, so there is no tail to place
			return;

		// Stable: deduplication then keeps the earliest of several equivalent appended keys
		std::stable_sort(_keys.begin() + static_cast<difference_type>(batch_start), _keys.end(), _compare);

		// The tail is sorted by now, so its smallest key sits at batch_start and one comparison settles the whole question
		// Deduplicating it where it lies is then the whole job: nothing before it moves, and no temporary is built
		if (batch_start == 0 || _compare(_keys[batch_start - 1], _keys[batch_start])) {
			deduplicate_sorted(_keys, batch_start);
			return;
		}

		std::vector<Key> incoming_keys(std::make_move_iterator(_keys.begin() + static_cast<difference_type>(batch_start)), std::make_move_iterator(_keys.end()));
		_keys.erase(_keys.begin() + static_cast<difference_type>(batch_start), _keys.end());
		merge_sorted(std::move(incoming_keys));
	}

	void merge_sorted(std::vector<Key>&& incoming_keys)
	{
		if (incoming_keys.empty())
			return;
		if (empty()) {
			deduplicate_sorted(incoming_keys);
			_keys = std::move(incoming_keys);
			return;
		}

		// Everything incoming sorts past the last existing key, so no existing entry moves and none can collide
		// Deduplication runs after the test: it never changes front(), and the merge path below deduplicates as it goes
		if (_compare(_keys.back(), incoming_keys.front())) {
			deduplicate_sorted(incoming_keys);
			const auto original_size = size();
			try {
				_keys.insert(_keys.end(), std::make_move_iterator(incoming_keys.begin()), std::make_move_iterator(incoming_keys.end()));
			} catch (...) {
				if (existing_keys_intact(original_size, incoming_keys.size()))
					_keys.erase(_keys.begin() + static_cast<difference_type>(original_size), _keys.end());
				else
					clear();
				throw;
			}
			return;
		}

		std::vector<Key> merged_keys;
		merged_keys.reserve((std::max)(size() + incoming_keys.size(), _keys.capacity())); // The caller may have reserved more

		auto append_incoming = [&](size_type index) {
			if (merged_keys.empty() || _compare(merged_keys.back(), incoming_keys[index]))
				merged_keys.emplace_back(std::move(incoming_keys[index]));
		};

		auto incoming_index = size_type{ 0 };

		// Everything up to the first existing entry is settled before that entry moves: until then, a throw leaves the container unchanged
		while (incoming_index < incoming_keys.size() && _compare(incoming_keys[incoming_index], _keys.front()))
			append_incoming(incoming_index++);
		if (incoming_index < incoming_keys.size() && !_compare(_keys.front(), incoming_keys[incoming_index])) // A collision: the existing entry wins
			++incoming_index;

		try {
			auto existing_index = size_type{ 0 };
			merged_keys.emplace_back(std::move(_keys[existing_index++]));
			while (existing_index < size() && incoming_index < incoming_keys.size()) {
				if (_compare(_keys[existing_index], incoming_keys[incoming_index])) {
					merged_keys.emplace_back(std::move(_keys[existing_index++]));
				} else if (_compare(incoming_keys[incoming_index], _keys[existing_index])) {
					append_incoming(incoming_index++);
				} else {
					merged_keys.emplace_back(std::move(_keys[existing_index++]));
					++incoming_index;
				}
			}
			while (existing_index < size())
				merged_keys.emplace_back(std::move(_keys[existing_index++]));
			while (incoming_index < incoming_keys.size())
				append_incoming(incoming_index++);
		} catch (...) {
			clear();
			throw;
		}

		_keys = std::move(merged_keys);
	}

	std::vector<Key> _keys;
	NO_UNIQUE_ADDRESS Compare _compare{};
	// The number of entries from before begin_batch(): only these are ordered until the batch ends
	size_type _batch_start = no_batch;
};

// Compare defaults to the class's transparent std::less<>, not to std::set's std::less<key>: deduction keeps heterogeneous lookup
template <typename InputIterator, typename Compare = std::less<>>
flat_set(InputIterator, InputIterator, Compare = Compare()) -> flat_set<typename std::iterator_traits<InputIterator>::value_type, Compare>;

template <typename Key, typename Compare = std::less<>>
flat_set(std::initializer_list<Key>, Compare = Compare()) -> flat_set<Key, Compare>;
