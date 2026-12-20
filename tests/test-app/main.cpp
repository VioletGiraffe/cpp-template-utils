#include "3rdparty/catch2/catch_runner.h"
#include "utility/performance_cores.hpp"

int main(int argc, char* argv[])
{
	// The benchmarks run here: on a hybrid CPU, a stretch on an efficiency core skews their timings
	return runCatchSession(argc, argv, { .beforeRun = [] { pinToPerformanceCores(); } });
}
