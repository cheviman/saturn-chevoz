/**
 *    Name:         compare.h
 *    Description:  What the GPU composer's tests share (#383): every GPU this computer lends, and a picture of the GPU's
 *                  compared with the processor's.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "vdp2/vdp2.h"
#include "vdp2_gpu/gpu_composer.h"

#include <memory>
#include <string>
#include <vector>

namespace gpu_test
{
	constexpr int EXIT_DIFFERS = 1;
	constexpr int EXIT_NO_GPU = 77;   // ctest's SKIP_RETURN_CODE for these tests

	struct Gpu
	{
		std::string name;             // the backend asked for, and the adapter it gave
		SDL_GPUDevice* device = nullptr;
		saturn::vdp2_gpu::GpuComposer composer;
		Gpu() = default;
		Gpu(const Gpu&) = delete;
		Gpu& operator=(const Gpu&) = delete;
		~Gpu();
	};

	// A device and its composer for each backend of `wanted` (direct3d12, vulkan, metal, warp: Direct3D 12's software
	// adapter), comma separated; empty, those of this system. Without one, `wanted` is the environment's
	// CHEVOZ_GPU_BACKENDS and `shaders` its CHEVOZ_GPU_SHADERS: a folder of compiled shaders to use in place of the
	// program's (the control: tests/vdp2_gpu/control has a rule broken on purpose). What can't be opened is printed.
	std::vector<std::unique_ptr<Gpu>> openGpus(std::string wanted = {}, std::string shaders = {});

	// The dots of rows first, first + step... before `end` that differ, the first few printed with both colours and the
	// layer the processor has in front there. `what` names the picture.
	size_t differences(const saturn::Vdp2& processor, const std::vector<uint8_t>& gpu, int first, int end, int step, const std::string& what);
}
