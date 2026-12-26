#pragma once

#include "../compiler/compiler_hints.h"
#include "../compiler/compiler_warnings_control.h"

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
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

STORE_COMPILER_WARNINGS
// The results of <=> are compared with a literal 0. Not with std::is_lt() and std::is_eq(): MSVC compiles these to different code.
DISABLE_CLANG_GCC_WARNING("-Wzero-as-null-pointer-constant")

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

	// Weaker than std::input_iterator on purpose: in C++20, an iterator that returns a pair of references to move-only values does not satisfy that
	template <typename T>
	concept Iterator = requires(T iterator) { *iterator; ++iterator; };

	template <typename T, typename... Types>
	concept OneOf = (std::same_as<T, Types> || ...);

	// The standard comparators convert a negative integer to a huge unsigned one when the other side is unsigned
	template <typename Compare, typename Left, typename Right>
	[[nodiscard]] constexpr bool ordered_before(const Compare& compare, const Left& left, const Right& right)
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

	template <typename Compare, typename Key>
	concept StandardLess = OneOf<Compare, std::less<>, std::less<Key>, std::ranges::less>;

	template <typename Compare, typename Key>
	concept StandardGreater = OneOf<Compare, std::greater<>, std::greater<Key>, std::ranges::greater>;

	// True when a comparison takes about one instruction and reads no memory beyond the two values
	// Only the standard comparators: any other may read memory, whatever the key type
	template <typename Key, typename Compare, typename SearchedKey>
	concept ComparesInRegisters = std::is_scalar_v<Key> && std::is_scalar_v<SearchedKey> && (StandardLess<Compare, Key> || StandardGreater<Compare, Key>);

	// True when one <=> of a stored key and a searched one replaces two calls of the comparator
	// Requires <=> to give the same order as the comparator, also when a program specializes std::less for its key type
	// Not for a partial ordering: < and <=> disagree on unordered values
	// The comparator must accept the argument too: std::ranges::less rejects some that <=> takes, and only the asserts of a debug build call it
	template <typename Key, typename Compare, typename SearchedKey>
	concept ThreeWayReplacesComparator = (StandardLess<Compare, Key> || StandardGreater<Compare, Key>)
		&& requires(const Compare& compare, const Key& stored, const SearchedKey& searched) {
			compare(stored, searched);
			{ stored <=> searched } -> OneOf<std::strong_ordering, std::weak_ordering>;
		};

	// Compared by address. The conversion to bool rules out a text class that const char* converts to: such a class compares with nullptr too
	template <typename T>
	concept SmartPointer = std::is_constructible_v<bool, const T&> && requires(const T& value) { { value == nullptr } -> std::convertible_to<bool>; };

	// True when a comparison of two such values is expected to take a few instructions. A guess: the type does not show it
	//   - false for a range, such as std::string_view: compared element by element
	//   - true for a smart pointer
	//   - false for any other class that is not copied trivially: may own what it compares, such as a text
	// Wrongly true for a small class that is copied trivially and compares text, such as std::type_index: slower than the comparator on large maps
	// Not std::is_trivially_copyable: std::pair of two numbers has that property in MSVC's library only
	template <typename T>
	[[nodiscard]] consteval bool compares_quickly()
	{
		if constexpr (std::ranges::range<T> || sizeof(T) > 2 * sizeof(void*))
			return false;
		else if constexpr (std::is_trivially_copy_constructible_v<T> || SmartPointer<T>)
			return true;
		else if constexpr (requires { std::tuple_size<T>::value; }) // std::tuple of two numbers is not copied trivially in MSVC's library
			return []<std::size_t... Index>(std::index_sequence<Index...>) {
				return (compares_quickly<std::remove_cvref_t<std::tuple_element_t<Index, T>>>() && ...);
			}(std::make_index_sequence<std::tuple_size_v<T>>{});
		else
			return false;
	}

	// Not for scalar keys: MSVC compiles <=> of two numbers to slower code than <
	template <typename Key, typename Compare, typename SearchedKey>
	concept ThreeWaySearchWithoutJumps = ThreeWayReplacesComparator<Key, Compare, SearchedKey> && !std::is_scalar_v<Key>
		&& compares_quickly<Key>() && compares_quickly<SearchedKey>();

	// For keys whose comparison may be long: ranges, and those that own something
	template <typename Key, typename Compare, typename SearchedKey>
	concept ThreeWaySearchWithJumps = ThreeWayReplacesComparator<Key, Compare, SearchedKey> && !ThreeWaySearchWithoutJumps<Key, Compare, SearchedKey>
		&& (std::ranges::range<Key> || !std::is_trivially_copy_constructible_v<Key>);

	// Moves the pointer when the condition is true. Must be compiled to a conditional move for every compiler, target and key type
	// Run scripts/check_search_codegen.py after any change here or to the loops that call it. See "The selection step" in container/performance.md
	// An if statement is not the same: MSVC 19.52 and GCC 14 compile it to a jump for std::pair and std::tuple keys
	template <typename T>
	FORCE_INLINE constexpr void advance_without_jump(const T*& pointer, std::size_t distance, bool condition)
	{
		if (std::is_constant_evaluated()) { // The empty statements below are not constant expressions
			pointer += condition ? distance : 0;
			return;
		}

	#if defined __clang__ && defined __aarch64__
		// At -O3, Clang compiles the plain selection to a jump, in spite of the hint. The empty statement hides from it how next is computed
		const T* next = pointer + distance;
		__asm__("" : "+r"(next));
		pointer = UNPREDICTABLE(condition) ? next : pointer;
	#elif defined __GNUC__ && !defined __clang__ && defined __x86_64__
		// GCC compiles the plain selection to a jump, in spite of the hint. The mask is the fastest form, but gets a jump for some class keys
		if constexpr (std::is_scalar_v<T>)
			pointer += (0 - static_cast<std::size_t>(condition)) & distance;
		else {
			// The empty statement hides from GCC how the condition is computed
			__asm__("" : "+q"(condition));
			pointer += UNPREDICTABLE(condition) ? distance : 0;
		}
	#else
		pointer += UNPREDICTABLE(condition) ? distance : 0;
	#endif
	}

	// Less when the comparator puts the stored key first
	template <typename Compare, typename Key, typename SearchedKey>
	[[nodiscard]] FORCE_INLINE constexpr auto three_way_order(const Key& stored, const SearchedKey& searched)
	{
		if constexpr (StandardLess<Compare, Key>)
			return stored <=> searched;
		else
			return 0 <=> (stored <=> searched);
	}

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

	// Takes std::forward<Entry>(entry).second, and returns it with the value category that std::get gives it for a pair
	// The two differ for a member that is an rvalue reference: the expression is an lvalue even if the entry is not
	// The argument must not be entry.second: a member that is a bit-field binds to a reference only as an rvalue
	template <typename Entry, typename Member, typename T>
	[[nodiscard]] constexpr decltype(auto) forward_member(T&& member) noexcept
	{
		if constexpr (std::is_rvalue_reference_v<Member> && !std::is_lvalue_reference_v<Entry>)
			return static_cast<Member>(member);
		else
			return std::forward<T>(member);
	}

	// Tests what the conversion to a pair constructs: a copy constructor may accept a mutable value only
	template <typename Key, typename Mapped, typename MappedReference>
	concept CopyableEntry = std::is_copy_constructible_v<Key> && std::is_constructible_v<Mapped, const MappedReference&>;

	template <typename Key, typename Mapped, typename MappedReference>
	struct flat_map_reference
	{
		const Key& first;
		MappedReference second;

		[[nodiscard]] constexpr const Key& key() const noexcept { return first; }
		// By value for std::vector<bool>, whose reference is an object: a reference to second would dangle with the entry
		[[nodiscard]] constexpr std::remove_const_t<MappedReference> value() const noexcept { return second; }

		constexpr operator std::pair<Key, Mapped>() const requires CopyableEntry<Key, Mapped, MappedReference> { return { first, second }; }
		constexpr operator std::pair<const Key, Mapped>() const requires CopyableEntry<Key, Mapped, MappedReference> { return { first, second }; }

		// From a mutable entry to a read-only one
		template <typename OtherMappedReference>
			requires (!std::same_as<OtherMappedReference, MappedReference> && std::convertible_to<MappedReference, OtherMappedReference>)
		constexpr operator flat_map_reference<Key, Mapped, OtherMappedReference>() const noexcept { return { first, second }; }

		template <typename OtherMappedReference>
		[[nodiscard]] friend constexpr bool operator==(const flat_map_reference& left, const flat_map_reference<Key, Mapped, OtherMappedReference>& right)
		{
			return left.first == right.first && left.second == right.second;
		}

		template <typename OtherKey, typename OtherMapped>
		[[nodiscard]] friend constexpr bool operator==(const flat_map_reference& left, const std::pair<OtherKey, OtherMapped>& right)
		{
			return left.first == right.first && left.second == right.second;
		}

		template <typename OtherKey, typename OtherMapped>
		[[nodiscard]] friend constexpr bool operator==(const std::pair<OtherKey, OtherMapped>& left, const flat_map_reference& right)
		{
			return right == left;
		}
	};

	// What std::common_reference gives for an entry and a std::pair, if a pair can't be the common type because it can't be copied
	// The iterator concepts of the standard require such a type
	// PairKey: Key, or const Key as in the entries of std::map
	template <typename Key, typename Mapped, typename MappedReference>
	struct flat_map_common_reference : flat_map_reference<Key, Mapped, MappedReference>
	{
		using base = flat_map_reference<Key, Mapped, MappedReference>;

		template <typename OtherMappedReference>
			requires std::convertible_to<const OtherMappedReference&, MappedReference>
		flat_map_common_reference(const flat_map_reference<Key, Mapped, OtherMappedReference>& entry) noexcept: base{ entry.first, entry.second } {}

		template <typename PairKey> requires std::same_as<std::remove_const_t<PairKey>, Key>
		flat_map_common_reference(std::pair<PairKey, Mapped>& pair) noexcept: base{ pair.first, pair.second } {}

		template <typename PairKey> requires (std::same_as<std::remove_const_t<PairKey>, Key> && std::convertible_to<const Mapped&, MappedReference>)
		flat_map_common_reference(const std::pair<PairKey, Mapped>& pair) noexcept: base{ pair.first, pair.second } {}
	};

	// PairMapped: the pair's second type, const and a reference as the pair is
	template <typename Key, typename Mapped, typename MappedReference, typename PairKey, typename PairMapped>
		requires (std::same_as<std::remove_const_t<PairKey>, Key> && !(CopyableEntry<Key, Mapped, MappedReference> && std::is_copy_constructible_v<Mapped>))
	using flat_map_common_reference_t = flat_map_common_reference<Key, Mapped, std::common_reference_t<MappedReference, PairMapped>>;

	template <typename Reference>
	class flat_map_arrow_proxy
	{
	public:
		constexpr explicit flat_map_arrow_proxy(Reference reference): _reference(std::move(reference)) {}

		[[nodiscard]] constexpr Reference* operator->() noexcept { return &_reference; }
		[[nodiscard]] constexpr const Reference* operator->() const noexcept { return &_reference; }

	private:
		Reference _reference;
	};

	// The iterators of flat_map and static_flat_map. Map must befriend this struct. Storage is the map's: Map is incomplete when an iterator class is instantiated
	// Members of a struct: argument-dependent lookup on a class template of the namespace would reach the functions in the namespace of the key
	template <typename Map, typename Storage>
	struct flat_map_iterators
	{
		template <bool IsConst>
		class basic_iterator
		{
		private:
			using Key = typename Storage::key_type;
			using Mapped = typename Storage::mapped_type;
			using container_type = std::conditional_t<IsConst, const Map, Map>;
			using mapped_reference = std::conditional_t<IsConst, typename Storage::const_mapped_reference, typename Storage::mapped_reference>;
			using size_type = typename Storage::size_type;

		public:
			using iterator_category = std::random_access_iterator_tag;
			using iterator_concept = std::random_access_iterator_tag;
			using value_type = std::pair<Key, Mapped>;
			using difference_type = typename Storage::difference_type;
			// The const matters for std::vector<bool>, whose const_reference can be a plain bool: a write to it would be lost
			using reference = flat_map_reference<Key, Mapped, std::conditional_t<IsConst, const mapped_reference, mapped_reference>>;
			using pointer = flat_map_arrow_proxy<reference>;

			constexpr basic_iterator() noexcept = default;

			template <bool OtherConst> requires (IsConst && !OtherConst)
			constexpr basic_iterator(const basic_iterator<OtherConst>& other) noexcept: _container(other._container), _index(other._index) {}

			[[nodiscard]] constexpr reference operator*() const
			{
				assert_dereferenceable();
				return { _container->_keys[_index], _container->_values[_index] };
			}

			[[nodiscard]] constexpr pointer operator->() const { return pointer(**this); }
			[[nodiscard]] constexpr reference operator[](difference_type offset) const { return *(*this + offset); }

			[[nodiscard]] constexpr const Key& key() const
			{
				assert_dereferenceable();
				return _container->_keys[_index];
			}

			[[nodiscard]] constexpr mapped_reference value() const
			{
				assert_dereferenceable();
				return _container->_values[_index];
			}

			constexpr basic_iterator& operator++() noexcept { ++_index; return *this; }
			constexpr basic_iterator operator++(int) noexcept { const auto old = *this; ++*this; return old; }
			constexpr basic_iterator& operator--() noexcept { --_index; return *this; }
			constexpr basic_iterator operator--(int) noexcept { const auto old = *this; --*this; return old; }
			constexpr basic_iterator& operator+=(difference_type offset) noexcept { _index = static_cast<size_type>(static_cast<difference_type>(_index) + offset); return *this; }
			constexpr basic_iterator& operator-=(difference_type offset) noexcept { return *this += -offset; }

			[[nodiscard]] friend constexpr basic_iterator operator+(basic_iterator iterator, difference_type offset) noexcept { iterator += offset; return iterator; }
			[[nodiscard]] friend constexpr basic_iterator operator+(difference_type offset, basic_iterator iterator) noexcept { iterator += offset; return iterator; }
			[[nodiscard]] friend constexpr basic_iterator operator-(basic_iterator iterator, difference_type offset) noexcept { iterator -= offset; return iterator; }

			template <bool OtherConst>
			[[nodiscard]] constexpr difference_type operator-(const basic_iterator<OtherConst>& other) const noexcept
			{
				assert(_container == other._container);
				return static_cast<difference_type>(_index) - static_cast<difference_type>(other._index);
			}

			template <bool OtherConst>
			[[nodiscard]] constexpr bool operator==(const basic_iterator<OtherConst>& other) const noexcept
			{
				assert(_container == other._container);
				return _index == other._index;
			}

			template <bool OtherConst>
			[[nodiscard]] constexpr bool operator!=(const basic_iterator<OtherConst>& other) const noexcept { return !(*this == other); }

			template <bool OtherConst>
			[[nodiscard]] constexpr bool operator<(const basic_iterator<OtherConst>& other) const noexcept
			{
				assert(_container == other._container);
				return _index < other._index;
			}

			template <bool OtherConst>
			[[nodiscard]] constexpr bool operator>(const basic_iterator<OtherConst>& other) const noexcept { return other < *this; }

			template <bool OtherConst>
			[[nodiscard]] constexpr bool operator<=(const basic_iterator<OtherConst>& other) const noexcept { return !(other < *this); }

			template <bool OtherConst>
			[[nodiscard]] constexpr bool operator>=(const basic_iterator<OtherConst>& other) const noexcept { return !(*this < other); }

		private:
			friend Map;
			template <bool> friend class basic_iterator;

			// A template, so that a literal 0 is not taken for a pointer: in erase({ 0, 1 }), the braces are a key
			template <std::convertible_to<container_type*> Container>
			constexpr basic_iterator(Container container, size_type index) noexcept: _container(container), _index(index) {}

			constexpr void assert_dereferenceable() const
			{
				assert(_container != nullptr);
				assert(!_container->batch_open());
				assert(_index < _container->size());
			}

			container_type* _container = nullptr;
			size_type _index = 0;
		};
	};

	// A new entry for a merge: the one at incoming_index of the incoming entries, to go in front of the existing one at position
	struct insertion
	{
		std::size_t incoming_index;
		std::size_t position;
	};

	// Merges into a vector that has room for the new elements: neither allocates nor moves an element in front of the first position
	// The insertions must be in ascending order, as in merge_into()
	template <typename T>
	void merge_in_place(std::vector<T>& existing, std::vector<T>& incoming, const std::vector<insertion>& insertions)
	{
		assert(existing.capacity() - existing.size() >= insertions.size());

		// Finds what the places past the current end receive: they are yet to be created, all others are assigned to
		const auto original_size = existing.size();
		auto existing_left = original_size;
		auto insertions_left = insertions.size();
		for (auto places = insertions.size(); places != 0; --places) {
			if (insertions[insertions_left - 1].position == existing_left)
				--insertions_left;
			else
				--existing_left;
		}

		auto next = insertions_left;
		for (auto index = existing_left; ; ++index) {
			for (; next != insertions.size() && insertions[next].position == index; ++next)
				existing.push_back(std::move(incoming[insertions[next].incoming_index]));
			if (index == original_size)
				break;
			existing.push_back(std::move(existing[index]));
		}

		// From the back: every element moves once, straight to its place
		const auto at = [&existing](std::size_t index) { return existing.begin() + static_cast<typename std::vector<T>::difference_type>(index); };
		while (insertions_left != 0) {
			--insertions_left;
			const auto [incoming_index, position] = insertions[insertions_left];
			std::move_backward(at(position), at(existing_left), at(existing_left + insertions_left + 1));
			existing[position + insertions_left] = std::move(incoming[incoming_index]);
			existing_left = position;
		}
	}

	// Merges into another vector, which must have room for everything
	// merged may already hold some of the first new elements, but only ones with position 0
	template <typename T>
	void merge_into(std::vector<T>& merged, std::vector<T>& existing, std::vector<T>& incoming, const std::vector<insertion>& insertions)
	{
		assert(merged.capacity() >= existing.size() + insertions.size());

		const auto append_existing = [&](std::size_t first, std::size_t last) {
			const auto begin = std::make_move_iterator(existing.begin());
			using difference_type = typename std::vector<T>::difference_type;
			merged.insert(merged.end(), begin + static_cast<difference_type>(first), begin + static_cast<difference_type>(last));
		};

		auto existing_index = std::size_t{ 0 };
		for (auto next = merged.size(); next < insertions.size(); ++next) {
			const auto [incoming_index, position] = insertions[next];
			append_existing(existing_index, position);
			merged.push_back(std::move(incoming[incoming_index]));
			existing_index = position;
		}
		append_existing(existing_index, existing.size());
	}

	// What differs in storage between the two containers: one vector, or two that are kept in step
	// Entry i consists of element i of every vector
	// The type properties are functions: MSVC 14.44 evaluates a constant with the class, when Mapped can still be incomplete
	template <typename Key>
	struct key_storage
	{
		using size_type = typename std::vector<Key>::size_type;
		using difference_type = typename std::vector<Key>::difference_type;

		[[nodiscard]] static consteval bool nothrow_movable() { return NothrowMovable<Key>; }
		[[nodiscard]] static consteval bool relocates_safely() { return RelocatesSafely<Key>; }
		[[nodiscard]] static consteval bool cheap_to_copy() { return CheapToCopy<Key>; }

		std::vector<Key> _keys;

		// What the predicate of erase_if() takes
		[[nodiscard]] const Key& entry(size_type index) const { return _keys[index]; }

		[[nodiscard]] size_type smallest_capacity() const noexcept { return _keys.capacity(); }
		[[nodiscard]] bool vectors_in_step() const noexcept { return true; }

		void clear_entries() noexcept { _keys.clear(); }
		void swap_entries(key_storage& other) noexcept { _keys.swap(other._keys); }
		void shrink_entries_to_fit() { _keys.shrink_to_fit(); }
		void reserve_entries(size_type count) { _keys.reserve(count); }
		void reserve_entries_for_append(size_type count) { _keys.reserve(FlatContainerInternal::capacity_for_append(_keys, count)); }
		// As if other grew by count entries
		void reserve_entries_grown(const key_storage& other, size_type count) { _keys.reserve(FlatContainerInternal::capacity_for_append(other._keys, count)); }

		void merge_entries_in_place(key_storage& incoming, const std::vector<insertion>& insertions) { FlatContainerInternal::merge_in_place(_keys, incoming._keys, insertions); }

		void merge_entries_into(key_storage& merged, key_storage& incoming, const std::vector<insertion>& insertions)
		{
			FlatContainerInternal::merge_into(merged._keys, _keys, incoming._keys, insertions);
		}

		// Used in loops over all entries, where MSVC would leave the move assignment of std::string as a call
		// TODO: restore FORCE_INLINE_CALLS here and in key_value_storage when MSVC stops crashing with QByteArray
		// C1001 under /GL when it force-inlines a dllimport function that calls another function, seen in MSVC 14.44 and 14.52
		FORCE_INLINE void move_entry(size_type to, size_type from) { /*FORCE_INLINE_CALLS*/ { _keys[to] = std::move(_keys[from]); } }
		FORCE_INLINE void append_entry_from(key_storage& source, size_type index) { _keys.emplace_back(std::move(source._keys[index])); }

		void append_all_from(key_storage& source)
		{
			_keys.insert(_keys.end(), std::make_move_iterator(source._keys.begin()), std::make_move_iterator(source._keys.end()));
		}

		void truncate(size_type new_size) { _keys.erase(_keys.begin() + static_cast<difference_type>(new_size), _keys.end()); }
	};

	template <typename Key, typename Mapped>
	struct key_value_storage
	{
		using key_type = Key;
		using mapped_type = Mapped;
		using mapped_reference = typename std::vector<Mapped>::reference;
		using const_mapped_reference = typename std::vector<Mapped>::const_reference;
		using size_type = typename std::vector<Key>::size_type;
		using difference_type = typename std::vector<Key>::difference_type;

		[[nodiscard]] static consteval bool nothrow_movable() { return NothrowMovable<Key> && NothrowMovable<Mapped>; }
		[[nodiscard]] static consteval bool relocates_safely() { return RelocatesSafely<Key> && RelocatesSafely<Mapped>; }
		[[nodiscard]] static consteval bool cheap_to_copy() { return CheapToCopy<Key> && CheapToCopy<Mapped>; }

		std::vector<Key> _keys;
		std::vector<Mapped> _values;

		// What the predicate of erase_if() takes: the same type as flat_map::const_reference
		[[nodiscard]] flat_map_reference<Key, Mapped, const typename std::vector<Mapped>::const_reference> entry(size_type index) const { return { _keys[index], _values[index] }; }

		[[nodiscard]] size_type smallest_capacity() const noexcept { return (std::min)(_keys.capacity(), _values.capacity()); }
		[[nodiscard]] bool vectors_in_step() const noexcept { return _keys.size() == _values.size(); }

		void clear_entries() noexcept
		{
			_keys.clear();
			_values.clear();
		}

		void swap_entries(key_value_storage& other) noexcept
		{
			_keys.swap(other._keys);
			_values.swap(other._values);
		}

		void shrink_entries_to_fit()
		{
			_keys.shrink_to_fit();
			_values.shrink_to_fit();
		}

		void reserve_entries(size_type count)
		{
			_keys.reserve(count);
			_values.reserve(count);
		}

		void reserve_entries_for_append(size_type count)
		{
			_keys.reserve(FlatContainerInternal::capacity_for_append(_keys, count));
			_values.reserve(FlatContainerInternal::capacity_for_append(_values, count));
		}

		// As if other grew by count entries
		void reserve_entries_grown(const key_value_storage& other, size_type count)
		{
			_keys.reserve(FlatContainerInternal::capacity_for_append(other._keys, count));
			_values.reserve(FlatContainerInternal::capacity_for_append(other._values, count));
		}

		void merge_entries_in_place(key_value_storage& incoming, const std::vector<insertion>& insertions)
		{
			FlatContainerInternal::merge_in_place(_keys, incoming._keys, insertions);
			FlatContainerInternal::merge_in_place(_values, incoming._values, insertions);
		}

		void merge_entries_into(key_value_storage& merged, key_value_storage& incoming, const std::vector<insertion>& insertions)
		{
			FlatContainerInternal::merge_into(merged._keys, _keys, incoming._keys, insertions);
			FlatContainerInternal::merge_into(merged._values, _values, incoming._values, insertions);
		}

		// See key_storage
		FORCE_INLINE void move_entry(size_type to, size_type from)
		{
			/*FORCE_INLINE_CALLS*/ {
				_keys[to] = std::move(_keys[from]);
				_values[to] = std::move(_values[from]);
			}
		}

		FORCE_INLINE void append_entry_from(key_value_storage& source, size_type index)
		{
			_keys.emplace_back(std::move(source._keys[index]));
			_values.emplace_back(std::move(source._values[index]));
		}

		void append_all_from(key_value_storage& source)
		{
			_keys.insert(_keys.end(), std::make_move_iterator(source._keys.begin()), std::make_move_iterator(source._keys.end()));
			_values.insert(_values.end(), std::make_move_iterator(source._values.begin()), std::make_move_iterator(source._values.end()));
		}

		// Also when only one of the vectors has the entries from new_size on
		void truncate(size_type new_size)
		{
			_keys.erase(_keys.begin() + static_cast<difference_type>(new_size), _keys.end());
			_values.erase(_values.begin() + static_cast<difference_type>(new_size), _values.end());
		}
	};

	template <typename Storage>
	constexpr bool has_keys_only = false;
	template <typename Key>
	constexpr bool has_keys_only<key_storage<Key>> = true;

	// Everything that flat_map and flat_set have in common: search, batches, merging, and the state after an exception
	template <typename Key, typename Compare, typename Storage>
	class flat_container_base : protected Storage
	{
	public:
		using size_type = typename std::vector<Key>::size_type;
		using difference_type = typename std::vector<Key>::difference_type;

		[[nodiscard]] constexpr bool empty() const noexcept { return _keys.empty(); }
		[[nodiscard]] constexpr size_type size() const noexcept { return _keys.size(); }
		[[nodiscard]] constexpr bool batch_open() const noexcept { return _batch_start != no_batch; }
		[[nodiscard]] constexpr const Compare& key_comp() const noexcept { return _compare; }

		// Ends an open batch as well
		void clear() noexcept
		{
			this->clear_entries();
			_batch_start = no_batch;
		}

		void reserve(size_type count) { relocate([&] { this->reserve_entries(count); }); }

		void shrink_to_fit()
		{
			assert_not_batching();
			relocate([&] { this->shrink_entries_to_fit(); });
		}

		// Braces construct a Key: with std::string keys, contains({ "a", "b" }) takes the literals as the begin and end of one string, as in std::set
		template <typename Query = Key>
		[[nodiscard]] constexpr bool contains(const Query& key) const { return find_index(key) != size(); }

		template <typename Query = Key>
		[[nodiscard]] constexpr size_type count(const Query& key) const
		{
			const auto [first, last] = equal_range_indices(key);
			return last - first;
		}

		// Ordered operations and iteration are invalid until the batch ends: only the prefix before it stays sorted
		// Three ways out: end_batch() merges the appended tail, abort_batch() discards it, clear() discards everything
		// A batch left open silently breaks lookups wherever the asserts are compiled out: the appended keys are unsorted
		void begin_batch()
		{
			assert_not_batching();
			_batch_start = size();
		}

		// Existing entries win a key collision with the appended tail
		// A throw from a comparison or an allocation leaves the batch open: abort_batch() then restores the state from before begin_batch()
		// A throw from moving an entry may clear the container, which ends the batch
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
			this->truncate(_batch_start);
			_batch_start = no_batch;
		}

	protected:
		using Storage::_keys;

		flat_container_base() = default;
		flat_container_base(const flat_container_base&) = default;

		// The comparator moves too: other needs a new one if a moved-from comparator does not work, as with std::function
		flat_container_base(flat_container_base&& other) noexcept(std::is_nothrow_move_constructible_v<Compare>)
			: Storage(std::move(static_cast<Storage&>(other))), _batch_start(std::exchange(other._batch_start, no_batch)), _compare(std::move(other._compare)) {}

		flat_container_base& operator=(const flat_container_base& other) requires std::is_copy_assignable_v<Compare>
		{
			_compare = other._compare;
			clear_on_throw([&] { static_cast<Storage&>(*this) = other; });
			_batch_start = other._batch_start;
			return *this;
		}

		flat_container_base& operator=(flat_container_base&& other) noexcept(std::is_nothrow_move_assignable_v<Compare>) requires std::is_move_assignable_v<Compare>
		{
			if (this != &other) {
				_compare = std::move(other._compare);
				static_cast<Storage&>(*this) = std::move(static_cast<Storage&>(other));
				_batch_start = other._batch_start;
				other.clear();
			}
			return *this;
		}

		~flat_container_base() = default;

		explicit flat_container_base(Compare compare): _compare(std::move(compare)) {}

		constexpr flat_container_base(Storage storage, Compare compare): Storage(std::move(storage)), _compare(std::move(compare)) { assert(this->vectors_in_step()); }

		// An open batch survives: _batch_start travels with the entries it indexes into
		void swap_with(flat_container_base& other) noexcept(std::is_nothrow_swappable_v<Compare>)
		{
			using std::swap;
			swap(_compare, other._compare); // First: only this can throw
			this->swap_entries(other);
			std::swap(_batch_start, other._batch_start);
		}

		void merge_with(flat_container_base&& other)
		{
			assert(this != &other);
			assert_not_batching();
			other.assert_not_batching();
			assert(FlatContainerInternal::sorted_and_unique(other._keys, _compare));
			// Emptying other up front keeps it empty even when the merge throws partway through moving the entries out
			Storage incoming(std::move(static_cast<Storage&>(other)));
			other.clear();
			merge_sorted(std::move(incoming));
		}

		constexpr void assert_not_batching() const { assert(!batch_open()); }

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

		// For an operation in which only the moves of entries can throw
		// Without a try block for the types that can't: MSVC doesn't inline a function that has one, not even with __forceinline
		template <typename Operation>
		decltype(auto) move_entries(Operation&& operation)
		{
			if constexpr (Storage::nothrow_movable())
				return operation();
			else
				return clear_on_throw(operation);
		}

		// For an operation that may reallocate, without changing any entry
		template <typename Operation>
		void relocate(Operation&& operation)
		{
			if constexpr (Storage::relocates_safely())
				operation();
			else
				clear_on_throw(operation);
		}

		void reserve_for_append(size_type count) { relocate([&] { this->reserve_entries_for_append(count); }); }

		// For the handler of a failed append: true when it can't have damaged any existing entry
		[[nodiscard]] bool existing_entries_intact(size_type original_size, size_type appended_count) const noexcept
		{
			if constexpr (Storage::nothrow_movable())
				return true;
			else
				return this->smallest_capacity() - original_size >= appended_count; // Appended without reallocating
		}

		template <typename Query>
		using search_type = FlatContainerInternal::search_type<Key, Compare, Query>;

		template <typename Query>
		[[nodiscard]] constexpr size_type lower_bound_index(const Query& query) const
		{
			assert_not_batching();
			const search_type<Query>& key = query;
			if constexpr (FlatContainerInternal::ComparesInRegisters<Key, Compare, search_type<Query>>) {
				// No jump depends on a comparison: with keys in no pattern, the CPU mispredicts half of such jumps, which costs more than the step
				// The number of steps depends on the size alone, so the loop's own jump is predicted
				const Key* first = _keys.data();
				size_type count = _keys.size();
				if (count == 0)
					return 0;

				// The lower bound is in [first, first + count]
				while (count > 1) {
					const size_type half = count / 2;
					const bool before = FlatContainerInternal::ordered_before(_compare, first[half - 1], key);
					FlatContainerInternal::advance_without_jump(first, half, before);
					count -= half;
				}
				return static_cast<size_type>(first - _keys.data()) + (FlatContainerInternal::ordered_before(_compare, *first, key) ? 1 : 0);
			} else {
				return static_cast<size_type>(std::lower_bound(_keys.begin(), _keys.end(), key,
					[this](const Key& stored_key, const auto& searched_key) { return FlatContainerInternal::ordered_before(_compare, stored_key, searched_key); }) - _keys.begin());
			}
		}

		template <typename Query>
		[[nodiscard]] constexpr size_type upper_bound_index(const Query& query) const
		{
			assert_not_batching();
			const search_type<Query>& key = query;
			return static_cast<size_type>(std::upper_bound(_keys.begin(), _keys.end(), key,
				[this](const auto& searched_key, const Key& stored_key) { return FlatContainerInternal::ordered_before(_compare, searched_key, stored_key); }) - _keys.begin());
		}

		// Requires index to be at or after the key's lower bound, so only one direction is left to compare
		template <typename SearchedKey>
		[[nodiscard]] constexpr bool matches_at(size_type index, const SearchedKey& key) const
		{
			return index < size() && !FlatContainerInternal::ordered_before(_compare, key, _keys[index]);
		}

		struct key_position
		{
			size_type index; // Of the entry with an equivalent key; without one, of the first entry that sorts after the key
			bool found;
		};

		// For a query that matches several adjacent keys, the first of them
		template <typename Query>
		[[nodiscard]] constexpr key_position position_of_key(const Query& query) const
		{
			const search_type<Query>& key = query;
			if constexpr (FlatContainerInternal::ThreeWaySearchWithoutJumps<Key, Compare, search_type<Query>>) {
				assert_not_batching();
				const Key* first = _keys.data();
				size_type count = _keys.size();
				if (count == 0)
					return { 0, false };

				// As in lower_bound_index()
				// No early exit: under Clang it makes the search for a present key of one number up to 2.3x slower, see container/performance.md
				while (count > 1) {
					const size_type half = count / 2;
					const bool before = FlatContainerInternal::three_way_order<Compare>(first[half - 1], key) < 0;
					FlatContainerInternal::advance_without_jump(first, half, before);
					count -= half;
				}

				// *first sorts before the key only when all keys do, so the entry after it needs no comparison
				const auto order = FlatContainerInternal::three_way_order<Compare>(*first, key);
				return checked_against_comparator({ static_cast<size_type>(first - _keys.data()) + (order < 0 ? 1 : 0), order == 0 }, key);
			} else if constexpr (FlatContainerInternal::ThreeWaySearchWithJumps<Key, Compare, search_type<Query>>) {
				assert_not_batching();
				size_type first = 0;
				size_type count = _keys.size();
				// Both loops must select the next position with a jump: the CPU then starts on a guessed key before the comparison ends
				// With a conditional move, the next key's address waits for the whole comparison, see container/performance.md
				if constexpr (std::same_as<search_type<Query>, Key>) {
					// At most one key is equivalent, so the first hit ends the search
					while (count > 0) {
						const size_type half = count / 2;
						const auto order = FlatContainerInternal::three_way_order<Compare>(_keys[first + half], key);
						if (order == 0)
							return checked_against_comparator({ first + half, true }, key);

						// Not likelier than the other branch: the attribute keeps Clang on x86 from selecting with conditional moves
						if (order < 0) [[likely]] {
							first += half + 1;
							count -= half + 1;
						} else
							count = half;
					}
					return checked_against_comparator({ first, false }, key);
				} else {
					bool found = false;
					while (count > 0) {
						const size_type half = count / 2;
						const auto order = FlatContainerInternal::three_way_order<Compare>(_keys[first + half], key);
						if (order < 0) {
							first += half + 1;
							count -= half + 1;
						} else {
							found = found || order == 0;
							count = half;
						}
					}
					return checked_against_comparator({ first, found }, key);
				}
			} else {
				const auto index = lower_bound_index(key);
				return { index, matches_at(index, key) };
			}
		}

		// For a position found with <=>, which must give the comparator's order
		template <typename SearchedKey>
		[[nodiscard]] FORCE_INLINE constexpr key_position checked_against_comparator(key_position position, [[maybe_unused]] const SearchedKey& key) const
		{
			assert(position.index == lower_bound_index(key) && position.found == matches_at(position.index, key));
			return position;
		}

		template <typename Query>
		[[nodiscard]] constexpr size_type find_index(const Query& query) const
		{
			const auto [index, found] = position_of_key(query);
			return found ? index : size();
		}

		// A transparent comparator can match one query to several adjacent keys
		// Linear in the number of matches: there is usually at most one, and a second binary search would cost more
		template <typename Query>
		[[nodiscard]] constexpr std::pair<size_type, size_type> equal_range_indices(const Query& query) const
		{
			const search_type<Query>& key = query;
			if constexpr (std::same_as<search_type<Query>, Key>) {
				const auto [index, found] = position_of_key(key);
				return { index, index + (found ? 1 : 0) };
			} else {
				const auto first = lower_bound_index(key);
				auto last = first;
				while (matches_at(last, key))
					++last;
				return { first, last };
			}
		}

		// Compacts the vectors in a single pass: erasing one at a time relocates the tail once per removal
		template <typename Predicate>
		size_type erase_entries_if(Predicate& predicate)
		{
			assert_not_batching();

			const auto original_size = size();
			// A copy of a small predicate stays in a register: read through the reference, it would be loaded for every entry
			std::conditional_t<std::is_trivially_copy_constructible_v<Predicate> && CheapToCopy<Predicate>, Predicate, Predicate&> local_predicate(predicate);
			const auto rejected = [&](size_type index) { return static_cast<bool>(local_predicate(this->entry(index))); };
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
				if constexpr (Storage::cheap_to_copy()) {
					if (index < original_size) {
						this->move_entry(kept, index);
						++kept;
						++index;
					}
					// Moves the rejected entries too, for the next kept one to overwrite: when the matches follow no pattern, a branch is mispredicted
					for (; index < original_size; ++index) {
						const bool is_rejected = rejected(index);
						this->move_entry(kept, index);
						kept += static_cast<size_type>(!is_rejected);
					}
				} else {
					for (; index < original_size; index = next_kept(index + 1)) {
						this->move_entry(kept, index);
						++kept;
					}
				}
			} catch (...) {
				clear();
				throw;
			}

			this->truncate(kept);
			return original_size - kept;
		}

		// Never touches _batch_start: end_batch() owns that transition, including restoring it when this throws
		void merge_appended_tail(size_type batch_start)
		{
			if (batch_start == size()) // Nothing was appended, so there is no tail to place
				return;

			if constexpr (has_keys_only<Storage>) {
				// Stable: deduplication then keeps the earliest of several equivalent appended keys
				std::stable_sort(_keys.begin() + static_cast<difference_type>(batch_start), _keys.end(), _compare);

				// The tail is sorted by now, so its smallest key sits at batch_start and one comparison settles the whole question
				// Deduplicating it where it lies is then the whole job: nothing before it moves, and no temporary is built
				if (batch_start == 0 || _compare(_keys[batch_start - 1], _keys[batch_start])) {
					deduplicate_sorted(*this, batch_start);
					return;
				}

				Storage incoming{ std::vector<Key>(std::make_move_iterator(_keys.begin() + static_cast<difference_type>(batch_start)), std::make_move_iterator(_keys.end())) };
				this->truncate(batch_start);
				merge_sorted(std::move(incoming));
			} else {
				// Sorting the tail where it already lies is the whole job: nothing before it moves, and no temporaries are built
				if (tail_sorts_after_prefix(batch_start)) {
					sort_and_deduplicate(batch_start);
					return;
				}

				Storage incoming;
				const auto order = sorted_tail_indices(batch_start);
				incoming.reserve_entries(order.size());
				for (const auto index : order)
					incoming.append_entry_from(*this, index);

				this->truncate(batch_start);
				merge_sorted(std::move(incoming));
			}
		}

		void merge_sorted(Storage&& incoming)
		{
			assert(incoming.vectors_in_step());
			if (incoming._keys.empty())
				return;
			if (empty()) {
				deduplicate_sorted(incoming);
				static_cast<Storage&>(*this) = std::move(incoming);
				return;
			}

			// Everything incoming sorts past the last existing key, so no existing entry moves and none can collide
			if (_compare(_keys.back(), incoming._keys.front())) {
				deduplicate_sorted(incoming);
				const auto original_size = size();
				try {
					this->append_all_from(incoming);
				} catch (...) {
					if (existing_entries_intact(original_size, incoming._keys.size()))
						this->truncate(original_size);
					else
						clear();
					throw;
				}
				return;
			}

			// Both take about the same time with one incoming entry per 16 existing ones, see container/performance.md
			if (incoming._keys.size() <= size() / 16)
				merge_few(incoming);
			else
				merge_many(incoming);
		}

	private:
		static constexpr size_type no_batch = (std::numeric_limits<size_type>::max)();

		// Searches for the place of every incoming entry, then shifts the existing ones behind the first place, in the same storage if it has room
		void merge_few(Storage& incoming)
		{
			// All comparisons come first: until an existing entry moves, a throw leaves the container unchanged
			const auto insertions = find_insertions(incoming);
			if (insertions.empty())
				return;

			// Every existing entry moves before a new one that goes in front of them all: a throw from that last move would lose them
			const bool in_place_is_safe = Storage::nothrow_movable() || insertions.front().position != 0;
			if (in_place_is_safe && this->smallest_capacity() - size() >= insertions.size()) {
				move_entries([&] { this->merge_entries_in_place(incoming, insertions); });
				return;
			}

			Storage merged;
			merged.reserve_entries_grown(*this, insertions.size());
			if constexpr (!Storage::nothrow_movable()) { // A throw from these moves leaves the container unchanged
				for (size_type index = 0; index < insertions.size() && insertions[index].position == 0; ++index)
					merged.append_entry_from(incoming, insertions[index].incoming_index);
			}
			move_entries([&] { this->merge_entries_into(merged, incoming, insertions); });
			static_cast<Storage&>(*this) = std::move(merged);
		}

		// Walks through the existing and the incoming entries side by side, into new storage
		void merge_many(Storage& incoming)
		{
			Storage merged;
			merged.reserve_entries_grown(*this, incoming._keys.size());

			auto append_incoming = [&](size_type index) {
				if (merged._keys.empty() || _compare(merged._keys.back(), incoming._keys[index]))
					merged.append_entry_from(incoming, index);
			};

			auto incoming_index = size_type{ 0 };

			// Everything up to the first existing entry is settled before that entry moves: until then, a throw leaves the container unchanged
			while (incoming_index < incoming._keys.size() && _compare(incoming._keys[incoming_index], _keys.front()))
				append_incoming(incoming_index++);
			if (incoming_index < incoming._keys.size() && !_compare(_keys.front(), incoming._keys[incoming_index])) // A collision: the existing entry wins
				++incoming_index;

			try {
				auto existing_index = size_type{ 0 };
				merged.append_entry_from(*this, existing_index++);
				while (existing_index < size() && incoming_index < incoming._keys.size()) {
					if (_compare(_keys[existing_index], incoming._keys[incoming_index])) {
						merged.append_entry_from(*this, existing_index++);
					} else if (_compare(incoming._keys[incoming_index], _keys[existing_index])) {
						append_incoming(incoming_index++);
					} else {
						merged.append_entry_from(*this, existing_index++);
						++incoming_index;
					}
				}
				while (existing_index < size())
					merged.append_entry_from(*this, existing_index++);
				while (incoming_index < incoming._keys.size())
					append_incoming(incoming_index++);
			} catch (...) {
				clear();
				throw;
			}

			static_cast<Storage&>(*this) = std::move(merged);
		}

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

		// The indices of the entries from batch_start on, in the order of their keys
		// Stable: deduplication then keeps the earliest of several equivalent appended keys
		[[nodiscard]] std::vector<size_type> sorted_tail_indices(size_type batch_start) const
		{
			std::vector<size_type> order(size() - batch_start);
			for (size_type index = 0; index < order.size(); ++index)
				order[index] = batch_start + index;
			std::stable_sort(order.begin(), order.end(), [this](size_type left, size_type right) { return _compare(_keys[left], _keys[right]); });
			return order;
		}

		// Sorts and deduplicates [from, size()) in place, leaving anything before it untouched
		// Requires every key at or after from to be greater than the one before it, so no duplicate straddles the boundary
		void sort_and_deduplicate(size_type from)
		{
			// Indexed relative to from but stores absolute indices: order[j] names the element belonging at from + j
			auto order = sorted_tail_indices(from);

			for (size_type start = 0; start < order.size(); ++start) {
				if (order[start] == from + start)
					continue;

				Key key = std::move(_keys[from + start]);
				typename Storage::mapped_type value = std::move(this->_values[from + start]);
				auto destination = start;
				for (;;) {
					const auto source = order[destination];
					order[destination] = from + destination;
					if (source == from + start) {
						_keys[from + destination] = std::move(key);
						this->_values[from + destination] = std::move(value);
						break;
					}
					this->move_entry(from + destination, source);
					destination = source - from;
				}
			}

			deduplicate_sorted(*this, from);
		}

		// The incoming entries that are new, each with its place. Requires incoming to be sorted, with or without duplicates
		// An existing entry wins a collision, and the first of several equivalent incoming ones
		[[nodiscard]] std::vector<insertion> find_insertions(const Storage& incoming) const
		{
			std::vector<insertion> insertions;
			insertions.reserve(incoming._keys.size());

			auto position = lower_bound_index(incoming._keys.front());
			for (size_type index = 0; index < incoming._keys.size(); ++index) {
				const Key& key = incoming._keys[index];
				if (index != 0)
					position = lower_bound_index_from(position, key);
				if (matches_at(position, key))
					continue;
				// Equivalent keys have the same place
				if (!insertions.empty() && insertions.back().position == position && !_compare(incoming._keys[insertions.back().incoming_index], key))
					continue;

				insertions.push_back({ index, position });
			}
			return insertions;
		}

		// Requires every key in front of first to be less than key
		// Doubles its step until it is past the place: a place close to first takes few comparisons, any other up to twice as many as a binary search
		[[nodiscard]] size_type lower_bound_index_from(size_type first, const Key& key) const
		{
			auto probe = first;
			for (size_type step = 1; probe < size() && _compare(_keys[probe], key); step *= 2) {
				first = probe + 1;
				probe += step;
			}

			const auto last = (std::min)(probe, size());
			return static_cast<size_type>(std::lower_bound(_keys.begin() + static_cast<difference_type>(first), _keys.begin() + static_cast<difference_type>(last), key,
				[this](const Key& stored_key, const Key& searched_key) { return _compare(stored_key, searched_key); }) - _keys.begin());
		}

		// Keeps the first of each group of equivalent keys, considering only the entries from from on
		void deduplicate_sorted(Storage& entries, size_type from = 0) const
		{
			if constexpr (has_keys_only<Storage>) {
				// Not the loop below: that one loads the address of the keys for every key, std::unique() reads through iterators
				auto& keys = entries._keys;
				keys.erase(std::unique(keys.begin() + static_cast<difference_type>(from), keys.end(),
					[this](const Key& left, const Key& right) { return !_compare(left, right); }), keys.end());
			} else {
				assert(entries.vectors_in_step());
				auto unique_size = from;
				for (size_type index = from; index < entries._keys.size(); ++index) {
					if (unique_size != from && !_compare(entries._keys[unique_size - 1], entries._keys[index]))
						continue;
					if (unique_size != index)
						entries.move_entry(unique_size, index);
					++unique_size;
				}
				entries.truncate(unique_size);
			}
		}

		// The number of entries from before begin_batch(): only these are ordered until the batch ends
		size_type _batch_start = no_batch;

	protected:
		NO_UNIQUE_ADDRESS Compare _compare{}; // Must be the last member, see the macro
	};

} // namespace FlatContainerInternal

