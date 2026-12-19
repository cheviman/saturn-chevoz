/**
 *    Name:         gpu_watch.h
 *    Description:  Whether chevoz's GPU device was lost (#293), asked of the Direct3D 12 device SDL_GPU made, before a
 *                  frame is drawn: SDL 3.4.20 has no such query and crashes drawing on a lost device.
 *    Version:      0.1.1
 *    Created:      18-12-2026
 *    Modified:     18-12-2026 (0.1.1: the WARP adapter's device too), 18-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <SDL3/SDL_gpu.h>

#include <string>

namespace saturn
{
namespace app
{
	class GpuWatch
	{
	public:
		GpuWatch() = default;
		~GpuWatch();
		GpuWatch(const GpuWatch&) = delete;
		GpuWatch& operator=(const GpuWatch&) = delete;

		// Takes the Direct3D 12 device of SDL's `device` when its driver is direct3d12 and the adapter is the one SDL
		// named (the first by high performance, or the software one, WARP, that chevoz's SDL patch takes on request);
		// false with why otherwise (another driver, another platform, another adapter), and then lost() is always
		// false: the loss is seen only when an SDL call fails.
		bool attach(SDL_GPUDevice* device, std::string& why);
		// True once the device reports itself removed, with the reason.
		bool lost(std::string& reason) const;
		// Lets the device go; before SDL_DestroyGPUDevice, so SDL's release is the last.
		void release();
#if CHEVOZ_DEV_LAYER
		// --lose-gpu's probe: removes the device (ID3D12Device5::RemoveDevice). False with why when it can't.
		bool remove(std::string& why);
#endif

	private:
		// ID3D12Device*, an added reference to SDL's; unused off Windows, where clang warns of it (macOS, 18-12-2026)
		[[maybe_unused]] void* d3d12Device = nullptr;
	};
}
}
