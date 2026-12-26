#pragma once

#include "../compiler/compiler_hints.h"
#include "../compiler/compiler_warnings_control.h"

#if defined _MSC_VER
#include <intrin.h> // _tzcnt_u64, _BitScanForward64, _BitScanReverse64
#endif

#include <assert.h>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <new>
#include <string.h>
#include <type_traits>
#include <utility>

STORE_COMPILER_WARNINGS
DISABLE_MSVC_WARNING(4324) // 'Block': structure was padded due to alignment specifier

// A double-ended queue over fixed-size blocks, with erasure and insertion anywhere in the sequence.
//
// Order is block order in the map, then ascending slot index within a block. Each block carries a bitmask of
// occupied slots, so an element is erased by clearing its bit: nothing is relocated and no block is scanned.
//
// The trade against std::deque, which relocates on a middle erase: a push only extends a block's live range
// and never fills a gap inside it, so a block holds its allocation until every element in it is gone. That is
// what keeps sequence order exact while leaving elements where they are - unlike plf::colony and std::hive,
// which reuse erased slots on insertion and are therefore unordered.
//
// Invariants:
//   _size == 0 iff the map holds no blocks: a new block joins the map only once its first element is constructed.
//   The first and the last block of the map hold an element each: an operation that empties an end block releases it,
//   together with the empty blocks next to it. Interior blocks may be empty, and are released only once they are at an end.
//   push_back writes above a block's last live slot and push_front below its first, so neither can land out
//   of sequence. Either may reuse a slot an erasure freed at that end.
//
// Element requirements: destructible and move-constructible. insert() additionally requires a non-throwing
// move: making room in a block relocates part of it, and a throw part-way would leave the sequence broken.
//
// Iterator validity:
//   end() is never invalidated.
//   insert() invalidates every iterator: it can renumber the blocks.
//   The pushes, the pops, erase() and remove_if() invalidate only the iterators to the elements they remove.
//   Swapping or moving the container invalidates every iterator but end(), unlike std::deque: an iterator refers to the container object.
//   References to elements survive every operation but an insert() between two adjacent slots of one block,
//   which makes room by relocating some of that block's elements.
template <typename T, size_t BlockSize = 64>
class chunked_deque
{
	static_assert(BlockSize >= 1 && BlockSize <= 64, "The occupancy mask is one uint64_t per block");

public:
	using value_type = T;
	using size_type = size_t;
	using difference_type = ptrdiff_t;
	using reference = T&;
	using const_reference = const T&;
	using pointer = T*;
	using const_pointer = const T*;

private:
	struct Block
	{
		// A block is either live or on the free chain, never both, so the two share storage.
		union
		{
			uint64_t mask = 0; // Bit i set: slot i holds a live element
			Block* nextFree;
		};
		// Slots are constructed in place, so the array carries T's alignment: sizeof(T) is a multiple of
		// alignof(T), which aligns every slot and not just the first.
		// A class is at least as aligned as its strictest member, so this also makes new Block take the
		// aligned operator new when T is over-aligned.
		alignas(T) std::byte storage[BlockSize * sizeof(T)];

		[[nodiscard]] FORCE_INLINE void* address(size_t slot) noexcept { return storage + slot * sizeof(T); }
		[[nodiscard]] FORCE_INLINE T* pointerTo(size_t slot) noexcept { return std::launder(reinterpret_cast<T*>(address(slot))); }
		[[nodiscard]] FORCE_INLINE const T* pointerTo(size_t slot) const noexcept { return const_cast<Block&>(*this).pointerTo(slot); }
		[[nodiscard]] FORCE_INLINE T& at(size_t slot) noexcept { return *pointerTo(slot); }
		[[nodiscard]] FORCE_INLINE const T& at(size_t slot) const noexcept { return const_cast<Block&>(*this).at(slot); }
	};

	static constexpr FORCE_INLINE uint64_t bitOf(size_t slot) noexcept { return uint64_t{ 1 } << slot; }
	// Bits strictly below / above `slot`. The shift in maskAbove is undefined at slot == 63, hence the branch.
	static constexpr FORCE_INLINE uint64_t maskBelow(size_t slot) noexcept { return bitOf(slot) - 1; }
	static constexpr FORCE_INLINE uint64_t maskAbove(size_t slot) noexcept { return slot >= 63 ? 0 : ~maskBelow(slot + 1); }
	// maskAbove runs to bit 63; every use that can reach past the last slot must be bounded by this.
	static constexpr uint64_t slotsMask = BlockSize == 64 ? ~uint64_t{ 0 } : maskBelow(BlockSize);

	// The slot of end(), with block number 0. No element has this slot, so end() stays the same whatever blocks are added or released.
	// A reserved block number would not do: the numbers wrap around, so a block can get any of them.
	static constexpr size_t endSlot = BlockSize;
	// Far from 0, the block number of end(): the number alone then tells an iterator from end(). Only speed depends on it.
	static constexpr size_t initialBlockNumber = static_cast<size_t>(-1) / 2 + 1;