template <typename Key, typename Mapped, typename MappedReference, typename PairKey, template <typename> typename EntryQualifiers, template <typename> typename PairQualifiers>
	requires requires { typename FlatContainerInternal::flat_map_common_reference_t<Key, Mapped, MappedReference, PairKey, PairQualifiers<Mapped>>; }
struct std::basic_common_reference<FlatContainerInternal::flat_map_reference<Key, Mapped, MappedReference>, std::pair<PairKey, Mapped>, EntryQualifiers, PairQualifiers>
{
	using type = FlatContainerInternal::flat_map_common_reference_t<Key, Mapped, MappedReference, PairKey, PairQualifiers<Mapped>>;
};

template <typename Key, typename Mapped, typename MappedReference, typename PairKey, template <typename> typename PairQualifiers, template <typename> typename EntryQualifiers>
	requires requires { typename FlatContainerInternal::flat_map_common_reference_t<Key, Mapped, MappedReference, PairKey, PairQualifiers<Mapped>>; }
struct std::basic_common_reference<std::pair<PairKey, Mapped>, FlatContainerInternal::flat_map_reference<Key, Mapped, MappedReference>, PairQualifiers, EntryQualifiers>
{
	using type = FlatContainerInternal::flat_map_common_reference_t<Key, Mapped, MappedReference, PairKey, PairQualifiers<Mapped>>;
};

