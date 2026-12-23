#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "utility/on_scope_exit.hpp"

#include <functional>
#include <memory>
#include <string>

namespace {

int function_calls = 0;
void count_function_call() { ++function_calls; }

} // namespace

TEST_CASE("EXEC_ON_SCOPE_EXIT runs at the end of the scope in reverse order", "[on_scope_exit]")
{
	std::string calls;
	{
		EXEC_ON_SCOPE_EXIT([&] { calls += '1'; });
		EXEC_ON_SCOPE_EXIT([&] { calls += '2'; });
		calls += 's';
	}
	CHECK(calls == "s21");
}

TEST_CASE("EXEC_ON_SCOPE_EXIT runs when an exception or a return leaves the scope", "[on_scope_exit]")
{
	int calls = 0;

	try {
		EXEC_ON_SCOPE_EXIT([&] { ++calls; });
		throw 1;
	} catch (int) {
		CHECK(calls == 1);
	}

	const auto returned = [&] {
		EXEC_ON_SCOPE_EXIT([&] { ++calls; });
		return calls;
	}();
	CHECK(returned == 1); // The returned value is read before the callable runs
	CHECK(calls == 2);
}

TEST_CASE("EXEC_ON_SCOPE_EXIT takes any callable", "[on_scope_exit]")
{
	int calls = 0;

	SECTION("a named lambda")
	{
		const auto count = [&] { ++calls; };
		{
			EXEC_ON_SCOPE_EXIT(count);
			CHECK(calls == 0);
		}
		CHECK(calls == 1);
	}

	SECTION("a named std::function is copied")
	{
		std::function<void()> function = [&] { ++calls; };
		{
			EXEC_ON_SCOPE_EXIT(function);
			function = nullptr;
		}
		CHECK(calls == 1);
	}

	SECTION("a function and a pointer to it")
	{
		function_calls = 0;
		{
			EXEC_ON_SCOPE_EXIT(count_function_call);
			EXEC_ON_SCOPE_EXIT(&count_function_call);
		}
		CHECK(function_calls == 2);
	}

	SECTION("a mutable lambda with a move-only capture")
	{
		const auto observed = std::make_shared<int>(1);
		{
			EXEC_ON_SCOPE_EXIT([&calls, &observed, owner = std::make_unique<std::shared_ptr<int>>(observed)]() mutable {
				owner.reset();
				calls = static_cast<int>(observed.use_count());
			});
			CHECK(observed.use_count() == 2);
		}
		CHECK(calls == 1);
	}

	SECTION("an object with a call operator that is not const")
	{
		struct counter
		{
			int& calls;
			void operator()() { ++calls; }
		};
		{
			EXEC_ON_SCOPE_EXIT(counter{ calls });
		}
		CHECK(calls == 1);
	}
}
