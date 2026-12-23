#include "3rdparty/catch2/catch_runner.h"
#include "utility/performance_cores.hpp"

#include <chrono>

int main(int argc, char* argv[])
{
	return runCatchSession(argc, argv, {
		// The benchmarks run here: on a hybrid CPU, a stretch on an efficiency core skews their timings
		.beforeRun = [] { pinToPerformanceCores(); },
		// Catch2 repeats a case until its timed part alone fills the warmup time, and refilling a container for every run takes far
		// longer than the timed part: a pass of chunked_deque_benchmarks.cpp takes 15 minutes at 50 ms, about one minute at 1 ms
		.benchmarkWarmupTime = std::chrono::milliseconds{ 1 }
	});
}
