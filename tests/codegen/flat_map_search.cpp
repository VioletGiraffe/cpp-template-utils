#include "container/flat_map.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <tuple>
#include <utility>

// Compiled to assembly by scripts/check_search_codegen.py, which reads every function named search_*. Not part of the test program.
// One function for each kind of key that flat_map searches without a jump on the comparison.

struct oneNumber
{
	int value;
	auto operator<=>(const oneNumber&) const = default;
};

struct twoNumbers
{
	int high;
	int low;
	auto operator<=>(const twoNumbers&) const = default;
};

struct twoLargeNumbers
{
	uint64_t high;
	uint64_t low;
	auto operator<=>(const twoLargeNumbers&) const = default;
};

enum class enumeration : uint8_t {};
using pointer = const int*;
using sharedPointer = std::shared_ptr<int>;
using numberPair = std::pair<int, int>;
using numberTuple = std::tuple<int, int>;

#define SEARCH(name, Key, Compare) \
	extern "C" bool search_##name(const flat_map<Key, int, Compare>& map, const Key& key) { return map.contains(key); }

SEARCH(int, int, std::less<>)
SEARCH(int_descending, int, std::greater<>)
SEARCH(uint64, uint64_t, std::less<>)
SEARCH(short, short, std::less<>)
SEARCH(float, float, std::less<>)
SEARCH(double, double, std::less<>)
SEARCH(enum, enumeration, std::less<>)
SEARCH(pointer, pointer, std::less<>)
SEARCH(one_number, oneNumber, std::less<>)
SEARCH(one_number_descending, oneNumber, std::greater<>)
SEARCH(two_numbers, twoNumbers, std::less<>)
SEARCH(two_large_numbers, twoLargeNumbers, std::less<>)
SEARCH(shared_ptr, sharedPointer, std::less<>)
SEARCH(pair, numberPair, std::less<>)
SEARCH(tuple, numberTuple, std::less<>)

// The script must find a jump here, or it can't read what the compiler wrote: a volatile write can't be done without one
extern "C" const int* control_with_jump(const int* first, std::size_t count, const int& key, volatile int& written)
{
	while (count > 1) {
		const std::size_t half = count / 2;
		if (first[half - 1] < key) {
			first += half;
			written = 1;
		}
		count -= half;
	}
	return first;
}