	// Not std::countr_zero / countl_zero: they handle a zero mask, and MSVC without /arch:AVX2 tests the CPU for tzcnt / lzcnt on every call
	[[nodiscard]] static FORCE_INLINE size_t lowestSlot(uint64_t mask) noexcept
	{
		assert(mask != 0);
#if defined __GNUC__ || defined __clang__ // clang-cl does not define __GNUC__
		return static_cast<size_t>(__builtin_ctzll(mask));
#elif defined _M_X64
		// Not _BitScanForward64: bsf also waits for the old value of its output register, which made for_each over gaps up to 3.6x slower.
		// Needs no CPU check: without BMI the instruction executes as bsf, with the same result for a non-zero mask.
		return static_cast<size_t>(_tzcnt_u64(mask));
#elif defined _M_ARM64
		unsigned long slot;
		_BitScanForward64(&slot, mask);
		return slot;
#else
		return static_cast<size_t>(std::countr_zero(mask));
#endif
	}

	[[nodiscard]] static FORCE_INLINE size_t highestSlot(uint64_t mask) noexcept
	{
		assert(mask != 0);
#if defined __GNUC__ || defined __clang__ // clang-cl does not define __GNUC__
		return 63 - static_cast<size_t>(__builtin_clzll(mask));
#elif defined _M_X64 || defined _M_ARM64
		unsigned long slot;
		_BitScanReverse64(&slot, mask);
		return slot;
#else
		return 63 - static_cast<size_t>(std::countl_zero(mask));
#endif
	}

	// The mask without its lowest run of adjacent live slots: the addition carries through that run and out of its top.
	// Zero when the live slots have no gap between them.
	[[nodiscard]] static FORCE_INLINE uint64_t withoutLowestRun(uint64_t mask) noexcept
	{
		assert(mask != 0);
		return mask & (mask + bitOf(lowestSlot(mask)));
	}

