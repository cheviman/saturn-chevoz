/**
 *    Name:         gpu_composer.h
 *    Description:  The VDP2's frame drawn by the GPU (#383): frame_plan.cpp's records and the console's memories sent
 *                  through SDL's GPU API and compose.hlsl run over them, on Direct3D 12, Vulkan or Metal.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "vdp2_gpu/frame_plan.h"

#include <SDL3/SDL_gpu.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace saturn
{
	class Vdp1;
	class Vdp2;

	namespace vdp2_gpu
	{
		// A compiled shader: a file of src/vdp2_gpu/compiled, inside the program.
		struct ShaderCode
		{
			SDL_GPUShaderFormat format = SDL_GPU_SHADERFORMAT_INVALID;
			const unsigned char* bytes = nullptr;
			size_t size = 0;
		};
		// The three of compose.hlsl.
		const std::vector<ShaderCode>& composeShaders();
		// The formats a device has to be asked for so that it takes one of them.
		SDL_GPUShaderFormat composeFormats();

		// A frame on the GPU. The composer takes it back for another frame once nobody else holds it.
		struct Picture
		{
			SDL_GPUTexture* texture = nullptr;   // R8G8B8A8, as wide and tall as the VDP2 gets; null once the device went
			int width = 0, height = 0;           // the frame's part of it, from the top left
		};

		class GpuComposer
		{
		public:
			GpuComposer() = default;
			~GpuComposer() { close(); }
			GpuComposer(const GpuComposer&) = delete;
			GpuComposer& operator=(const GpuComposer&) = delete;

			// Makes the pipeline and the buffers on `device`. False with why when the GPU can't: no shader of ours for it,
			// or no such texture. `shaders` are the ones to use, composeShaders() but in the tests' control.
			bool open(SDL_GPUDevice* device, std::string& why, const std::vector<ShaderCode>& shaders = composeShaders());
			// Lets everything of the device go, the pictures' textures included. On the thread that owns the device, with
			// no draw() under way and before the device is destroyed.
			void close();
			bool isOpen() const { return device != nullptr; }

			// Draws the frame the machine's copy holds (vdp2_worker's thread). Null with why when the processor has to: a
			// frame the plan refuses, or, with failed() from then on, an error of the GPU.
			std::shared_ptr<Picture> draw(Vdp2& vdp2, Vdp1& vdp1, bool& displayOff, std::string& why);
			// The same with the frame already written down; `vdp1` null, no frame buffer.
			std::shared_ptr<Picture> draw(const FramePlan& plan, const Vdp2& vdp2, const Vdp1* vdp1, std::string& why);
			// The picture's dots as Vdp2::fb has them. Waits for the GPU: for the tests.
			bool read(const Picture& picture, std::vector<uint8_t>& rgba, std::string& why);
			bool failed() const { return broken.load(); }

		private:
			std::shared_ptr<Picture> freePicture();
			bool grow(SDL_GPUBuffer*& buffer, size_t& has, size_t needed);
			bool growTransfer(size_t needed);
			std::shared_ptr<Picture> fail(const char* what, std::string& why);

			SDL_GPUDevice* device = nullptr;
			SDL_GPUComputePipeline* pipeline = nullptr;
			SDL_GPUBuffer* vram = nullptr;
			SDL_GPUBuffer* banks = nullptr;
			SDL_GPUBuffer* params = nullptr;
			SDL_GPUTransferBuffer* transfer = nullptr;
			size_t vramHas = 0, banksHas = 0, paramsHas = 0, transferHas = 0;
			std::vector<std::shared_ptr<Picture>> pictures;
			FramePlan plan;
			std::atomic<bool> broken{false};
		};
	}
}
