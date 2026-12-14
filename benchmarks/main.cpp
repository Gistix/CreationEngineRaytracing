#include "ThreadPoolBench.h"
#include "WalkerBench.h"
#include "SceneTraversalBench.h"
#include "PhaseBUpdateBench.h"

#include <cstdint>
#include <iostream>
#include <string_view>

// EASTL required allocator overrides
void* operator new[](size_t size, const char*, int, unsigned, const char*, int)
{
	return new uint8_t[size];
}

void* operator new[](size_t size, size_t, size_t, const char*, int, unsigned, const char*, int)
{
	return new uint8_t[size];
}

int main(int argc, char** argv)
{
	// Optional filter: cert_benchmarks [threadpool|walker|traversal|phaseb]
	const std::string_view only = argc > 1 ? argv[1] : "";
	auto enabled = [&](std::string_view a_name) { return only.empty() || only == a_name; };

	std::cout << "Creation Engine Raytracing: CPU Microbenchmarks\n";
	std::cout << "Target: ThreadPool & ParallelTriShapeWalker Scene Traversal\n\n";

	if (enabled("threadpool"))
		Bench::RunThreadPoolBenchmarks();
	if (enabled("walker"))
		Bench::RunWalkerBenchmarks();
	if (enabled("traversal"))
		Bench::RunSceneTraversalBenchmarks();
	if (enabled("phaseb"))
		Bench::RunPhaseBUpdateBenchmarks();

	std::cout << "\nAll benchmarks completed successfully.\n";
	return 0;
}