	// The slot of the index-th live element of a block, counting up from the lowest.
	[[nodiscard]] static FORCE_INLINE size_t nthSlot(uint64_t mask, size_t index) noexcept
	{
		assert(index < static_cast<size_t>(std::popcount(mask)));
		// No gap below the element: its slot follows from the index. The shift drops the bits past the index-th slot of the run.
		if (const size_t lowest = lowestSlot(mask); (~(mask >> lowest) << (63 - index)) == 0)
			return lowest + index;

		// Skips the lower 32 slots when the index lies above them: one popcount halves the clearing loop on average
		if (const size_t lowerHalfCount = static_cast<size_t>(std::popcount(mask & 0xFFFF'FFFFu)); index >= lowerHalfCount)
		{
			mask &= ~uint64_t{ 0xFFFF'FFFF };
			index -= lowerHalfCount;
		}

		for (size_t i = 0; i < index; ++i)
			mask &= mask - 1; // Clears the lowest set bit

		return lowestSlot(mask);
	}

public:
	template <bool IsConst>
	class basic_iterator
	{
		friend class chunked_deque;
		using container_type = std::conditional_t<IsConst, const chunked_deque, chunked_deque>;

	public:
		using iterator_category = std::bidirectional_iterator_tag;
		using iterator_concept = std::bidirectional_iterator_tag;
		using value_type = T;
		using difference_type = ptrdiff_t;
		using reference = std::conditional_t<IsConst, const T&, T&>;
		using pointer = std::conditional_t<IsConst, const T*, T*>;

		basic_iterator() noexcept = default;

		template <bool OtherConst> requires (IsConst && !OtherConst)
		basic_iterator(const basic_iterator<OtherConst>& other) noexcept :
			_container{ other._container }, _blockNumber{ other._blockNumber }, _slot{ other._slot }
		{}

		[[nodiscard]] FORCE_INLINE reference operator*() const noexcept
		{
			assert(_slot != endSlot);
			return _container->blockAt(_blockNumber).at(_slot);
		}

		[[nodiscard]] FORCE_INLINE pointer operator->() const noexcept { return &operator*(); }

		FORCE_INLINE basic_iterator& operator++() noexcept
		{
			assert(_slot != endSlot);
			const uint64_t mask = _container->blockAt(_blockNumber).mask;
			// Not redundant with the scan below: a live next slot costs one increment of the slot, where the scan
			// makes every step wait on a shift, an and and a bit scan
			// Needs no bound check: _slot < BlockSize <= 64 keeps the shift defined, and the mask holds no bit past the last slot
			if (((mask >> _slot) & 2) != 0)
			{
				++_slot;
				return *this;
			}

			const uint64_t rest = mask & maskAbove(_slot);
			if (rest != 0)
			{
				_slot = lowestSlot(rest);
				return *this;
			}

			while (++_blockNumber != _container->_endBlock)
			{
				const uint64_t nextMask = _container->blockAt(_blockNumber).mask;
				if (nextMask != 0)
				{
					_slot = lowestSlot(nextMask);
					return *this;
				}
			}

			_blockNumber = 0;
			_slot = endSlot;
			return *this;
		}

		FORCE_INLINE basic_iterator& operator--() noexcept
		{
			if (_slot == endSlot)
			{
				_blockNumber = _container->_endBlock; // Walk back from one past the last block
			}
			else
			{
				const uint64_t mask = _container->blockAt(_blockNumber).mask;
				if ((((mask << 1) >> _slot) & 1) != 0) // The fast path of operator++, mirrored: slot 0 reads the zero shifted in
				{
					--_slot;
					return *this;
				}

				const uint64_t rest = mask & maskBelow(_slot);
				if (rest != 0)
				{
					_slot = highestSlot(rest);
					return *this;
				}
			}

			while (_blockNumber != _container->_firstBlock)
			{
				const uint64_t mask = _container->blockAt(--_blockNumber).mask;
				if (mask != 0)
				{
					_slot = highestSlot(mask);
					return *this;
				}
			}

			assert(false && "Decrementing begin()");
			return *this;
		}

		FORCE_INLINE basic_iterator operator++(int) noexcept { auto copy = *this; ++*this; return copy; }
		FORCE_INLINE basic_iterator operator--(int) noexcept { auto copy = *this; --*this; return copy; }

		template <bool OtherConst>
		[[nodiscard]] FORCE_INLINE bool operator==(const basic_iterator<OtherConst>& other) const noexcept
		{
			// The number first: it is known before the slot, which a step over a gap has to compute. See also initialBlockNumber.
			return _blockNumber == other._blockNumber && _slot == other._slot;
		}

	private:
		basic_iterator(container_type* container, size_t blockNumber, size_t slot) noexcept :
			_container{ container }, _blockNumber{ blockNumber }, _slot{ slot }
		{}

		friend class basic_iterator<!IsConst>;

		container_type* _container = nullptr;
		size_t _blockNumber = 0;
		size_t _slot = 0;
	};

	using iterator = basic_iterator<false>;
	using const_iterator = basic_iterator<true>;

	chunked_deque() noexcept = default;

	// Delegates so that a throwing element copy runs the destructor, which frees what was copied so far
	chunked_deque(const chunked_deque& other) requires std::is_copy_constructible_v<T> :
		chunked_deque{}
	{
		reserveMapCapacity((other._size + BlockSize - 1) / BlockSize);
		for (size_t number = other._firstBlock; number != other._endBlock; ++number)
		{
			const Block& block = other.blockAt(number);
			if constexpr (std::is_trivially_copyable_v<T> && std::is_trivially_copy_constructible_v<T>)
			{
				if (block.mask != 0 && withoutLowestRun(block.mask) == 0)
				{
					const size_t lowest = lowestSlot(block.mask);
					appendTrivialCopies(block.pointerTo(lowest), highestSlot(block.mask) + 1 - lowest);
					continue;
				}
			}

			forEachInBlock(block, [this](const T& item) { push_back(item); });
		}
	}

	chunked_deque(chunked_deque&& other) noexcept
	{
		swap(other);
	}

	chunked_deque& operator=(const chunked_deque& other) requires std::is_copy_constructible_v<T>
	{
		if (this != &other)
		{
			chunked_deque copy{ other };
			swap(copy);
		}

		return *this;
	}

	chunked_deque& operator=(chunked_deque&& other) noexcept
	{
		if (this != &other)
		{
			clear();
			swap(other);
		}

		return *this;
	}

	~chunked_deque() noexcept
	{
		clear();
		releaseFreeBlocks();
		delete[] _map;
	}

	void swap(chunked_deque& other) noexcept
	{
		std::swap(_map, other._map);
		std::swap(_mapCapacity, other._mapCapacity);
		std::swap(_firstBlock, other._firstBlock);
		std::swap(_endBlock, other._endBlock);
		std::swap(_freeBlocks, other._freeBlocks);
		std::swap(_freeBlockCount, other._freeBlockCount);
		std::swap(_retainedBlockLimit, other._retainedBlockLimit);
		std::swap(_size, other._size);
	}

	friend void swap(chunked_deque& a, chunked_deque& b) noexcept { a.swap(b); }

	[[nodiscard]] size_t size() const noexcept { return _size; }
	[[nodiscard]] bool empty() const noexcept { return _size == 0; }

	// Pre-allocates the blocks and the map for elementCount elements, and holds those blocks rather than
	// freeing them when they drain, so that growing to that size by pushes allocates nothing.
	// A bound on pushes only: erasure can strand slots inside a block that no push will ever fill, and
	// insert() adds blocks mid-sequence, so neither is covered.
	void reserve(size_t elementCount)
	{
		const size_t blockCount = blocksFor(elementCount);
		reserveMapCapacity(blockCount);
		if (blockCount > _retainedBlockLimit)
			_retainedBlockLimit = blockCount;

		while (linkedBlockCount() + _freeBlockCount < blockCount)
		{
			Block* block = new Block;
			block->nextFree = _freeBlocks;
			_freeBlocks = block;
			++_freeBlockCount;
		}
	}

	// Frees the blocks held in reserve and stops retaining them. The map keeps its capacity.
	void shrink_to_fit() noexcept
	{
		_retainedBlockLimit = defaultRetainedBlockLimit;
		releaseFreeBlocks();
	}

	// Blocks currently allocated, in use and held in reserve together. There is no capacity() to go with it:
	// an erasure can strand slots that no push will reach, so no element count can be promised.
	[[nodiscard]] size_t allocated_block_count() const noexcept { return linkedBlockCount() + _freeBlockCount; }

	[[nodiscard]] iterator begin() noexcept { const auto [block, slot] = beginPosition(); return { this, block, slot }; }
	[[nodiscard]] const_iterator begin() const noexcept { const auto [block, slot] = beginPosition(); return { this, block, slot }; }
	[[nodiscard]] const_iterator cbegin() const noexcept { return begin(); }

	[[nodiscard]] iterator end() noexcept { return { this, 0, endSlot }; }
	[[nodiscard]] const_iterator end() const noexcept { return { this, 0, endSlot }; }
	[[nodiscard]] const_iterator cend() const noexcept { return end(); }

	[[nodiscard]] FORCE_INLINE T& front() noexcept { Block& block = blockAt(_firstBlock); return block.at(lowestSlot(block.mask)); }
	[[nodiscard]] FORCE_INLINE const T& front() const noexcept { return const_cast<chunked_deque&>(*this).front(); }

	[[nodiscard]] FORCE_INLINE T& back() noexcept { Block& block = blockAt(_endBlock - 1); return block.at(highestSlot(block.mask)); }
	[[nodiscard]] FORCE_INLINE const T& back() const noexcept { return const_cast<chunked_deque&>(*this).back(); }

	// Constant in a container changed only by pushes and pops at its ends: there are no gaps between the elements.
	// Linear in the block count with gaps, which insert(), erase() and remove_if() can lead to: the live elements of every block
	// between the index and the nearer end of the sequence have to be counted.
	[[nodiscard]] FORCE_INLINE T& operator[](size_t index) noexcept { const auto [block, slot] = positionAt(index); return blockAt(block).at(slot); }
	[[nodiscard]] FORCE_INLINE const T& operator[](size_t index) const noexcept { const auto [block, slot] = positionAt(index); return blockAt(block).at(slot); }

	// The iterator to the element at index; end() for index == size().
	// As fast as operator[], where std::next(begin(), index) steps through every element before it.
	[[nodiscard]] FORCE_INLINE iterator nth(size_t index) noexcept
	{
		const auto [block, slot] = positionAtOrEnd(index);
		return { this, block, slot };
	}

	[[nodiscard]] FORCE_INLINE const_iterator nth(size_t index) const noexcept
	{
		const auto [block, slot] = positionAtOrEnd(index);
		return { this, block, slot };
	}

	// Calls func with every element in order. Faster than iterating, above all for small elements: a stretch without gaps is a plain
	// loop over adjacent elements.
	// func must not add or remove elements.
	template <typename Func>
	void for_each(Func func)
	{
		for (size_t number = _firstBlock; number != _endBlock; ++number)
			forEachInBlock(blockAt(number), func);
	}

	template <typename Func>
	void for_each(Func func) const
	{
		for (size_t number = _firstBlock; number != _endBlock; ++number)
			forEachInBlock(blockAt(number), func);
	}

	template <typename... Args>
	FORCE_INLINE T& emplace_back(Args&&... args)
	{
		if (_firstBlock != _endBlock)
		{
			Block& block = blockAt(_endBlock - 1);
			// One past the last live slot, so an append can never land before a live element. Slots above it
			// are dead - an erasure left them - and appending there reclaims them.
			const size_t slot = highestSlot(block.mask) + 1;
			if (slot < BlockSize)
				return construct(block, slot, std::forward<Args>(args)...);
		}

		Block* block = newBlockHolding(0, std::forward<Args>(args)...);
		linkBlockAtBack(block);
		return block->at(0);
	}

	template <typename... Args>
	FORCE_INLINE T& emplace_front(Args&&... args)
	{
		if (_firstBlock == _endBlock)
		{
			// Slot 0, not the top of the block: a container only ever pushed to the back must not pay for the
			// room a push_front would want below.
			Block* block = newBlockHolding(0, std::forward<Args>(args)...);
			linkBlockAtBack(block);
			return block->at(0);
		}

		Block& firstBlock = blockAt(_firstBlock);
		const size_t lowest = lowestSlot(firstBlock.mask);
		if (lowest > 0)
			return construct(firstBlock, lowest - 1, std::forward<Args>(args)...);

		Block* block = newBlockHolding(BlockSize - 1, std::forward<Args>(args)...);
		linkBlockAtFront(block);
		return block->at(BlockSize - 1);
	}

	FORCE_INLINE void push_back(const T& item) { emplace_back(item); }
	FORCE_INLINE void push_back(T&& item) { emplace_back(std::move(item)); }
	FORCE_INLINE void push_front(const T& item) { emplace_front(item); }
	FORCE_INLINE void push_front(T&& item) { emplace_front(std::move(item)); }

	FORCE_INLINE void pop_front() noexcept
	{
		assert(_size != 0);
		Block& block = blockAt(_firstBlock);
		if (destroy(block, lowestSlot(block.mask)) == 0)
			trimFront();
	}

	FORCE_INLINE void pop_back() noexcept
	{
		assert(_size != 0);
		Block& block = blockAt(_endBlock - 1);
		if (destroy(block, highestSlot(block.mask)) == 0)
			trimBack();
	}

	// Returns an iterator to the element after the erased one.
	FORCE_INLINE iterator erase(const_iterator pos) noexcept
	{
		assert(pos != cend());
		iterator next{ this, pos._blockNumber, pos._slot };
		++next;

		if (destroy(blockAt(pos._blockNumber), pos._slot) == 0)
		{
			trimFront();
			trimBack();
		}

		assertInvariants();
		return next;
	}

	// Removes every element matching the predicate; returns how many were removed.
	// Each block is tested in full before its matches are destroyed: if pred throws, that block and those after it are unchanged.
	template <typename Pred>
	size_t remove_if(Pred pred)
	{
		const size_t oldSize = _size;
		for (size_t nextNumber = _firstBlock; nextNumber != _endBlock;)
		{
			const size_t number = nextNumber++;
			Block& block = blockAt(number);
			const uint64_t mask = block.mask;
			if (mask == 0)
				continue;

			uint64_t matches = 0;
			// Not an if: when the matches follow no pattern, mispredicted branches make the pass up to 5x slower
			const auto testSlot = [&](size_t slot) {
				matches |= uint64_t{ static_cast<bool>(pred(std::as_const(block.at(slot)))) } << slot;
			};

			if (withoutLowestRun(mask) == 0)
			{
				const size_t highest = highestSlot(mask);
				for (size_t slot = lowestSlot(mask); slot <= highest; ++slot)
					testSlot(slot);
			}
			else
			{
				forEachSlot(mask, testSlot);
			}

			if (matches == 0)
				continue;

			if constexpr (!std::is_trivially_destructible_v<T>)
				forEachSlot(matches, [&block](size_t slot) { block.at(slot).~T(); });

			block.mask = mask & ~matches;
			_size -= static_cast<size_t>(std::popcount(matches));

			// Not after the loop: pred can throw for a later block, and the first block must hold an element then too
			if (matches == mask && number == _firstBlock)
			{
				trimFront();
				nextNumber = _firstBlock;
			}
		}

		trimBack();
		assertInvariants();
		return oldSize - _size;
	}

	// Inserts before pos: into a free slot next to the insertion point, else into an empty or a new block between pos
	// and the element before it. Two adjacent slots of one block leave no such room: elements of that block are
	// shifted into its nearest free slot, or the block is split.
	template <typename... Args>
	iterator emplace(const_iterator pos, Args&&... args)
	{
		static_assert(std::is_nothrow_move_constructible_v<T>, "insert() relocates part of a block to make room");

		if (pos == cend())
		{
			emplace_back(std::forward<Args>(args)...);
			return backPositionIterator();
		}

		if (pos == cbegin())
		{
			emplace_front(std::forward<Args>(args)...);
			return begin();
		}

		const_iterator predecessor = pos;
		--predecessor;

		const auto constructAt = [&](size_t blockNumber, size_t slot) -> iterator {
			construct(blockAt(blockNumber), slot, std::forward<Args>(args)...);
			assertInvariants();
			return { this, blockNumber, slot };
		};

		if (predecessor._blockNumber == pos._blockNumber)
		{
			// Between two live slots of one block every slot is free, so this fails only when they are adjacent.
			const uint64_t gap = ~blockAt(pos._blockNumber).mask & maskAbove(predecessor._slot) & maskBelow(pos._slot);
			if (gap == 0)
			{
				const Shift shift = shortestShift(blockAt(pos._blockNumber).mask, pos._slot);
				if (shift.elementCount <= maxShiftedElementCount)
					return emplaceByShifting(pos._blockNumber, pos._slot, shift, std::forward<Args>(args)...);

				return emplaceBySplitting(pos._blockNumber, pos._slot, std::forward<Args>(args)...);
			}

			return constructAt(pos._blockNumber, lowestSlot(gap));
		}

		// pos is the first live element of its block and the predecessor the last of an earlier one, so the slots
		// below pos and above the predecessor are all free, and so is every block between the two.
		if (const uint64_t freeBelow = ~blockAt(pos._blockNumber).mask & maskBelow(pos._slot); freeBelow != 0)
			return constructAt(pos._blockNumber, highestSlot(freeBelow));

		if (const uint64_t freeAbove = ~blockAt(predecessor._blockNumber).mask & maskAbove(predecessor._slot) & slotsMask; freeAbove != 0)
			return constructAt(predecessor._blockNumber, lowestSlot(freeAbove));

		// The middle slot leaves room on both sides for further insertions at this point
		constexpr size_t middleSlot = BlockSize / 2;
		const size_t between = predecessor._blockNumber + 1;
		if (between != pos._blockNumber)
			return constructAt(between, middleSlot);

		const size_t newNumber = insertBlockBefore(pos._blockNumber, newBlockHolding(middleSlot, std::forward<Args>(args)...));
		assertInvariants();
		return { this, newNumber, middleSlot };
	}

	iterator insert(const_iterator pos, const T& item) { return emplace(pos, item); }
	iterator insert(const_iterator pos, T&& item) { return emplace(pos, std::move(item)); }

	void clear() noexcept
	{
		for (; _firstBlock != _endBlock; ++_firstBlock)
		{
			Block& block = blockAt(_firstBlock);
			forEachInBlock(block, []([[maybe_unused]] T& item) { item.~T(); });
			block.mask = 0;
			recycleBlock(&block);
		}

		_size = 0;
	}

private:
	[[nodiscard]] FORCE_INLINE size_t linkedBlockCount() const noexcept { return _endBlock - _firstBlock; }

	[[nodiscard]] FORCE_INLINE Block*& mapEntry(size_t number) noexcept { return _map[number & (_mapCapacity - 1)]; }

	[[nodiscard]] FORCE_INLINE Block& blockAt(size_t number) noexcept
	{
		assert(number - _firstBlock < linkedBlockCount());
		return *mapEntry(number);
	}

	[[nodiscard]] FORCE_INLINE const Block& blockAt(size_t number) const noexcept
	{
		return const_cast<chunked_deque&>(*this).blockAt(number);
	}

	[[nodiscard]] FORCE_INLINE std::pair<size_t, size_t> beginPosition() const noexcept
	{
		if (_firstBlock == _endBlock)
			return { 0, endSlot };

		return { _firstBlock, lowestSlot(blockAt(_firstBlock).mask) };
	}

	// With gaps, counts from whichever end of the sequence is nearer to index
	[[nodiscard]] FORCE_INLINE std::pair<size_t, size_t> positionAt(size_t index) const noexcept
	{
		assert(index < _size);
		// Slots counted from the start of the first block
		const size_t firstSlot = lowestSlot(blockAt(_firstBlock).mask);
		const size_t lastSlot = (linkedBlockCount() - 1) * BlockSize + highestSlot(blockAt(_endBlock - 1).mask);
		if (lastSlot - firstSlot + 1 == _size) // No gaps: every slot between the first and the last element is live
			return { _firstBlock + (firstSlot + index) / BlockSize, (firstSlot + index) % BlockSize };

		if (index < _size / 2)
		{
			for (size_t number = _firstBlock; number != _endBlock; ++number)
			{
				const uint64_t mask = blockAt(number).mask;
				// Not redundant with the count below: x86 Clang without -mpopcnt computes a popcount with a dozen instructions, and a
				// full block needs no search for the slot
				if (mask == slotsMask)
				{
					if (index < BlockSize)
						return { number, index };

					index -= BlockSize;
					continue;
				}

				const size_t liveCount = static_cast<size_t>(std::popcount(mask));
				if (index < liveCount)
					return { number, nthSlot(mask, index) };

				index -= liveCount;
			}
		}
		else
		{
			size_t indexFromBack = _size - 1 - index;
			for (size_t number = _endBlock; number != _firstBlock; --number)
			{
				const uint64_t mask = blockAt(number - 1).mask;
				if (mask == slotsMask)
				{
					if (indexFromBack < BlockSize)
						return { number - 1, BlockSize - 1 - indexFromBack };

					indexFromBack -= BlockSize;
					continue;
				}

				const size_t liveCount = static_cast<size_t>(std::popcount(mask));
				if (indexFromBack < liveCount)
					return { number - 1, nthSlot(mask, liveCount - 1 - indexFromBack) };

				indexFromBack -= liveCount;
			}
		}

		return { 0, endSlot };
	}

	[[nodiscard]] FORCE_INLINE std::pair<size_t, size_t> positionAtOrEnd(size_t index) const noexcept
	{
		return index == _size ? std::pair<size_t, size_t>{ 0, endSlot } : positionAt(index);
	}

	[[nodiscard]] iterator backPositionIterator() noexcept
	{
		return { this, _endBlock - 1, highestSlot(blockAt(_endBlock - 1).mask) };
	}

	// Calls func with the slot of every set bit, lowest first
	template <typename Func>
	static FORCE_INLINE void forEachSlot(uint64_t mask, Func&& func)
	{
		while (mask != 0)
		{
			const size_t slot = lowestSlot(mask);
			mask &= mask - 1; // Before the call, not after it: up to 3x faster under MSVC, depending on the element type
			func(slot);
		}
	}

	// BlockType: Block or const Block
	template <typename BlockType, typename Func>
	static FORCE_INLINE void forEachInBlock(BlockType& block, Func&& func)
	{
		const uint64_t mask = block.mask;
		if (mask == 0)
			return;

		if (withoutLowestRun(mask) == 0)
		{
			auto* item = block.pointerTo(lowestSlot(mask));
			ALIGN_LOOP for (auto* const end = block.pointerTo(highestSlot(mask)) + 1; item != end; ++item)
				func(*item);

			return;
		}

		forEachSlot(mask, [&block, &func](size_t slot) { func(block.at(slot)); });
	}

	// push_back of count adjacent elements. Requires reserved map slots for the new blocks.
	void appendTrivialCopies(const T* items, size_t count)
	{
		while (count != 0)
		{
			size_t slot = _firstBlock != _endBlock ? highestSlot(blockAt(_endBlock - 1).mask) + 1 : BlockSize;
			if (slot == BlockSize)
			{
				linkBlockAtBack(acquireBlock());
				slot = 0;
			}

			Block& block = blockAt(_endBlock - 1);
			const size_t copiedCount = count < BlockSize - slot ? count : BlockSize - slot;
			memcpy(block.address(slot), items, copiedCount * sizeof(T));
			block.mask |= (slotsMask >> (BlockSize - copiedCount)) << slot;
			_size += copiedCount;
			items += copiedCount;
			count -= copiedCount;
		}
	}

	template <typename... Args>
	FORCE_INLINE T& construct(Block& block, size_t slot, Args&&... args)
	{
		assert((block.mask & bitOf(slot)) == 0);
		T* item = ::new (block.address(slot)) T(std::forward<Args>(args)...);
		block.mask |= bitOf(slot);
		++_size;
		return *item;
	}

	// Returns the mask of the elements left in the block.
	// Test that value, not block.mask: _size can alias the mask, so the compiler would load it from memory again.
	[[nodiscard]] FORCE_INLINE uint64_t destroy(Block& block, size_t slot) noexcept
	{
		assert((block.mask & bitOf(slot)) != 0);
		block.at(slot).~T();
		const uint64_t remaining = block.mask & ~bitOf(slot);
		block.mask = remaining;
		--_size;
		return remaining;
	}

	// Release the empty blocks at one end. Every removal that can empty an end block must call them: see the invariants.
	FORCE_INLINE void trimFront() noexcept
	{
		while (_firstBlock != _endBlock && blockAt(_firstBlock).mask == 0)
		{
			recycleBlock(&blockAt(_firstBlock));
			++_firstBlock;
		}
	}

	FORCE_INLINE void trimBack() noexcept
	{
		while (_firstBlock != _endBlock && blockAt(_endBlock - 1).mask == 0)
		{
			recycleBlock(&blockAt(_endBlock - 1));
			--_endBlock;
		}
	}

	[[nodiscard]] Block* acquireBlock()
	{
		if (_freeBlocks == nullptr)
			return new Block;

		Block* block = _freeBlocks;
		_freeBlocks = block->nextFree;
		--_freeBlockCount;
		block->mask = 0;
		return block;
	}

	FORCE_INLINE void recycleBlock(Block* block) noexcept
	{
		assert(block->mask == 0);
		if (_freeBlockCount >= _retainedBlockLimit)
		{
			delete block;
			return;
		}

		block->nextFree = _freeBlocks;
		_freeBlocks = block;
		++_freeBlockCount;
	}

	void releaseFreeBlocks() noexcept
	{
		while (_freeBlocks != nullptr)
		{
			Block* block = _freeBlocks;
			_freeBlocks = block->nextFree;
			delete block;
		}

		_freeBlockCount = 0;
	}

	// Two blocks over the exact count: at any moment the front block is filling downwards and the back block
	// upwards, so up to two of them are partly used while the rest are full.
	[[nodiscard]] static size_t blocksFor(size_t elementCount) noexcept
	{
		return elementCount == 0 ? 0 : (elementCount + BlockSize - 1) / BlockSize + 2;
	}

	// Returns a block outside the map holding one element at slot: a throwing constructor leaves the container unchanged.
	// Reserves the caller's map slot first: a block acquired before it would leak if the map's allocation threw.
	// The caller must link the block before anything else touches the container: _size already counts its element.
	template <typename... Args>
	[[nodiscard]] Block* newBlockHolding(size_t slot, Args&&... args)
	{
		reserveMapCapacity(linkedBlockCount() + 1);
		Block* block = acquireBlock();
		try
		{
			construct(*block, slot, std::forward<Args>(args)...);
		}
		catch (...)
		{
			recycleBlock(block);
			throw;
		}

		return block;
	}

	// The pushes link new blocks through these, never through insertBlockBefore: its shifting loops would make emplace_back and
	// emplace_front too large to inline into the caller's loop.
	// Never move the pushes' new-block path out of line instead: a call that receives this makes a local container escape
	// into memory, and every push then reloads the members from the stack.
	FORCE_INLINE void linkBlockAtBack(Block* block) noexcept
	{
		mapEntry(_endBlock) = block;
		++_endBlock;
	}

	FORCE_INLINE void linkBlockAtFront(Block* block) noexcept
	{
		--_firstBlock;
		mapEntry(_firstBlock) = block;
	}

	// Places a block mid-map for insert(), ahead of the block with the given number, or at the back for _endBlock.
	// Renumbers the blocks on the shorter side of it. Returns the number of the placed block. Requires a reserved map slot.
	[[nodiscard]] size_t insertBlockBefore(size_t number, Block* block) noexcept
	{
		assert(linkedBlockCount() < _mapCapacity && number - _firstBlock <= linkedBlockCount());
		if (number - _firstBlock < _endBlock - number)
		{
			--_firstBlock;
			--number;
			for (size_t i = _firstBlock; i != number; ++i)
				mapEntry(i) = mapEntry(i + 1);
		}
		else
		{
			for (size_t i = _endBlock; i != number; --i)
				mapEntry(i) = mapEntry(i - 1);
			++_endBlock;
		}

		mapEntry(number) = block;
		return number;
	}

	// Only the pointer map is ever copied wholesale - one word per block, against a block of elements that
	// never moves.
	void reserveMapCapacity(size_t requiredCapacity)
	{
		if (requiredCapacity <= _mapCapacity)
			return;

		size_t newCapacity = _mapCapacity == 0 ? 4 : _mapCapacity * 2;
		while (newCapacity < requiredCapacity)
			newCapacity *= 2;

		Block** newMap = new Block*[newCapacity];
		for (size_t number = _firstBlock; number != _endBlock; ++number)
			newMap[number & (newCapacity - 1)] = mapEntry(number);

		delete[] _map;
		_map = newMap;
		_mapCapacity = newCapacity;
	}

	// Leaves the masks to the caller
	static FORCE_INLINE void relocateElement(void* to, T& item) noexcept
	{
		::new (to) T(std::move(item));
		item.~T();
	}

	// Moves the elements of `from` in `movedSlots` into `to`, at consecutive slots from firstSlot, keeping their order.
	static void relocateInto(Block& to, size_t firstSlot, Block& from, uint64_t movedSlots) noexcept
	{
		size_t toSlot = firstSlot;
		for (uint64_t rest = movedSlots; rest != 0; rest &= rest - 1)
		{
			assert((to.mask & bitOf(toSlot)) == 0);
			relocateElement(to.address(toSlot), from.at(lowestSlot(rest)));
			to.mask |= bitOf(toSlot);
			++toSlot;
		}

		from.mask &= ~movedSlots;
	}

	// The elements to move by one slot, up or down, to free a slot next to an insertion point
	struct Shift
	{
		size_t elementCount;
		bool isUp;
	};

	// BlockSize - 1 excludes only the full block.
	// BlockSize / 4 is measured with std::string and std::function, against BlockSize / 8 and no limit: distant shifts cost more than a split.
	static constexpr size_t maxShiftedElementCount = std::is_trivially_copyable_v<T> ? BlockSize - 1 : BlockSize / 4;

	// The shift into the nearest free slot of the block, for an insertion before `slot` with a live slot just below it.
	// elementCount is BlockSize if the block is full.
	[[nodiscard]] static Shift shortestShift(uint64_t mask, size_t slot) noexcept
	{
		const uint64_t freeAbove = ~mask & slotsMask & maskAbove(slot);
		const uint64_t freeBelow = ~mask & maskBelow(slot);
		const size_t countUp = freeAbove != 0 ? lowestSlot(freeAbove) - slot : BlockSize;
		const size_t countDown = freeBelow != 0 ? slot - 1 - highestSlot(freeBelow) : BlockSize;
		return countUp <= countDown ? Shift{ countUp, true } : Shift{ countDown, false };
	}

	// The new element is constructed before anything moves: its arguments may refer to an element about to be relocated.
	template <typename... Args>
	iterator emplaceByShifting(size_t blockNumber, size_t slot, Shift shift, Args&&... args)
	{
		T item(std::forward<Args>(args)...);

		Block& block = blockAt(blockNumber);
		const size_t newSlot = shift.isUp ? slot : slot - 1;
		if (shift.isUp)
		{
			shiftUp(block, slot, shift.elementCount);
			block.mask |= bitOf(slot + shift.elementCount);
		}
		else
		{
			shiftDown(block, slot - shift.elementCount, shift.elementCount);
			block.mask |= bitOf(slot - shift.elementCount - 1);
		}

		::new (block.address(newSlot)) T(std::move(item));
		++_size;
		assertInvariants();
		return { this, blockNumber, newSlot };
	}

	// Relocates count adjacent elements, the lowest at firstSlot, one slot up. The slot above them must be free.
	static void shiftUp(Block& block, size_t firstSlot, size_t count) noexcept
	{
		if constexpr (std::is_trivially_copyable_v<T>)
			memmove(block.address(firstSlot + 1), block.address(firstSlot), count * sizeof(T));
		else
		{
			for (size_t slot = firstSlot + count; slot > firstSlot; --slot)
				relocateElement(block.address(slot), block.at(slot - 1));
		}
	}

	// Relocates count adjacent elements, the lowest at firstSlot, one slot down. The slot below them must be free.
	static void shiftDown(Block& block, size_t firstSlot, size_t count) noexcept
	{
		if constexpr (std::is_trivially_copyable_v<T>)
			memmove(block.address(firstSlot - 1), block.address(firstSlot), count * sizeof(T));
		else
		{
			for (size_t slot = firstSlot; slot < firstSlot + count; ++slot)
				relocateElement(block.address(slot - 1), block.at(slot));
		}
	}

	// Splits the block between `slot` and the live slot below it. The part with fewer elements moves into a new block
	// beside it, and the new element goes into that block, next to the split.
	// The new element is constructed before anything moves: its arguments may refer to an element about to be relocated.
	template <typename... Args>
	iterator emplaceBySplitting(size_t blockNumber, size_t slot, Args&&... args)
	{
		Block& block = blockAt(blockNumber);
		const uint64_t lower = block.mask & maskBelow(slot);
		const uint64_t upper = block.mask & ~lower;
		const size_t lowerCount = static_cast<size_t>(std::popcount(lower));
		const bool relocatesLower = lowerCount < static_cast<size_t>(std::popcount(upper));

		const size_t newSlot = relocatesLower ? lowerCount : 0;
		Block* part = newBlockHolding(newSlot, std::forward<Args>(args)...);
		relocateInto(*part, relocatesLower ? 0 : 1, block, relocatesLower ? lower : upper);
		const size_t partNumber = insertBlockBefore(relocatesLower ? blockNumber : blockNumber + 1, part);
		assertInvariants();
		return { this, partNumber, newSlot };
	}

	void assertInvariants() const noexcept
	{
#ifndef NDEBUG
		size_t liveCount = 0;
		for (size_t number = _firstBlock; number != _endBlock; ++number)
			liveCount += static_cast<size_t>(std::popcount(blockAt(number).mask));

		assert(liveCount == _size);
		assert(_firstBlock == _endBlock || (blockAt(_firstBlock).mask != 0 && blockAt(_endBlock - 1).mask != 0));
#endif
	}

	// Ring of block pointers; the capacity is a power of two.
	// The blocks are numbered from _firstBlock to _endBlock - 1, in order, and block n is at _map[n % _mapCapacity]. A block keeps its
	// number when others are added or released at the ends and when the map grows, so iterators hold it.
	// The numbers can wrap around: compare two of them for equality or by their distance from a third, never with <.
	Block** _map = nullptr;
	size_t _mapCapacity = 0;
	size_t _firstBlock = initialBlockNumber;
	size_t _endBlock = initialBlockNumber;
	// One retained block absorbs a queue oscillating across a block boundary; reserve() raises the limit.
	static constexpr size_t defaultRetainedBlockLimit = 1;

	Block* _freeBlocks = nullptr; // Chain of allocated, unused blocks, linked through Block::nextFree
	size_t _freeBlockCount = 0;
	size_t _retainedBlockLimit = defaultRetainedBlockLimit;
	size_t _size = 0;
};

RESTORE_COMPILER_WARNINGS
