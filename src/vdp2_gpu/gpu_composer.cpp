/**
 *    Name:         gpu_composer.cpp
 *    Description:  The VDP2's frame drawn by the GPU (#383), through SDL's GPU API.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#include "vdp2_gpu/gpu_composer.h"

#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"
#include "vdp2_gpu/compose_layout.h"

#include <SDL3/SDL_error.h>

#include <cstring>

// The compiled shaders, embedded by cmake/embed.cmake
extern const unsigned char compose_dxbc[];
extern const unsigned int compose_dxbc_size;
extern const unsigned char compose_spv[];
extern const unsigned int compose_spv_size;
extern const unsigned char compose_metal[];
extern const unsigned int compose_metal_size;

namespace saturn
{
namespace vdp2_gpu
{
	static const size_t VRAM_BYTES = 0x80000;
	// The VDP1's two frame buffers of 256 KB, the display one first (compose.hlsl, bankWord)
	static const size_t BANK_BYTES = 0x40000;
	static const size_t BANKS_BYTES = 2 * BANK_BYTES;
	// The parameters' buffer to begin with: a frame of one run and one rotation screen takes about 150 KB
	static const size_t PARAMS_FIRST = 0x80000;
	// The picture being shown, the newest one waiting and the one being drawn, and one for a copy held a moment longer
	static const size_t PICTURES_MOST = 4;
	static const int BYTES_PER_PIXEL = 4;
	static const char* const ENTRY = "compose";

	// compose.hlsl's Push
	struct Push { uint32_t firstRow, endRow, columns, linesAt; };

	const std::vector<ShaderCode>& composeShaders()
	{
		static const std::vector<ShaderCode> shaders = {
			{ SDL_GPU_SHADERFORMAT_DXBC, compose_dxbc, compose_dxbc_size },
			{ SDL_GPU_SHADERFORMAT_SPIRV, compose_spv, compose_spv_size },
			{ SDL_GPU_SHADERFORMAT_MSL, compose_metal, compose_metal_size },
		};
		return shaders;
	}

	SDL_GPUShaderFormat composeFormats()
	{
		return SDL_GPU_SHADERFORMAT_DXBC | SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL;
	}

	std::shared_ptr<Picture> GpuComposer::fail(const char* what, std::string& why)
	{
		why = std::string(what) + ": " + SDL_GetError();
		broken = true;
		return nullptr;
	}

	bool GpuComposer::open(SDL_GPUDevice* on, std::string& why, const std::vector<ShaderCode>& shaders)
	{
		close();
		if(!VDP2_LITTLE_ENDIAN) { why = "this computer's words are big-endian"; return false; }
		if(!SDL_GPUTextureSupportsFormat(on, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTURETYPE_2D,
			SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE))
		{
			why = "the GPU can't write a picture from a compute shader";
			return false;
		}
		const SDL_GPUShaderFormat takes = SDL_GetGPUShaderFormats(on);
		const ShaderCode* code = nullptr;
		for(const ShaderCode& s : shaders) if(!code && (takes & s.format)) code = &s;
		if(!code) { why = std::string("no compiled shader for ") + SDL_GetGPUDeviceDriver(on); return false; }

		SDL_GPUComputePipelineCreateInfo info = {};
		info.code = code->bytes;
		info.code_size = code->size;
		info.entrypoint = ENTRY;
		info.format = code->format;
		info.num_readonly_storage_buffers = 3;
		info.num_readwrite_storage_textures = 1;
		info.num_uniform_buffers = 1;
		info.threadcount_x = GROUP_W;
		info.threadcount_y = GROUP_H;
		info.threadcount_z = 1;
		device = on;
		broken = false;
		pipeline = SDL_CreateGPUComputePipeline(device, &info);
		if(!pipeline || !grow(vram, vramHas, VRAM_BYTES) || !grow(banks, banksHas, BANKS_BYTES) || !grow(params, paramsHas, PARAMS_FIRST) ||
			!growTransfer(VRAM_BYTES + BANKS_BYTES + PARAMS_FIRST))
		{
			why = std::string("the GPU can't take the composer: ") + SDL_GetError();
			close();
			return false;
		}
		return true;
	}

	void GpuComposer::close()
	{
		if(!device) return;
		for(const std::shared_ptr<Picture>& picture : pictures)
		{
			if(picture->texture) SDL_ReleaseGPUTexture(device, picture->texture);
			picture->texture = nullptr;
		}
		pictures.clear();
		if(vram) SDL_ReleaseGPUBuffer(device, vram);
		if(banks) SDL_ReleaseGPUBuffer(device, banks);
		if(params) SDL_ReleaseGPUBuffer(device, params);
		if(transfer) SDL_ReleaseGPUTransferBuffer(device, transfer);
		if(pipeline) SDL_ReleaseGPUComputePipeline(device, pipeline);
		vram = banks = params = nullptr;
		transfer = nullptr;
		pipeline = nullptr;
		vramHas = banksHas = paramsHas = transferHas = 0;
		device = nullptr;
	}

	bool GpuComposer::grow(SDL_GPUBuffer*& buffer, size_t& has, size_t needed)
	{
		if(buffer && has >= needed) return true;
		if(buffer) SDL_ReleaseGPUBuffer(device, buffer);   // SDL keeps it until the GPU is done with it
		size_t size = has ? has : needed;
		while(size < needed) size *= 2;
		SDL_GPUBufferCreateInfo info = {};
		info.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ;
		info.size = static_cast<Uint32>(size);
		buffer = SDL_CreateGPUBuffer(device, &info);
		has = buffer ? size : 0;
		return buffer != nullptr;
	}

	bool GpuComposer::growTransfer(size_t needed)
	{
		if(transfer && transferHas >= needed) return true;
		if(transfer) SDL_ReleaseGPUTransferBuffer(device, transfer);
		size_t size = transferHas ? transferHas : needed;
		while(size < needed) size *= 2;
		SDL_GPUTransferBufferCreateInfo info = {};
		info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		info.size = static_cast<Uint32>(size);
		transfer = SDL_CreateGPUTransferBuffer(device, &info);
		transferHas = transfer ? size : 0;
		return transfer != nullptr;
	}

	std::shared_ptr<Picture> GpuComposer::freePicture()
	{
		// Only this list gives a picture out, so one it alone holds stays so
		for(const std::shared_ptr<Picture>& picture : pictures) if(picture.use_count() == 1) return picture;
		if(pictures.size() == PICTURES_MOST) return nullptr;
		SDL_GPUTextureCreateInfo info = {};
		info.type = SDL_GPU_TEXTURETYPE_2D;
		info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
		info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE;
		info.width = VDP2_MAX_WIDTH;
		info.height = VDP2_MAX_HEIGHT;
		info.layer_count_or_depth = 1;
		info.num_levels = 1;
		std::shared_ptr<Picture> picture = std::make_shared<Picture>();
		picture->texture = SDL_CreateGPUTexture(device, &info);
		if(!picture->texture) return nullptr;
		pictures.push_back(picture);
		return picture;
	}

	std::shared_ptr<Picture> GpuComposer::draw(Vdp2& vdp2, Vdp1& vdp1, bool& displayOff, std::string& why)
	{
		if(!plan.plan(vdp2, vdp1, displayOff, why)) return nullptr;
		return draw(plan, vdp2, &vdp1, why);
	}

	std::shared_ptr<Picture> GpuComposer::draw(const FramePlan& frame, const Vdp2& vdp2, const Vdp1* vdp1, std::string& why)
	{
		if(!device || broken) { why = "the GPU's composer isn't on"; return nullptr; }
		if(frame.width > VDP2_MAX_WIDTH || frame.height > VDP2_MAX_HEIGHT) { why = "a picture larger than the VDP2's"; return nullptr; }
		const SystemBus& bus = *vdp2.bus;
		if(vdp1 && (vdp1->_fbDisplay.size() != BANK_BYTES || (frame.bothBanks && bus.vdp1Fb.size() != BANK_BYTES)))
		{
			why = "not the console's frame buffers";
			return nullptr;
		}
		const size_t bankBytes = !vdp1 ? 0 : (frame.bothBanks ? BANKS_BYTES : BANK_BYTES);
		const size_t paramBytes = frame.params.size() * sizeof(uint32_t);
		const size_t banksAt = VRAM_BYTES, paramsAt = banksAt + bankBytes, blocksAt = paramsAt + paramBytes;
		if(!grow(params, paramsHas, paramBytes) || !growTransfer(blocksAt + frame.blockBytes.size())) return fail("no memory for a frame", why);
		std::shared_ptr<Picture> picture = freePicture();
		if(!picture)
		{
			if(pictures.size() < PICTURES_MOST) return fail("no texture for a frame", why);
			why = "every picture is in use";
			return nullptr;
		}

		uint8_t* to = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(device, transfer, true));
		if(!to) return fail("the frame can't be sent", why);
		std::memcpy(to, bus.vdp2Vram.data(), VRAM_BYTES);
		if(vdp1) std::memcpy(to + banksAt, vdp1->_fbDisplay.data(), BANK_BYTES);
		if(vdp1 && frame.bothBanks) std::memcpy(to + banksAt + BANK_BYTES, bus.vdp1Fb.data(), BANK_BYTES);
		std::memcpy(to + paramsAt, frame.params.data(), paramBytes);
		if(!frame.blockBytes.empty()) std::memcpy(to + blocksAt, frame.blockBytes.data(), frame.blockBytes.size());
		SDL_UnmapGPUTransferBuffer(device, transfer);

		SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device);
		if(!cmd) return fail("no command buffer", why);
		// `cycle` gives this frame another copy of a buffer the GPU may still be reading for the frame before; a changed
		// block goes over the copy this frame has.
		const auto send = [this](SDL_GPUCopyPass* pass, SDL_GPUBuffer* buffer, size_t from, size_t at, size_t bytes, bool cycle)
		{
			if(!bytes) return;
			SDL_GPUTransferBufferLocation source = {};
			source.transfer_buffer = transfer;
			source.offset = static_cast<Uint32>(from);
			SDL_GPUBufferRegion region = {};
			region.buffer = buffer;
			region.offset = static_cast<Uint32>(at);
			region.size = static_cast<Uint32>(bytes);
			SDL_UploadToGPUBuffer(pass, &source, &region, cycle);
		};
		SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
		if(!copy) { SDL_CancelGPUCommandBuffer(cmd); return fail("no copy pass", why); }
		send(copy, vram, 0, 0, VRAM_BYTES, true);
		send(copy, banks, banksAt, 0, bankBytes, true);
		send(copy, params, paramsAt, 0, paramBytes, true);
		SDL_EndGPUCopyPass(copy);

		size_t block = 0;
		for(const FramePlan::Draw& draw : frame.draws)
		{
			if(block < draw.blocksEnd)
			{
				copy = SDL_BeginGPUCopyPass(cmd);
				if(!copy) { SDL_CancelGPUCommandBuffer(cmd); return fail("no copy pass", why); }
				for(; block < draw.blocksEnd; block++)
					send(copy, vram, blocksAt + block * FramePlan::BLOCK_BYTES, frame.blocks[block], FramePlan::BLOCK_BYTES, false);
				SDL_EndGPUCopyPass(copy);
			}
			if(draw.endRow <= draw.firstRow) continue;
			SDL_GPUStorageTextureReadWriteBinding target = {};
			target.texture = picture->texture;
			SDL_GPUComputePass* pass = SDL_BeginGPUComputePass(cmd, &target, 1, nullptr, 0);
			if(!pass) { SDL_CancelGPUCommandBuffer(cmd); return fail("no compute pass", why); }
			SDL_BindGPUComputePipeline(pass, pipeline);
			SDL_GPUBuffer* const reads[] = { vram, banks, params };
			SDL_BindGPUComputeStorageBuffers(pass, 0, reads, 3);
			const Push push = { static_cast<uint32_t>(draw.firstRow), static_cast<uint32_t>(draw.endRow),
				static_cast<uint32_t>(frame.width), draw.linesAt };
			SDL_PushGPUComputeUniformData(cmd, 0, &push, sizeof push);
			SDL_DispatchGPUCompute(pass, static_cast<Uint32>((frame.width + GROUP_W - 1) / GROUP_W),
				static_cast<Uint32>((draw.endRow - draw.firstRow + GROUP_H - 1) / GROUP_H), 1);
			SDL_EndGPUComputePass(pass);
		}
		if(!SDL_SubmitGPUCommandBuffer(cmd)) return fail("the frame can't be drawn", why);
		picture->width = frame.width;
		picture->height = frame.height;
		return picture;
	}

	bool GpuComposer::read(const Picture& picture, std::vector<uint8_t>& rgba, std::string& why)
	{
		const size_t bytes = static_cast<size_t>(picture.width) * picture.height * BYTES_PER_PIXEL;
		SDL_GPUTransferBufferCreateInfo info = {};
		info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
		info.size = static_cast<Uint32>(bytes);
		SDL_GPUTransferBuffer* back = SDL_CreateGPUTransferBuffer(device, &info);
		if(!back) { fail("the picture can't be read back", why); return false; }
		SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device);
		SDL_GPUCopyPass* copy = cmd ? SDL_BeginGPUCopyPass(cmd) : nullptr;
		bool ok = copy != nullptr;
		if(ok)
		{
			SDL_GPUTextureRegion source = {};
			source.texture = picture.texture;
			source.w = static_cast<Uint32>(picture.width);
			source.h = static_cast<Uint32>(picture.height);
			source.d = 1;
			SDL_GPUTextureTransferInfo destination = {};
			destination.transfer_buffer = back;
			SDL_DownloadFromGPUTexture(copy, &source, &destination);
			SDL_EndGPUCopyPass(copy);
			SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
			ok = fence && SDL_WaitForGPUFences(device, true, &fence, 1);
			if(fence) SDL_ReleaseGPUFence(device, fence);
		}
		else if(cmd) SDL_CancelGPUCommandBuffer(cmd);
		const void* from = ok ? SDL_MapGPUTransferBuffer(device, back, false) : nullptr;
		if(from)
		{
			rgba.resize(bytes);
			std::memcpy(rgba.data(), from, bytes);
			SDL_UnmapGPUTransferBuffer(device, back);
		}
		else fail("the picture can't be read back", why);
		SDL_ReleaseGPUTransferBuffer(device, back);
		return from != nullptr;
	}
}
}