// Marks the overloads that adopt a caller's vectors as they are: ordered by the container's comparator, no duplicate keys
struct sorted_unique_t { explicit sorted_unique_t() = default; };
inline constexpr sorted_unique_t sorted_unique{};

template <typename Key, typename Mapped, typename Compare = std::less<>>
class flat_map : public FlatContainerInternal::flat_container_base<Key, Compare, FlatContainerInternal::key_value_storage<Key, Mapped>>
{
	using storage = FlatContainerInternal::key_value_storage<Key, Mapped>;
	using base = FlatContainerInternal::flat_container_base<Key, Compare, storage>;
	using iterators = FlatContainerInternal::flat_map_iterators<flat_map, storage>;
	friend iterators;

	static_assert(!std::is_same_v<Key, bool>, "flat_map: bool keys are not supported, std::vector<bool> stores no bool that a key reference could refer to");

public:
	using key_type = Key;
	using mapped_type = Mapped;
	using value_type = std::pair<Key, Mapped>;
	using key_compare = Compare;
	using size_type = typename base::size_type;
	using difference_type = typename base::difference_type;
	using mapped_reference = typename storage::mapped_reference;
	using const_mapped_reference = typename storage::const_mapped_reference;
	using iterator = typename iterators::template basic_iterator<false>;
	using const_iterator = typename iterators::template basic_iterator<true>;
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
	explicit flat_map(Compare compare): base(std::move(compare)) {}

