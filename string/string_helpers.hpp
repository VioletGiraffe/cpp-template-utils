#pragma once

#include <charconv>
#include <concepts>
#include <iterator>
#include <string>
#include <string_view>
#include <type_traits>

// These operators are in the global namespace: a namespace that declares its own operator==, << or + hides them from the code inside it

namespace string_helpers_detail {

// The types for characters are not numbers, but signed char and unsigned char are: int8_t and uint8_t are the same types
template <typename T>
concept Number = std::is_arithmetic_v<T>
	&& !std::same_as<T, char> && !std::same_as<T, wchar_t> && !std::same_as<T, char8_t> && !std::same_as<T, char16_t> && !std::same_as<T, char32_t>;

} // namespace string_helpers_detail

// Takes char only: an integer would be compared as a character code
template <std::same_as<char> Char>
[[nodiscard]] bool operator==(const std::string& str, const Char ch) noexcept
{
	return str.size() == 1 && str[0] == ch;
}

// MSVC 14.44 does not find the reversed form of the operator above from inside a template
template <std::same_as<char> Char>
[[nodiscard]] bool operator==(const Char ch, const std::string& str) noexcept
{
	return str == ch;
}

template <class CharTraits, class Alloc>
std::basic_string<char, CharTraits, Alloc>& operator<<(std::basic_string<char, CharTraits, Alloc>& str, const std::type_identity_t<std::basic_string_view<char, CharTraits>> text)
{
	return str.append(text);
}

template <class CharTraits, class Alloc, std::same_as<char> Char>
std::basic_string<char, CharTraits, Alloc>& operator<<(std::basic_string<char, CharTraits, Alloc>& str, const Char ch)
{
	str.push_back(ch);
	return str;
}

// Independent of the locale. A floating-point number gets the shortest text that reads back as the same value: 0.1, 1.2e-07, 1e+20.
template <class CharTraits, class Alloc, string_helpers_detail::Number T>
std::basic_string<char, CharTraits, Alloc>& operator<<(std::basic_string<char, CharTraits, Alloc>& str, const T value)
{
	if constexpr (std::same_as<T, bool>)
		return str << (value ? '1' : '0');
	else
	{
		char buffer[64]; // Enough for any type: the shortest text of a 128-bit floating-point number takes up to 44 characters
		return str.append(buffer, std::to_chars(std::begin(buffer), std::end(buffer), value).ptr);
	}
}

template <class CharTraits, class Alloc, string_helpers_detail::Number T>
[[nodiscard]] std::basic_string<char, CharTraits, Alloc> operator+(std::basic_string<char, CharTraits, Alloc> str, const T value)
{
	str << value;
	return str;
}
