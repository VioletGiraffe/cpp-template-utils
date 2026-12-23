#pragma once

#include "macro_utils.h"
#include "../lang/utils.hpp"

#include <utility>

namespace scope_exit_detail {

template <typename Functor>
class OnScopeExitExecutor
{
public:
	NON_MOVABLE(OnScopeExitExecutor);

	explicit OnScopeExitExecutor(Functor code) noexcept : _code(std::move(code))
	{}

	~OnScopeExitExecutor() noexcept
	{
		_code();
	}

private:
	Functor _code;
};

} // namespace scope_exit_detail

// EXEC_ON_SCOPE_EXIT(callable); calls the callable at the end of the enclosing scope, also when an exception leaves the scope
// Copies a named callable: changes made to it later have no effect. If the copy throws, the callable is not called and the exception propagates.
// Terminates the program if the callable throws
// Terminates the program without calling the callable if moving it into place throws: a const object captured by copy is copied again there
// Needs braces under an if: as the only statement there, it calls the callable at once
// At most one per line: the line number makes the variable name unique. __COUNTER__ would give an inline function a different name in each source file.
#define EXEC_ON_SCOPE_EXIT ::scope_exit_detail::OnScopeExitExecutor CONCAT_EXPANDED_ARGUMENTS_2(onScopeExit_, __LINE__)