	template <FlatContainerInternal::Iterator InputIterator>
	flat_map(InputIterator first, InputIterator last, Compare compare = {}): base(std::move(compare)) { insert(first, last); }

	flat_map(std::initializer_list<value_type> values, Compare compare = {}): base(std::move(compare)) { insert(values); }

	// Adopts the vectors untouched: the caller's ordering and uniqueness are asserted, never established
	flat_map(sorted_unique_t, std::vector<Key> keys, std::vector<Mapped> values, Compare compare = {})
		: base({ std::move(keys), std::move(values) }, std::move(compare))
	{
		assert(FlatContainerInternal::sorted_and_unique(_keys, _compare));
	}

	// Sorts and deduplicates in place: the entries never leave the vectors handed in
	flat_map(std::vector<Key> keys, std::vector<Mapped> values, Compare compare = {})
		: base({ std::move(keys), std::move(values) }, std::move(compare))
	{
		merge_appended_tail(0);
	}

	using base::empty;
	using base::size;
	using base::batch_open;
	using base::key_comp;
	using base::clear;
	using base::reserve;
	using base::shrink_to_fit;
	using base::contains;
	using base::count;
	using base::begin_batch;
	using base::end_batch;
	using base::abort_batch;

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
	void merge(flat_map&& other) { base::merge_with(std::move(other)); }

