/**
 *    Name:         pictures.cpp
 *    Description:  The gallery's pictures as GPU textures (#263): decoded by stb_image on a thread, uploaded in the
 *                  frame's copy pass as present.cpp uploads the machine's frame.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     18-12-2026 (0.1.1: moveTo, the GPU device replaced at the start, #887), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/pictures.h"

#include "stb_image.h"

#include <cstring>

namespace saturn
{
namespace app
{
	// RGBA, 4 bytes a pixel: what stb_image gives when asked for 4 channels and what the texture holds.
	constexpr int PICTURE_CHANNELS = 4;

	Pictures::Pictures(SDL_GPUDevice* device) : device(device)
	{
		decoder = std::thread(&Pictures::decode, this);
	}

	Pictures::~Pictures()
	{
		{
			std::lock_guard<std::mutex> guard(lock);
			quit = true;
		}
		wake.notify_all();
		if(decoder.joinable()) decoder.join();
		for(auto& [path, entry] : entries)
			if(entry.texture) SDL_ReleaseGPUTexture(device, entry.texture);
		for(SDL_GPUTexture* t : retired) SDL_ReleaseGPUTexture(device, t);
	}

	ImTextureID Pictures::get(const std::string& path, ImVec2& size)
	{
		if(path.empty()) return ImTextureID_Invalid;
		std::lock_guard<std::mutex> guard(lock);
		auto it = entries.find(path);
		if(it == entries.end())
		{
			entries[path];
			queue.push_back(path);
			wake.notify_one();
			return ImTextureID_Invalid;
		}
		if(it->second.state != Entry::READY) return ImTextureID_Invalid;
		size = ImVec2((float)it->second.width, (float)it->second.height);
		return (ImTextureID)(intptr_t)it->second.texture;
	}

	void Pictures::forget(const std::string& path)
	{
		std::lock_guard<std::mutex> guard(lock);
		auto it = entries.find(path);
		if(it == entries.end() || it->second.state == Entry::QUEUED) return;   // a queued one decodes the new file
		if(it->second.texture) retired.push_back(it->second.texture);
		entries.erase(it);
	}

	void Pictures::moveTo(SDL_GPUDevice* next)
	{
		std::lock_guard<std::mutex> guard(lock);
		for(auto it = entries.begin(); it != entries.end();)
		{
			if(it->second.texture == nullptr) { ++it; continue; }
			SDL_ReleaseGPUTexture(device, it->second.texture);
			it = entries.erase(it);
		}
		for(SDL_GPUTexture* t : retired) SDL_ReleaseGPUTexture(device, t);
		retired.clear();
		device = next;
	}

	void Pictures::decode()
	{
		for(;;)
		{
			std::string path;
			{
				std::unique_lock<std::mutex> guard(lock);
				wake.wait(guard, [this] { return quit || !queue.empty(); });
				if(quit) return;
				path = queue.front();
				queue.pop_front();
			}
			int w = 0, h = 0, n = 0;
			stbi_uc* pixels = stbi_load(path.c_str(), &w, &h, &n, PICTURE_CHANNELS);
			std::lock_guard<std::mutex> guard(lock);
			auto it = entries.find(path);
			if(it == entries.end()) { if(pixels) stbi_image_free(pixels); continue; }
			if(!pixels || w <= 0 || h <= 0) it->second.state = Entry::FAILED;
			else
			{
				it->second.rgba.assign(pixels, pixels + (size_t)w * h * PICTURE_CHANNELS);
				it->second.width = w;
				it->second.height = h;
				it->second.state = Entry::DECODED;
			}
			if(pixels) stbi_image_free(pixels);
		}
	}

	void Pictures::upload(SDL_GPUCommandBuffer* cmd)
	{
		std::lock_guard<std::mutex> guard(lock);
		// The textures forgotten before the last frame was submitted: nothing of this frame draws them.
		for(SDL_GPUTexture* t : retired) SDL_ReleaseGPUTexture(device, t);
		retired.clear();
		for(auto& [path, entry] : entries)
		{
			if(entry.state != Entry::DECODED) continue;
			const Uint32 bytes = (Uint32)entry.rgba.size();
			SDL_GPUTextureCreateInfo info = {};
			info.type = SDL_GPU_TEXTURETYPE_2D;
			info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
			info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
			info.width = (Uint32)entry.width;
			info.height = (Uint32)entry.height;
			info.layer_count_or_depth = 1;
			info.num_levels = 1;
			SDL_GPUTexture* texture = SDL_CreateGPUTexture(device, &info);
			SDL_GPUTransferBufferCreateInfo tinfo = {};
			tinfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
			tinfo.size = bytes;
			SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device, &tinfo);
			void* to = transfer ? SDL_MapGPUTransferBuffer(device, transfer, false) : nullptr;
			SDL_GPUCopyPass* copy = to && texture ? SDL_BeginGPUCopyPass(cmd) : nullptr;
			if(!copy)
			{
				if(to) SDL_UnmapGPUTransferBuffer(device, transfer);
				if(transfer) SDL_ReleaseGPUTransferBuffer(device, transfer);
				if(texture) SDL_ReleaseGPUTexture(device, texture);
				entry.state = Entry::FAILED;
				entry.rgba.clear();
				continue;
			}
			std::memcpy(to, entry.rgba.data(), bytes);
			SDL_UnmapGPUTransferBuffer(device, transfer);
			SDL_GPUTextureTransferInfo source = {};
			source.transfer_buffer = transfer;
			SDL_GPUTextureRegion destination = {};
			destination.texture = texture;
			destination.w = info.width;
			destination.h = info.height;
			destination.d = 1;
			SDL_UploadToGPUTexture(copy, &source, &destination, false);
			SDL_EndGPUCopyPass(copy);
			// Released now, freed by SDL once the command buffer that reads it has run.
			SDL_ReleaseGPUTransferBuffer(device, transfer);
			entry.texture = texture;
			entry.state = Entry::READY;
			entry.rgba.clear();
			entry.rgba.shrink_to_fit();
		}
	}
}
}
