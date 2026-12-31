/**
 *    Name:         compare.cpp
 *    Description:  What the GPU composer's tests share (#383).
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#include "compare.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>

namespace gpu_test
{
	using namespace saturn;

	static const int BYTES_PER_PIXEL = 4;
	static const size_t DOTS_PRINTED = 8;
	static const char* const WARP = "warp";
	// chevoz's SDL patch (third_party/patches/SDL/0001-d3d12-warp-adapter.patch, #293)
	static const char* const WARP_PROPERTY = "chevoz.gpu.device.create.d3d12.warp";
#if defined(_WIN32)
	static const char* const BACKENDS = "direct3d12,vulkan,warp";
#elif defined(__APPLE__)
	static const char* const BACKENDS = "metal";
#else
	static const char* const BACKENDS = "vulkan";
#endif

	static std::string environment(const char* name)
	{
		const char* value = SDL_getenv(name);
		return value ? value : "";
	}

	static std::vector<unsigned char> fileOf(const std::string& path)
	{
		std::ifstream in(path, std::ios::binary);
		return std::vector<unsigned char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}

	Gpu::~Gpu()
	{
		composer.close();
		if(device) SDL_DestroyGPUDevice(device);
	}

	static SDL_GPUDevice* createDevice(const std::string& backend)
	{
		const bool warp = backend == WARP;
		const SDL_GPUShaderFormat formats = vdp2_gpu::composeFormats();
		const SDL_PropertiesID props = SDL_CreateProperties();
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, !environment("CHEVOZ_GPU_DEBUG").empty());
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXBC_BOOLEAN, (formats & SDL_GPU_SHADERFORMAT_DXBC) != 0);
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, (formats & SDL_GPU_SHADERFORMAT_SPIRV) != 0);
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, (formats & SDL_GPU_SHADERFORMAT_MSL) != 0);
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_METAL_ALLOW_MACFAMILY1_BOOLEAN, true);
		SDL_SetStringProperty(props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, warp ? "direct3d12" : backend.c_str());
		SDL_SetBooleanProperty(props, WARP_PROPERTY, warp);
		SDL_GPUDevice* device = SDL_CreateGPUDeviceWithProperties(props);
		SDL_DestroyProperties(props);
		return device;
	}

	std::vector<std::unique_ptr<Gpu>> openGpus(std::string wanted, std::string shaders)
	{
		std::vector<std::unique_ptr<Gpu>> gpus;
		if(wanted.empty()) wanted = environment("CHEVOZ_GPU_BACKENDS");
		if(wanted.empty()) wanted = BACKENDS;
		if(shaders.empty()) shaders = environment("CHEVOZ_GPU_SHADERS");
		// A GPU device needs SDL's video; a machine with no screen has the offscreen one.
		if(!SDL_Init(SDL_INIT_VIDEO))
		{
			SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
			if(!SDL_Init(SDL_INIT_VIDEO)) { std::printf("GPU: no video: %s\n", SDL_GetError()); return gpus; }
		}
		std::vector<vdp2_gpu::ShaderCode> code = vdp2_gpu::composeShaders();
		static std::vector<std::vector<unsigned char>> files;   // SDL reads them while a pipeline is made
		if(!shaders.empty())
		{
			files.clear();
			for(vdp2_gpu::ShaderCode& c : code)
			{
				const char* name = c.format == SDL_GPU_SHADERFORMAT_DXBC ? "dxbc" : c.format == SDL_GPU_SHADERFORMAT_SPIRV ? "spv" : "metal";
				files.push_back(fileOf(shaders + "/compose." + name));
				c.bytes = files.back().data();
				c.size = files.back().size();
			}
			std::printf("GPU: the shaders of %s\n", shaders.c_str());
		}
		std::istringstream list(wanted);
		for(std::string backend; std::getline(list, backend, ',');)
		{
			std::unique_ptr<Gpu> gpu = std::make_unique<Gpu>();
			gpu->device = createDevice(backend);
			if(!gpu->device) { std::printf("GPU: no %s: %s\n", backend.c_str(), SDL_GetError()); continue; }
			const char* adapter = SDL_GetStringProperty(SDL_GetGPUDeviceProperties(gpu->device), SDL_PROP_GPU_DEVICE_NAME_STRING, "an adapter with no name");
			gpu->name = backend + " (" + adapter + ")";
			std::string why;
			if(!gpu->composer.open(gpu->device, why, code)) { std::printf("GPU: %s: %s\n", gpu->name.c_str(), why.c_str()); continue; }
			std::printf("GPU: %s\n", gpu->name.c_str());
			gpus.push_back(std::move(gpu));
		}
		std::fflush(stdout);
		return gpus;
	}

	static std::string layerInFront(const Vdp2& vdp2, size_t dot)
	{
		const Vdp2::ComposeEntry& e = vdp2._images[dot * VDP2_COMPOSE_DEPTH];
		if(e.layer == VDP2_COMPOSE_BACK) return "the back screen";
		if(e.layer == VDP2_COMPOSE_EMPTY) return "nothing";
		if(e.layer == VDP2_COMPOSE_SPRITE) return "the sprite layer";
		// By Table 11.1's order (Vdp2::render)
		static const char* const screens[] = { "NBG3", "NBG2", "NBG1 or EXBG", "NBG0 or RBG1", "RBG0" };
		const int order = (e.rank - 1) % VDP2_COMPOSE_RANK_STEP;
		return order >= 0 && order < 5 ? screens[order] : "a screen";
	}

	size_t differences(const Vdp2& processor, const std::vector<uint8_t>& gpu, int first, int end, int step, const std::string& what)
	{
		const size_t rowBytes = static_cast<size_t>(processor.width) * BYTES_PER_PIXEL;
		if(gpu.size() != processor.fb.size())
		{
			std::printf("%s: %zu bytes, the processor's %zu\n", what.c_str(), gpu.size(), processor.fb.size());
			return 1;
		}
		size_t differ = 0;
		for(int y = first; y < end; y += step)
		{
			const size_t row = static_cast<size_t>(y) * rowBytes;
			if(!std::memcmp(gpu.data() + row, processor.fb.data() + row, rowBytes)) continue;
			for(int x = 0; x < processor.width; x++)
			{
				const uint8_t* g = gpu.data() + row + static_cast<size_t>(x) * BYTES_PER_PIXEL;
				const uint8_t* p = processor.fb.data() + row + static_cast<size_t>(x) * BYTES_PER_PIXEL;
				if(!std::memcmp(g, p, BYTES_PER_PIXEL)) continue;
				if(differ++ < DOTS_PRINTED)
					std::printf("%s: (%d,%d) processor %d,%d,%d,%d GPU %d,%d,%d,%d, in front %s\n", what.c_str(), x, y, p[0], p[1], p[2], p[3],
						g[0], g[1], g[2], g[3], layerInFront(processor, static_cast<size_t>(y) * processor.width + x).c_str());
			}
		}
		if(differ) std::printf("%s: %zu dots differ, %dx%d\n", what.c_str(), differ, processor.width, processor.height);
		return differ;
	}
}