	void swap(flat_map& other) noexcept(std::is_nothrow_swappable_v<Compare>) { base::swap_with(other); }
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

	// Null when there is no such key. Not for bool values: std::vector<bool> stores no bool to point to
	template <typename Query = Key>
	[[nodiscard]] Mapped* find_value(const Query& key) requires (!std::same_as<Mapped, bool>)
	{
		const auto [index, found] = position_of_key(key);
		return found ? _values.data() + index : nullptr;
	}

	template <typename Query = Key>
	[[nodiscard]] const Mapped* find_value(const Query& key) const requires (!std::same_as<Mapped, bool>)
	{
		const auto [index, found] = position_of_key(key);
		return found ? _values.data() + index : nullptr;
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
				append_unsorted(FlatContainerInternal::forward_member<decltype(entry), decltype(entry.first)>(std::forward<decltype(entry)>(entry).first),
					FlatContainerInternal::forward_member<decltype(entry), decltype(entry.second)>(std::forward<decltype(entry)>(entry).second));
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
			const auto [index, found] = position_of_key(key);
			if (found)
				return { iterator(this, index), false };

			insert_entry(index, std::forward<KeyArgument>(key), std::forward<MappedArguments>(mapped_arguments)...);
			return { iterator(this, index), true };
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

	// The predicate takes the same const proxy dereferencing an iterator yields, so it can read but not reorder
	// It must not keep a reference to an entry it has already seen: kept entries move, and others are written over them, while it runs
	template <typename Predicate>
	friend size_type erase_if(flat_map& container, Predicate predicate)
	{
		return container.erase_entries_if(predicate);
	}

	// Move iterators over another flat_map copy its entries, because dereferencing gives an entry of references: merge() moves them
	template <FlatContainerInternal::Iterator InputIterator>
	void insert_sorted(InputIterator first, InputIterator last)
	{
		assert_not_batching();
		FlatContainerInternal::key_value_storage<Key, Mapped> incoming;
		if constexpr (std::forward_iterator<InputIterator>)
			incoming.reserve_entries(static_cast<size_type>(std::distance(first, last)));

		for (; first != last; ++first) {
			auto&& entry = *first; // Read once: the iterator may compute it
			incoming._keys.emplace_back(FlatContainerInternal::forward_member<decltype(entry), decltype(entry.first)>(std::forward<decltype(entry)>(entry).first));
			incoming._values.emplace_back(FlatContainerInternal::forward_member<decltype(entry), decltype(entry.second)>(std::forward<decltype(entry)>(entry).second));
		}
		assert(std::is_sorted(incoming._keys.begin(), incoming._keys.end(), _compare));
		merge_sorted(std::move(incoming));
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

	template <typename KeyArgument = Key, typename MappedArgument>
	void append_unsorted(KeyArgument&& key, MappedArgument&& value)
	{
		assert(batch_open());
		insert_entry(size(), std::forward<KeyArgument>(key), std::forward<MappedArgument>(value));
	}

	void append_unsorted(const value_type& value) { append_unsorted(value.first, value.second); }
	void append_unsorted(value_type&& value) { append_unsorted(std::move(value.first), std::move(value.second)); }

private:
	using base::_keys;
	using base::_values;
	using base::truncate;
	using base::_compare;
	using base::assert_not_batching;
	using base::clear_on_throw;
	using base::move_entries;
	using base::reserve_for_append;
	using base::existing_entries_intact;
	using base::lower_bound_index;
	using base::upper_bound_index;
	using base::find_index;
	using base::position_of_key;
	using base::equal_range_indices;
	using base::erase_entries_if;
	using base::merge_appended_tail;
	using base::merge_sorted;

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

			// A value moved from another entry is lost if appending it to a full map throws: only with a type that can be copied and whose move can throw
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
			// Not the size of the vector that has failed: libc++ leaves it cut off at index. _keys changes first, so if it is longer, it has succeeded
			const auto original_size = _keys.size() > _values.size() ? _keys.size() - 1 : _values.size();
			if (index == original_size && (grows_safely || existing_entries_intact(index, 1)))
				truncate(index);
			else
				clear();
		}
	}
};

