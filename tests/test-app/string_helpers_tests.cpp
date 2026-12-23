#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "string/string_helpers.hpp"

#include <clocale>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <string>
#include <string_view>
#include <utility>

namespace {

template <typename Left, typename Right>
concept EqualityTestable = requires(const Left& left, const Right& right) { left == right; right == left; };

template <typename String, typename T>
concept Appendable = requires(String& string, const T& value) { string << value; };

template <typename String, typename T>
concept Addable = requires(const String& string, const T& value) { string + value; };

template <typename T>
std::string appended(const T& value)
{
	std::string result = "=";
	result << value;
	return result;
}

} // namespace

TEST_CASE("std::string compared with a character", "[string_helpers]")
{
	const std::string string = "a";
	// Catch2 would look for the operator from its own namespace
	CHECK((string == 'a'));
	CHECK(('a' == string));
	CHECK((string != 'b'));
	CHECK(('b' != string));
	CHECK((std::string("aa") != 'a'));
	CHECK((std::string{} != '\0'));

	static_assert(EqualityTestable<std::string, char>);
	// These would compare with a character code
	static_assert(!EqualityTestable<std::string, int>);
	static_assert(!EqualityTestable<std::string, unsigned char>);
	static_assert(!EqualityTestable<std::string, wchar_t>);
}

TEST_CASE("std::string operator<< appends text", "[string_helpers]")
{
	const char* pointer = "pointer";
	char array[]{ 'c', '\0' };
	std::string string;
	string << "literal " << pointer << ' ' << array << std::string(" string ") << std::string_view("view") << std::pmr::string(" pmr");
	CHECK(string == "literal pointer c string view pmr");

	string = "ab";
	string << string;
	CHECK(string == "abab");

	std::pmr::string pmr;
	pmr << "a" << 'b' << 5;
	CHECK(pmr == "ab5");
}

TEST_CASE("std::string operator<< tells characters from numbers", "[string_helpers]")
{
	CHECK(appended('x') == "=x");
	CHECK(appended('5') == "=5");
	CHECK(appended(5) == "=5");
	CHECK(appended(std::int8_t{ -5 }) == "=-5");
	CHECK(appended(std::uint8_t{ 200 }) == "=200");
	CHECK(appended(true) == "=1");
	CHECK(appended(false) == "=0");
	CHECK(appended(std::numeric_limits<std::int64_t>::min()) == "=-9223372036854775808");
	CHECK(appended(std::numeric_limits<std::uint64_t>::max()) == "=18446744073709551615");

	static_assert(!Appendable<std::string, wchar_t>);
	static_assert(!Appendable<std::string, char8_t>);
	static_assert(!Appendable<std::string, char16_t>);
	static_assert(!Appendable<std::string, char32_t>);
	static_assert(!Addable<std::string, wchar_t>);
	static_assert(!Appendable<std::wstring, int>);
}

TEST_CASE("std::string operator<< appends floating-point numbers exactly in any locale", "[string_helpers]")
{
	const std::string old_locale = std::setlocale(LC_NUMERIC, nullptr);
	// Both with a decimal comma. Neither may be installed: the checks hold then too.
	if (!std::setlocale(LC_NUMERIC, "de-DE"))
		std::setlocale(LC_NUMERIC, "de_DE.UTF-8");

	CHECK(appended(0.1) == "=0.1");
	CHECK(appended(0.1f) == "=0.1");
	CHECK(appended(-2.5) == "=-2.5");
	CHECK(appended(3.0) == "=3");
	CHECK(appended(0.00000012) == "=1.2e-07");
	CHECK(appended(1e20) == "=1e+20");
	CHECK(appended(std::numeric_limits<double>::lowest()) == "=-1.7976931348623157e+308");
	CHECK(appended(std::numeric_limits<double>::infinity()) == "=inf");

	std::setlocale(LC_NUMERIC, old_locale.c_str());
}

TEST_CASE("std::string operator+ appends a number", "[string_helpers]")
{
	const std::string string = "a";
	CHECK(string + 5 == "a5");
	CHECK(string + 0.5 == "a0.5");
	CHECK(string + 'x' == "ax");
	CHECK(string == "a");

	std::string temporary(1000, 'a');
	temporary.reserve(2000);
	const char* const storage = temporary.data();
	const std::string sum = std::move(temporary) + 5;
	CHECK(sum.size() == 1001);
	CHECK(sum.data() == storage);
}

TEST_CASE("std::string operator+= keeps the standard meaning", "[string_helpers]")
{
	std::string string;
	string += static_cast<unsigned char>('a');
	string += int{ 'b' };
	CHECK(string == "ab");
}
