/**
 *    Name:         bench.cpp
 *    Description:  A game's frames on the GPU's composer beside the processor's (#383): each compared frame is the input the
 *                  composing thread was handed, drawn by both, dot by dot, and timed in pairs with the order turned round
 *                  each time. In one run of the emulator, on every GPU this computer lends. With --drawn-by, a whole run
 *                  drawn by one of the two instead, for its time and the state it ends in.
 *    Version:      0.2.0
 *    Created:      31-12-2026
 *    Modified:     01-01-2027 (0.2.0: --drawn-by, --from and --state: a run's time and end state by who draws)
 *    Author:       Sebastian Toyos
 */
#include "compare.h"

#include "headless/frame_io.h"
#include "machine/machine.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2_worker/vdp2_worker.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace
{
	using namespace saturn;
	using Clock = std::chrono::steady_clock;

	double millisecondsSince(Clock::time_point from)
	{
		return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
	}
	// The processor time of every thread of this program so far, in milliseconds.
	double processMilliseconds()
	{
#ifdef _WIN32
		FILETIME created, ended, kernel, user;
		GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user);
		const auto hundredsOfNs = [](const FILETIME& t) { return (static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
		return static_cast<double>(hundredsOfNs(kernel) + hundredsOfNs(user)) / 1e4;
#else
		rusage used{};
		getrusage(RUSAGE_SELF, &used);
		return static_cast<double>(used.ru_utime.tv_sec + used.ru_stime.tv_sec) * 1e3 +
			static_cast<double>(used.ru_utime.tv_usec + used.ru_stime.tv_usec) / 1e3;
#endif
	}
	std::vector<uint8_t> readAll(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	}
	double median(std::vector<double> values)
	{
		if(values.empty()) return 0;
		std::sort(values.begin(), values.end());
		return values[values.size() / 2];
	}

	struct Result
	{
		size_t compared = 0, differ = 0, faster = 0;
		int64_t firstDiffers = -1;
		std::map<std::string, size_t> refused;
		std::vector<double> gpuMs, processorMs;   // the composing thread's time for the same frames
	};

	// Draws nothing for the machine: it always leaves the frame to the processor, after comparing.
	class Comparer : public vdp2_worker::FrameDrawer
	{
	public:
		explicit Comparer(std::vector<std::unique_ptr<gpu_test::Gpu>>& on) : gpus(on), results(on.size()) {}

		bool draw(Vdp2& vdp2, Vdp1& vdp1, int64_t number) override
		{
			for(size_t g = 0; g < gpus.size(); g++)
			{
				Result& result = results[g];
				const bool processorFirst = (turn + g) % 2 != 0;
				double processorMs = 0;
				if(processorFirst) processorMs = compose(vdp2, vdp1);
				std::string why;
				bool displayOff = false;
				const Clock::time_point from = Clock::now();
				const std::shared_ptr<vdp2_gpu::Picture> picture = gpus[g]->composer.draw(vdp2, vdp1, displayOff, why);
				const double gpuMs = millisecondsSince(from);
				std::vector<uint8_t> rgba;
				const bool read = picture && gpus[g]->composer.read(*picture, rgba, why);
				if(!processorFirst) processorMs = compose(vdp2, vdp1);
				if(!read) { result.refused[why]++; continue; }
				result.compared++;
				result.gpuMs.push_back(gpuMs);
				result.processorMs.push_back(processorMs);
				if(gpuMs < processorMs) result.faster++;
				if(gpu_test::differences(vdp2, rgba, 0, vdp2.height, 1, "frame " + std::to_string(number) + ", " + gpus[g]->name))
				{
					result.differ++;
					if(result.firstDiffers < 0) result.firstDiffers = number;
				}
			}
			turn++;
			return false;
		}

		bool report() const
		{
			bool good = true;
			for(size_t g = 0; g < gpus.size(); g++)
			{
				const Result& r = results[g];
				std::printf("%s: %zu frames compared, %zu differ", gpus[g]->name.c_str(), r.compared, r.differ);
				if(r.differ) std::printf(", the first %lld", static_cast<long long>(r.firstDiffers));
				std::printf("; composing thread, median: processor %.3f ms, GPU %.3f ms, the GPU's less in %zu of %zu pairs\n",
					median(r.processorMs), median(r.gpuMs), r.faster, r.compared);
				for(const auto& reason : r.refused) std::printf("  %zu frames left to the processor: %s\n", reason.second, reason.first.c_str());
				good = good && r.compared > 0 && !r.differ && !gpus[g]->composer.failed();
			}
			return good;
		}

	private:
		static double compose(Vdp2& vdp2, Vdp1& vdp1)
		{
			bool displayOff = false;
			std::string error;
			const Clock::time_point from = Clock::now();
			if(!vdp2_worker::composeOn(vdp2, vdp1, displayOff, error)) std::printf("the processor: %s\n", error.c_str());
			return millisecondsSince(from);
		}

		std::vector<std::unique_ptr<gpu_test::Gpu>>& gpus;
		std::vector<Result> results;
		size_t turn = 0;
	};

	// Draws the frames for the machine, as the window's drawer does (app/core_thread.cpp): the processor composes only the
	// ones it refuses, and the last one when the machine is given its buffers back.
	class OnGpu : public vdp2_worker::FrameDrawer
	{
	public:
		explicit OnGpu(gpu_test::Gpu& on) : gpu(on) {}

		bool draw(Vdp2& vdp2, Vdp1& vdp1, int64_t) override
		{
			bool displayOff = false;
			std::string why;
			std::shared_ptr<vdp2_gpu::Picture> next = gpu.composer.draw(vdp2, vdp1, displayOff, why);
			if(!next) { refused[why]++; return false; }
			shown = std::move(next);   // held until the next one, as a window does
			drawn++;
			return true;
		}

		size_t drawn = 0;
		std::map<std::string, size_t> refused;

	private:
		gpu_test::Gpu& gpu;
		std::shared_ptr<vdp2_gpu::Picture> shown;
	};

	// Every frame composed, by the GPU or (null) by the processor: the run's time, and its end state in a file.
	bool runDrawnBy(OnGpu* onGpu, int frames, const std::vector<InputStep>& steps, const std::string& stateFile)
	{
		std::string error;
		machine::setFrameDrawer(onGpu);
		const double processorFrom = processMilliseconds();
		const Clock::time_point from = Clock::now();
		bool good = true;
		for(int f = 0; f < frames && good; f++)
		{
			for(const InputStep& step : steps) if(step.frame == f) applyInputStep(machine::bus, step);
			machine::runFrame();
			good = machine::composeFrameApart([](const Vdp2&, int64_t, bool) {}, error);
		}
		good = good && machine::finishFrames(error);
		const double wallMs = millisecondsSince(from), processorMs = processMilliseconds() - processorFrom;
		if(!good) std::printf("%s\n", error.c_str());
		std::printf("drawn by the %s: %d frames, %.3f ms a frame, %.3f ms of processor", onGpu ? "GPU" : "processor", frames,
			wallMs / frames, processorMs / frames);
		if(onGpu) std::printf("; %zu drawn there", onGpu->drawn);
		std::printf("\n");
		if(onGpu) for(const auto& reason : onGpu->refused) std::printf("  %zu frames left to the processor: %s\n", reason.second, reason.first.c_str());
		if(!stateFile.empty())
		{
			const std::vector<uint8_t> state = machine::saveState();
			std::ofstream out(std::filesystem::u8path(stateFile), std::ios::binary);
			out.write(reinterpret_cast<const char*>(state.data()), static_cast<std::streamsize>(state.size()));
			good = good && out.good();
		}
		machine::setFrameDrawer(nullptr);
		return good && (!onGpu || onGpu->drawn > 0);
	}
}

int main(int argc, char** argv)
{
	std::vector<std::string> plain;
	std::string input, backends, shaders, drawnBy, fromState, toState;
	int every = 60;
	for(int k = 1; k < argc; k++)
	{
		const std::string arg = argv[k];
		const bool more = k + 1 < argc;
		if(arg == "--input" && more) input = argv[++k];
		else if(arg == "--every" && more) every = std::max(1, std::atoi(argv[++k]));
		else if(arg == "--backends" && more) backends = argv[++k];
		else if(arg == "--shaders" && more) shaders = argv[++k];
		else if(arg == "--drawn-by" && more) drawnBy = argv[++k];
		else if(arg == "--from" && more) fromState = argv[++k];
		else if(arg == "--state" && more) toState = argv[++k];
		else plain.push_back(arg);
	}
	if(plain.size() != 3 || (!drawnBy.empty() && drawnBy != "gpu" && drawnBy != "processor"))
	{
		std::printf("bench_vdp2_gpu <disc> <frames> <BIOS> [--every 60] [--input steps.json] [--backends direct3d12,vulkan,metal,warp]\n"
			"  [--shaders folder] [--from state]: exit 0 with every compared frame the same on every GPU, 1 with one that isn't, 77 with no GPU\n"
			"--drawn-by processor|gpu [--state file]: every frame drawn by that one (the first GPU), the run's time, and its end state\n");
		return 2;
	}
	const int frames = std::atoi(plain[1].c_str());
	std::vector<std::unique_ptr<gpu_test::Gpu>> gpus;
	if(drawnBy != "processor") gpus = gpu_test::openGpus(backends, shaders);
	if(gpus.empty() && drawnBy != "processor") return gpu_test::EXIT_NO_GPU;
	try
	{
		std::vector<InputStep> steps;
		if(!input.empty()) steps = readInputSteps(input, frames);
		const std::filesystem::path biosPath = std::filesystem::u8path(plain[2]);
		const std::vector<uint8_t> bios = readAll(biosPath);
		if(bios.empty()) { std::printf("no BIOS at %s\n", plain[2].c_str()); return 2; }
		machine::build();
		machine::applyBios(biosPath.filename().u8string(), bios.data(), bios.size());
		machine::reader = machine::loadDiscFromCue(std::filesystem::u8path(plain[0]));   // the machine's own: a state names its disc
		if(!fromState.empty()) machine::loadState(readAll(std::filesystem::u8path(fromState)));
		if(!drawnBy.empty())
		{
			std::unique_ptr<OnGpu> onGpu;
			if(drawnBy == "gpu") onGpu = std::make_unique<OnGpu>(*gpus[0]);
			const bool good = runDrawnBy(onGpu.get(), frames, steps, toState);
			machine::powerOff();
			return good ? 0 : gpu_test::EXIT_DIFFERS;
		}

		Comparer comparer(gpus);
		machine::setFrameDrawer(&comparer);
		std::string error;
		for(int f = 0; f < frames; f++)
		{
			for(const InputStep& step : steps) if(step.frame == f) applyInputStep(machine::bus, step);
			machine::runFrame();
			if((f + 1) % every) continue;
			if(!machine::composeFrameApart([](const Vdp2&, int64_t, bool) {}, error) || !machine::finishFrames(error))
			{
				std::printf("frame %d: %s\n", f + 1, error.c_str());
				return gpu_test::EXIT_DIFFERS;
			}
		}
		machine::setFrameDrawer(nullptr);
		const bool good = comparer.report();
		machine::powerOff();
		return good ? 0 : gpu_test::EXIT_DIFFERS;
	}
	catch(const std::exception& e)
	{
		std::printf("%s\n", e.what());
		return 2;
	}
}