// Compare defaults to the class's transparent std::less<>, not to std::map's std::less<key>: deduction keeps heterogeneous lookup
template <typename InputIterator, typename Compare = std::less<>>
flat_map(InputIterator, InputIterator, Compare = Compare())
	-> flat_map<FlatContainerInternal::iterator_key_type<InputIterator>, FlatContainerInternal::iterator_mapped_type<InputIterator>, Compare>;

template <typename Key, typename Mapped, typename Compare = std::less<>>
flat_map(std::initializer_list<std::pair<Key, Mapped>>, Compare = Compare()) -> flat_map<Key, Mapped, Compare>;

template <typename Key, typename Compare = std::less<>>
class flat_set : public FlatContainerInternal::flat_container_base<Key, Compare, FlatContainerInternal::key_storage<Key>>
{
	using base = FlatContainerInternal::flat_container_base<Key, Compare, FlatContainerInternal::key_storage<Key>>;

	static_assert(!std::is_same_v<Key, bool>, "flat_set: bool keys are not supported, std::vector<bool> stores no bool that a key reference could refer to");

public:
	using key_type = Key;
	using value_type = Key;
	using key_compare = Compare;
	using value_compare = Compare;
	using size_type = typename base::size_type;
	using difference_type = typename base::difference_type;
	using reference = const Key&;
	using const_reference = const Key&;
	using const_iterator = typename std::vector<Key>::const_iterator;
	using iterator = const_iterator;
	using const_reverse_iterator = typename std::vector<Key>::const_reverse_iterator;
	using reverse_iterator = const_reverse_iterator;

