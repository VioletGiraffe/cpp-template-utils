#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "container/set_operations.hpp"
#include "container/std_container_helpers.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <deque>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

TEST_CASE("longestCommonStart", "[set_operations]")
{
	using Strings = std::vector<std::string>;

	CHECK(SetOperations::longestCommonStart(Strings{}).empty());
	CHECK(SetOperations::longestCommonStart(Strings{ "abc" }) == "abc");
	CHECK(SetOperations::longestCommonStart(Strings{ "abc", "abc" }) == "abc");
	CHECK(SetOperations::longestCommonStart(Strings{ "abcd", "abxx", "abcz" }) == "ab");
	CHECK(SetOperations::longestCommonStart(Strings{ "abc", "xyz" }).empty());
	CHECK(SetOperations::longestCommonStart(Strings{ "abc", "abd", "xyz" }).empty());

	// A subset that is a prefix of the others is the answer, whatever its position
	CHECK(SetOperations::longestCommonStart(Strings{ "abcdef", "abc" }) == "abc");
	CHECK(SetOperations::longestCommonStart(Strings{ "abc", "abcdef" }) == "abc");
	CHECK(SetOperations::longestCommonStart(Strings{ "abcdef", "abcd", "abc" }) == "abc");
	CHECK(SetOperations::longestCommonStart(Strings{ "abc", "abcd", "abcdef" }) == "abc");
	CHECK(SetOperations::longestCommonStart(Strings{ "abcd", "abc", "abxx" }) == "ab");

	// An empty subset leaves nothing in common
	CHECK(SetOperations::longestCommonStart(Strings{ "abc", "" }).empty());
	CHECK(SetOperations::longestCommonStart(Strings{ "", "abc" }).empty());
	CHECK(SetOperations::longestCommonStart(Strings{ "", "" }).empty());

	using IntSequences = std::vector<std::vector<int>>;

	CHECK(SetOperations::longestCommonStart(IntSequences{ { 1, 2, 3 }, { 1, 2 } }) == std::vector<int>{ 1, 2 });
	CHECK(SetOperations::longestCommonStart(IntSequences{ { 1, 2, 3 }, { 1, 2, 3 } }) == std::vector<int>{ 1, 2, 3 });
	CHECK(SetOperations::longestCommonStart(IntSequences{ { 1, 2, 3 }, { 4, 5 } }).empty());
}

TEST_CASE("uniqueElements", "[set_operations]")
{
	using Ints = std::vector<int>;
	using Order = SetOperations::ItemOrder;

	CHECK(SetOperations::uniqueElements(Ints{}).empty());
	CHECK(SetOperations::uniqueElements(Ints{ 1, 2, 3 }) == Ints{ 1, 2, 3 });
	CHECK(SetOperations::uniqueElements(Ints{ 5, 5, 5 }) == Ints{ 5 });

	// The default keeps the first occurrence of every item, in the order of the input
	CHECK(SetOperations::uniqueElements(Ints{ 3, 1, 3, 2, 1 }) == Ints{ 3, 1, 2 });
	CHECK(SetOperations::uniqueElements<Order::KeepFirstOccurrence>(Ints{ 3, 1, 3, 2, 1 }) == Ints{ 3, 1, 2 });

	CHECK(SetOperations::uniqueElements<Order::KeepLastOccurrence>(Ints{ 3, 1, 3, 2, 1 }) == Ints{ 3, 2, 1 });
	CHECK(SetOperations::uniqueElements<Order::KeepLastOccurrence>(Ints{ 1, 1, 1 }) == Ints{ 1 });

	const std::vector<std::string> strings{ "b", "a", "b" };
	CHECK(SetOperations::uniqueElements(strings) == std::vector<std::string>{ "b", "a" });
	CHECK(SetOperations::uniqueElements<Order::KeepLastOccurrence>(strings) == std::vector<std::string>{ "a", "b" });

	// A std::set is already unique and comes back as itself
	const std::set<int> set{ 1, 2, 3 };
	CHECK(&SetOperations::uniqueElements(set) == &set);
	CHECK(&SetOperations::uniqueElements<Order::KeepLastOccurrence>(set) == &set);

	// Its own comparator decides what is unique, not operator<. A result built anew would have a null comparator here.
	const auto byLength = [](const std::string& left, const std::string& right) { return left.size() < right.size(); };
	const std::set<std::string, bool (*)(const std::string&, const std::string&)> setByLength({ "ccc", "bb", "a" }, byLength);
	CHECK(&SetOperations::uniqueElements(setByLength) == &setByLength);

	// Containers without random access
	const std::list<int> list{ 3, 1, 3, 2, 1 };
	CHECK(SetOperations::uniqueElements(list) == std::list<int>{ 3, 1, 2 });
	CHECK(SetOperations::uniqueElements<Order::KeepLastOccurrence>(list) == std::list<int>{ 3, 2, 1 });
	CHECK(SetOperations::uniqueElements<Order::KeepLastOccurrence>(std::deque<int>{ 1, 2, 1, 3, 2 }) == std::deque<int>{ 1, 3, 2 });
	CHECK(SetOperations::uniqueElements<Order::KeepLastOccurrence>(Ints{}).empty());
}

