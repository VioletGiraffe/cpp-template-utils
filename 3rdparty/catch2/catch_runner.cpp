// Not upstream Catch2, but kept beside the header it wraps
// Compiles Catch2's implementation: exactly once per test binary, in catch2_runner or through test_main.hpp

#include "catch_runner.h"

#include "compiler/compiler_warnings_control.h"
#include "utility/interactive_diagnostics.hpp"
#include "utility/power_throttling.hpp"

#define CATCH_CONFIG_RUNNER
DISABLE_COMPILER_WARNINGS
#include "catch.hpp"
RESTORE_COMPILER_WARNINGS

// After catch.hpp: included first, it would bring in catch.hpp without CATCH_CONFIG_RUNNER
#include "catch_benchmark_reporter.hpp"

// CATCH_REGISTER_REPORTER pastes the type name into an identifier, so it needs an unqualified one
using CatchBenchmarkFastestQuantileReporter = CatchBenchmark::FastestQuantileReporter;
CATCH_REGISTER_REPORTER("fastest", CatchBenchmarkFastestQuantileReporter)

// Reports the test names that do not run their test when passed on the command line
[[nodiscard]] static bool everyTestNameSelectsItsTest()
{
	bool everyNameSelects = true;
	for (const Catch::TestCase& test : Catch::getRegistryHub().getTestCaseRegistry().getAllTests())
	{
		if (Catch::parseTestSpec(test.name).matches(test))
			continue;

		everyNameSelects = false;
		Catch::cerr() << test.lineInfo << ": error: test name \"" << test.name
			<< "\" does not select its test on the command line, where ',', '[' and '\\' are Catch2 syntax\n";
	}

	return everyNameSelects;
}

int runCatchSession(int argc, char* argv[], const CatchRunOptions& options)
{
	Catch::Session session;
	return runCatchSession(session, argc, argv, options);
}

int runCatchSession(Catch::Session& session, int argc, char* argv[], const CatchRunOptions& options)
{
	disableInteractiveDiagnostics();
	disablePowerThrottling();

	if (options.randomSeed)
		session.cli(session.cli() | Catch::clara::Opt(*options.randomSeed, "std::random seed")["--std-seed"]("std::random seed"));

	// Before the command line is parsed, which overrides it
	if (options.benchmarkWarmupTime)
		session.configData().benchmarkWarmupTime = options.benchmarkWarmupTime->count();

	if (const int returnCode = session.applyCommandLine(argc, argv); returnCode != 0)
		return returnCode;

	if (!everyTestNameSelectsItsTest())
		return 1;

	if (options.beforeRun)
		options.beforeRun();

	return session.run();
}