	flat_set() = default;
	explicit flat_set(Compare compare): base(std::move(compare)) {}

	template <FlatContainerInternal::Iterator InputIterator>
	flat_set(InputIterator first, InputIterator last, Compare compare = {}): base(std::move(compare)) { insert(first, last); }

	flat_set(std::initializer_list<Key> values, Compare compare = {}): base(std::move(compare)) { insert(values); }

	// Adopts the vector untouched: the caller's ordering and uniqueness are asserted, never established
	flat_set(sorted_unique_t, std::vector<Key> keys, Compare compare = {}): base({ std::move(keys) }, std::move(compare))
	{
		assert(FlatContainerInternal::sorted_and_unique(_keys, _compare));
	}

	// Sorts and deduplicates in place: the keys never leave the vector handed in
	explicit flat_set(std::vector<Key> keys, Compare compare = {}): base({ std::move(keys) }, std::move(compare))
	{
		merge_appended_tail(0);
	}

	using base::empty;
	using base::size;
	using base::batch_open;
	using base::key_comp;
	using base::clear;
	using base::reserve;
	using base::shrink_to_fit;
	using base::contains;
	using base::count;
	using base::begin_batch;
	using base::end_batch;
	using base::abort_batch;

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
	void merge(flat_set&& other) { base::merge_with(std::move(other)); }