TEST_CASE("calculateDiff", "[set_operations]")
{
	using Ints = std::vector<int>;

	SECTION("no duplicates")
	{
		const auto overlapping = SetOperations::calculateDiff(Ints{ 1, 2, 3 }, Ints{ 2, 3, 4 });
		CHECK(overlapping.elements_from_a_not_in_b == Ints{ 1 });
		CHECK(overlapping.elements_from_b_not_in_a == Ints{ 4 });
		CHECK(overlapping.common_elements == Ints{ 2, 3 });

		const auto disjoint = SetOperations::calculateDiff(Ints{ 1, 2 }, Ints{ 3, 4 });
		CHECK(disjoint.elements_from_a_not_in_b == Ints{ 1, 2 });
		CHECK(disjoint.elements_from_b_not_in_a == Ints{ 3, 4 });
		CHECK(disjoint.common_elements.empty());

		const auto identical = SetOperations::calculateDiff(Ints{ 1, 2 }, Ints{ 1, 2 });
		CHECK(identical.elements_from_a_not_in_b.empty());
		CHECK(identical.elements_from_b_not_in_a.empty());
		CHECK(identical.common_elements == Ints{ 1, 2 });

		const auto empty = SetOperations::calculateDiff(Ints{}, Ints{});
		CHECK(empty.elements_from_a_not_in_b.empty());
		CHECK(empty.elements_from_b_not_in_a.empty());
		CHECK(empty.common_elements.empty());
	}

	SECTION("every bucket holds each item once")
	{
		// b's second occurrence matches the same single item in a
		const auto duplicateInB = SetOperations::calculateDiff(Ints{ 1 }, Ints{ 1, 1 });
		CHECK(duplicateInB.common_elements == Ints{ 1 });
		CHECK(duplicateInB.elements_from_a_not_in_b.empty());
		CHECK(duplicateInB.elements_from_b_not_in_a.empty());

		const auto duplicateInA = SetOperations::calculateDiff(Ints{ 1, 1 }, Ints{});
		CHECK(duplicateInA.elements_from_a_not_in_b == Ints{ 1 });

		const auto both = SetOperations::calculateDiff(Ints{ 1, 1, 2 }, Ints{ 2, 2, 3 });
		CHECK(both.elements_from_a_not_in_b == Ints{ 1 });
		CHECK(both.elements_from_b_not_in_a == Ints{ 3 });
		CHECK(both.common_elements == Ints{ 2 });

		// The common bucket no longer depends on which side the duplicates are on
		CHECK(SetOperations::calculateDiff(Ints{ 1, 1 }, Ints{ 1 }).common_elements
			== SetOperations::calculateDiff(Ints{ 1 }, Ints{ 1, 1 }).common_elements);
	}

	SECTION("input order is preserved")
	{
		const auto diff = SetOperations::calculateDiff(Ints{ 3, 1, 2 }, Ints{});
		CHECK(diff.elements_from_a_not_in_b == Ints{ 3, 1, 2 });

		const auto reordered = SetOperations::calculateDiff(Ints{}, Ints{ 3, 1, 2, 3 });
		CHECK(reordered.elements_from_b_not_in_a == Ints{ 3, 1, 2 });

		// Enough items for std::sort to reorder equal ones: it sorts short ranges by insertion, which is stable
		Ints repeated;
		for (int i = 0; i < 1000; ++i)
			repeated.push_back(i * 7 % 10);
		CHECK(SetOperations::calculateDiff(repeated, Ints{}).elements_from_a_not_in_b == Ints{ 0, 7, 4, 1, 8, 5, 2, 9, 6, 3 });
		CHECK(SetOperations::calculateDiff(Ints{}, repeated).elements_from_b_not_in_a == Ints{ 0, 7, 4, 1, 8, 5, 2, 9, 6, 3 });
	}

	SECTION("mixed container types")
	{
		const auto diff = SetOperations::calculateDiff(std::set<int>{ 1, 2 }, Ints{ 2, 3 });
		CHECK(diff.elements_from_a_not_in_b == Ints{ 1 });
		CHECK(diff.elements_from_b_not_in_a == Ints{ 3 });
		CHECK(diff.common_elements == Ints{ 2 });

		const auto characters = SetOperations::calculateDiff(std::string("hello"), std::string("lower"));
		CHECK(characters.elements_from_a_not_in_b == "h");
		CHECK(characters.elements_from_b_not_in_a == "wr");
		CHECK(characters.common_elements == "loe");
	}

	SECTION("one comparator for both containers")
	{
		using Strings = std::vector<std::string>;
		struct less_ignoring_case
		{
			bool operator()(const std::string& left, const std::string& right) const
			{
				return std::lexicographical_compare(left.begin(), left.end(), right.begin(), right.end(), [](char l, char r) {
					return std::tolower(static_cast<unsigned char>(l)) < std::tolower(static_cast<unsigned char>(r));
				});
			}
		};

		const Strings a{ "ABC", "x" };
		const std::set<std::string, less_ignoring_case> b{ "abc", "y" };

		// The comparator of b does not make "ABC" and "abc" equal
		const auto byDefault = SetOperations::calculateDiff<Strings, decltype(b), Strings>(a, b);
		CHECK(byDefault.elements_from_a_not_in_b == a);
		CHECK(byDefault.elements_from_b_not_in_a == Strings{ "abc", "y" });
		CHECK(byDefault.common_elements.empty());

		const auto ignoringCase = SetOperations::calculateDiff<Strings, decltype(b), Strings>(a, b, less_ignoring_case{});
		CHECK(ignoringCase.elements_from_a_not_in_b == Strings{ "x" });
		CHECK(ignoringCase.elements_from_b_not_in_a == Strings{ "y" });
		CHECK(ignoringCase.common_elements == Strings{ "abc" });
	}

	SECTION("the number of comparisons is not quadratic")
	{
		Ints a;
		Ints b;
		for (int i = 0; i < 1000; ++i)
		{
			a.push_back(i * 7919 % 1000);
			b.push_back(i * 7919 % 1000 + 500);
		}

		size_t comparisons = 0;
		const auto diff = SetOperations::calculateDiff(a, b, [&comparisons](int left, int right) { ++comparisons; return left < right; });
		CHECK(diff.common_elements.size() == 500);
		CHECK(diff.elements_from_a_not_in_b.size() == 500);
		CHECK(diff.elements_from_b_not_in_a.size() == 500);
		CHECK(comparisons < 200'000); // A linear search for every item would take over 500'000
	}
}

TEST_CASE("setTheoreticDifference", "[set_operations]")
{
	using Ints = std::vector<int>;
	using SetOperations::setTheoreticDifference;

	CHECK(setTheoreticDifference<std::vector>(Ints{ 3, 1, 2 }, Ints{ 2 }) == Ints{ 1, 3 });
	CHECK(setTheoreticDifference<std::vector>(Ints{ 1, 2 }, Ints{ 2, 1, 3 }).empty());
	CHECK(setTheoreticDifference<std::vector>(Ints{ 2, 1 }, Ints{}) == Ints{ 1, 2 });
	CHECK(setTheoreticDifference<std::vector>(Ints{}, Ints{ 1 }).empty());

	SECTION("duplicates don't count")
	{
		CHECK(setTheoreticDifference<std::vector>(Ints{ 1, 1, 2 }, Ints{ 1 }) == Ints{ 2 });
		CHECK(setTheoreticDifference<std::vector>(Ints{ 2, 1, 2 }, Ints{ 1, 1 }) == Ints{ 2 });
		CHECK(setTheoreticDifference<std::vector>(Ints{ 2, 1, 2 }, Ints{}) == Ints{ 1, 2 });
	}

	SECTION("the comparator decides which items are equal, and their order")
	{
		CHECK(setTheoreticDifference<std::vector>(Ints{ 1, 2, 3 }, Ints{ 2 }, std::greater<>{}) == Ints{ 3, 1 });

		const auto lessIgnoringCase = [](char left, char right) { return std::tolower(static_cast<unsigned char>(left)) < std::tolower(static_cast<unsigned char>(right)); };
		CHECK(setTheoreticDifference<std::vector>(std::string("bAa"), std::string("a"), lessIgnoringCase) == std::vector<char>{ 'b' });
	}

	SECTION("containers that differ")
	{
		CHECK(setTheoreticDifference<std::list>(std::deque<int>{ 2, 1 }, Ints{ 2 }) == std::list<int>{ 1 });
	}

	SECTION("the arguments stay unchanged")
	{
		const Ints a{ 3, 1, 1 };
		const Ints b{ 2, 1 };
		CHECK(setTheoreticDifference<std::vector>(a, b) == Ints{ 3 });
		CHECK(a == Ints{ 3, 1, 1 });
		CHECK(b == Ints{ 2, 1 });
	}
}

TEST_CASE("is_equal_sets", "[set_operations]")
{
	using Ints = std::vector<int>;
	using SetOperations::is_equal_sets;

	CHECK(is_equal_sets(Ints{}, Ints{}));
	CHECK(is_equal_sets(Ints{ 3, 1, 2 }, Ints{ 1, 2, 3 }));
	CHECK_FALSE(is_equal_sets(Ints{ 1, 2, 3 }, Ints{ 1, 2, 4 }));
	CHECK_FALSE(is_equal_sets(Ints{ 1, 2 }, Ints{ 1, 2, 3 }));
	CHECK_FALSE(is_equal_sets(Ints{ 1, 2, 3 }, Ints{ 1, 2 }));
	CHECK_FALSE(is_equal_sets(Ints{ 1, 2, 3 }, Ints{ 2, 3 }));
	CHECK_FALSE(is_equal_sets(Ints{}, Ints{ 1 }));
	CHECK_FALSE(is_equal_sets(Ints{ 1 }, Ints{}));

	SECTION("duplicates don't count")
	{
		CHECK(is_equal_sets(Ints{ 1, 1, 2 }, Ints{ 1, 2 }));
		CHECK(is_equal_sets(Ints{ 1, 1, 2 }, Ints{ 2, 1, 2 }));
		CHECK_FALSE(is_equal_sets(Ints{ 1, 1 }, Ints{ 1, 2 }));
	}

	SECTION("the order of a set doesn't matter")
	{
		const std::set<int> ascending{ 1, 2, 3 };
		const std::set<int, std::greater<>> descending{ 1, 2, 3 };
		CHECK(is_equal_sets(ascending, descending));
		CHECK(is_equal_sets(descending, Ints{ 2, 1, 3 }));
		CHECK(is_equal_sets(ascending, Ints{ 2, 1, 3 }, std::greater<>{}));
		CHECK(is_equal_sets(std::unordered_set<int>{ 3, 2, 1 }, std::multiset<int>{ 1, 1, 2, 3 }));
		CHECK_FALSE(is_equal_sets(descending, Ints{ 2, 1, 4 }));
	}

	SECTION("items that the sort order doesn't tell apart")
	{
		using Pairs = std::vector<std::pair<int, int>>;
		const auto byFirst = [](const auto& left, const auto& right) { return left.first < right.first; };
		CHECK(is_equal_sets(Pairs{ { 1, 1 }, { 1, 2 } }, Pairs{ { 1, 2 }, { 1, 1 } }, byFirst));
		CHECK(is_equal_sets(Pairs{ { 2, 0 }, { 1, 1 }, { 1, 2 }, { 1, 1 } }, Pairs{ { 1, 2 }, { 1, 1 }, { 2, 0 } }, byFirst));
		// An item without an equal one, in either container
		CHECK_FALSE(is_equal_sets(Pairs{ { 1, 1 }, { 1, 2 } }, Pairs{ { 1, 1 }, { 1, 1 } }, byFirst));
		CHECK_FALSE(is_equal_sets(Pairs{ { 1, 1 }, { 1, 1 } }, Pairs{ { 1, 1 }, { 1, 2 } }, byFirst));
	}

	SECTION("the arguments stay unchanged")
	{
		const Ints a{ 3, 1, 2 };
		Ints b{ 2, 3, 1 };
		CHECK(is_equal_sets(a, b));
		CHECK(a == Ints{ 3, 1, 2 });
		CHECK(b == Ints{ 2, 3, 1 });
	}

	SECTION("an exception from a comparator reaches the caller")
	{
		struct failure {};
		const auto throwing = [](int, int) -> bool { throw failure{}; };
		CHECK_THROWS_AS(is_equal_sets(Ints{ 1, 2 }, Ints{ 1, 2 }, throwing), failure);
		CHECK_THROWS_AS(is_equal_sets(Ints{ 1 }, Ints{ 1 }, std::less<>{}, throwing), failure);
	}

	SECTION("a comparator with a non-const call operator")
	{
		CHECK(is_equal_sets(Ints{ 2, 1 }, Ints{ 1, 2 }, [calls = 0](int left, int right) mutable { return ++calls > 0 && left < right; }));
	}

	CHECK(is_equal_sets(std::vector<std::string>{ "b", "a" }, std::set<std::string>{ "a", "b" }));
}

TEST_CASE("add_item and container_aware_find", "[std_container_helpers]")
{
	SECTION("add_item moves what it can")
	{
		std::vector<std::unique_ptr<int>> vector;
		std::set<std::unique_ptr<int>> set;
		add_item(vector, std::make_unique<int>(1));
		add_item(set, std::make_unique<int>(2));
		CHECK(*vector.front() == 1);
		CHECK(**set.begin() == 2);

		const std::string item = "a";
		std::set<std::string> strings;
		add_item(strings, item);
		CHECK(strings.contains("a"));
	}

	SECTION("container_aware_find returns an iterator, for std::string too")
	{
		const std::vector<int> vector{ 1, 2, 3 };
		CHECK(container_aware_find(vector, 2) == vector.begin() + 1);
		CHECK(container_aware_find(vector, 4) == vector.end());

		const std::set<int> set{ 1, 2, 3 };
		CHECK(container_aware_find(set, 2) == std::next(set.begin()));
		CHECK(container_aware_find(set, 4) == set.end());

		const int array[]{ 1, 2, 3 };
		CHECK(container_aware_find(array, 2) == array + 1);

		const std::string string = "abc";
		CHECK(container_aware_find(string, 'b') == string.begin() + 1);
		CHECK(container_aware_find(string, 'x') == string.end());

		const transparent_set<std::string> transparent{ "a", "b" };
		CHECK(container_aware_find(transparent, std::string_view("b")) == std::next(transparent.begin()));
	}

	SECTION("an exception from a comparison reaches the caller")
	{
		struct failure {};
		struct throwing
		{
			bool operator==(const throwing&) const { throw failure{}; }
		};
		CHECK_THROWS_AS(container_aware_find(std::vector<throwing>(1), throwing{}), failure);
	}
}
