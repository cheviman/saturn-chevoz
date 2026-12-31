/**
 *    Name:         bench.cpp
 *    Description:  A game's frames on the GPU's composer beside the processor's (#383): each compared frame is the input the
 *                  composing thread was handed, drawn by both, dot by dot, and timed in pairs with the order turned round
 *                  each time. In one run of the emulator, on every GPU this computer lends.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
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

namespace
{
	using namespace saturn;
	using Clock = std::chrono::steady_clock;

	double millisecondsSince(Clock::time_point from)
	{
		return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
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
}

int main(int argc, char** argv)
{
	std::vector<std::string> plain;
	std::string input, backends, shaders;
	int every = 60;
	for(int k = 1; k < argc; k++)
	{
		const std::string arg = argv[k];
		const bool more = k + 1 < argc;
		if(arg == "--input" && more) input = argv[++k];
		else if(arg == "--every" && more) every = std::max(1, std::atoi(argv[++k]));
		else if(arg == "--backends" && more) backends = argv[++k];
		else if(arg == "--shaders" && more) shaders = argv[++k];
		else plain.push_back(arg);
	}
	if(plain.size() != 3)
	{
		std::printf("bench_vdp2_gpu <disc> <frames> <BIOS> [--every 60] [--input steps.json] [--backends direct3d12,vulkan,metal,warp]\n"
			"  [--shaders folder]: exit 0 with every compared frame the same on every GPU, 1 with one that isn't, 77 with no GPU\n");
		return 2;
	}
	const int frames = std::atoi(plain[1].c_str());
	std::vector<std::unique_ptr<gpu_test::Gpu>> gpus = gpu_test::openGpus(backends, shaders);
	if(gpus.empty()) return gpu_test::EXIT_NO_GPU;
	try
	{
		std::vector<InputStep> steps;
		if(!input.empty()) steps = readInputSteps(input, frames);
		const std::filesystem::path biosPath = std::filesystem::u8path(plain[2]);
		std::ifstream in(biosPath, std::ios::binary);
		const std::vector<uint8_t> bios((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if(bios.empty()) { std::printf("no BIOS at %s\n", plain[2].c_str()); return 2; }
		machine::build();
		machine::applyBios(biosPath.filename().u8string(), bios.data(), bios.size());
		const std::unique_ptr<CdReader> reader = machine::loadDiscFromCue(std::filesystem::u8path(plain[0]));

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
		machine::powerOff();   // the disc goes with this block: the machine first
		return good ? 0 : gpu_test::EXIT_DIFFERS;
	}
	catch(const std::exception& e)
	{
		std::printf("%s\n", e.what());
		return 2;
	}
}