	void swap(flat_set& other) noexcept(std::is_nothrow_swappable_v<Compare>) { base::swap_with(other); }
	friend void swap(flat_set& left, flat_set& right) noexcept(noexcept(left.swap(right))) { left.swap(right); }

	template <typename Query = Key>
	[[nodiscard]] const_iterator find(const Query& key) const
	{
		const auto index = find_index(key);
		return _keys.begin() + static_cast<difference_type>(index);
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
			const auto [index, found] = position_of_key(key);
			if (found)
				return { _keys.begin() + static_cast<difference_type>(index), false };

			insert_key(index, std::forward<KeyArgument>(key));
			return { _keys.begin() + static_cast<difference_type>(index), true };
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

	// The predicate takes a const key, so it can read but not reorder
	// It must not keep a reference to an entry it has already seen: kept entries move, and others are written over them, while it runs
	template <typename Predicate>
	friend size_type erase_if(flat_set& container, Predicate predicate)
	{
		return container.erase_entries_if(predicate);
	}

	template <FlatContainerInternal::Iterator InputIterator>
	void insert_sorted(InputIterator first, InputIterator last)
	{
		assert_not_batching();
		FlatContainerInternal::key_storage<Key> incoming{ std::vector<Key>(first, last) };
		assert(std::is_sorted(incoming._keys.begin(), incoming._keys.end(), _compare));
		merge_sorted(std::move(incoming));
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

	template <typename KeyArgument = Key>
	void append_unsorted(KeyArgument&& key)
	{
		assert(batch_open());
		append_key(std::forward<KeyArgument>(key));
	}

private:
	using base::_keys;
	using base::_compare;
	using base::assert_not_batching;
	using base::clear_on_throw;
	using base::move_entries;
	using base::reserve_for_append;
	using base::existing_entries_intact;
	using base::lower_bound_index;
	using base::upper_bound_index;
	using base::find_index;
	using base::position_of_key;
	using base::equal_range_indices;
	using base::erase_entries_if;
	using base::merge_appended_tail;
	using base::merge_sorted;

	template <typename KeyArgument>
	void insert_key(size_type index, KeyArgument&& key)
	{
		if constexpr (FlatContainerInternal::NothrowMovable<Key>) { // No try block for the common types, see move_entries()
			_keys.emplace(_keys.begin() + static_cast<difference_type>(index), std::forward<KeyArgument>(key));
		} else {
			const bool is_append = index == size(); // Not in the handler: libc++ leaves the vector cut off at index
			try {
				_keys.emplace(_keys.begin() + static_cast<difference_type>(index), std::forward<KeyArgument>(key));
			} catch (...) {
				if (!is_append || !(FlatContainerInternal::RelocatesSafely<Key> || existing_entries_intact(index, 1)))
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
				if (!existing_entries_intact(size(), 1))
					clear();
				throw;
			}
		}
	}
};

// Compare defaults to the class's transparent std::less<>, not to std::set's std::less<key>: deduction keeps heterogeneous lookup
template <typename InputIterator, typename Compare = std::less<>>
flat_set(InputIterator, InputIterator, Compare = Compare()) -> flat_set<typename std::iterator_traits<InputIterator>::value_type, Compare>;

template <typename Key, typename Compare = std::less<>>
flat_set(std::initializer_list<Key>, Compare = Compare()) -> flat_set<Key, Compare>;

RESTORE_COMPILER_WARNINGS
