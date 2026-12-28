/**
 *    Name:         pictures.cpp
 *    Description:  The gallery's pictures as GPU textures (#90): decoded by stb_image on a thread, uploaded in the
 *                  frame's copy pass as present.cpp uploads the machine's frame.
 *    Version:      0.1.3
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.1.3: forgetAll, #368), 27-12-2026 (0.1.2: paths taken as UTF-8, #356), 18-12-2026 (0.1.1: moveTo, the GPU device replaced at the start, #293), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/pictures.h"
#include "machine/host_text.h"

#include "stb_image.h"

#include <climits>
#include <cstring>
#include <fstream>
#include <iterator>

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

	void Pictures::forgetAll()
	{
		std::lock_guard<std::mutex> guard(lock);
		for(auto it = entries.begin(); it != entries.end();)
		{
			if(it->second.state == Entry::QUEUED) { ++it; continue; }   // as forget()
			if(it->second.texture) retired.push_back(it->second.texture);
			it = entries.erase(it);
		}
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

	bool decodePicture(const std::string& path, std::vector<uint8_t>& rgba, int& width, int& height)
	{
		// Read here and decoded from memory: stb_image's own file read takes the code page's bytes (#356).
		std::ifstream in(pathFromUtf8(path), std::ios::binary);
		const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if(file.empty() || file.size() > INT_MAX) return false;
		int n = 0;
		stbi_uc* pixels = stbi_load_from_memory(file.data(), (int)file.size(), &width, &height, &n, PICTURE_CHANNELS);
		if(!pixels) return false;
		const bool ok = width > 0 && height > 0;
		if(ok) rgba.assign(pixels, pixels + (size_t)width * height * PICTURE_CHANNELS);
		stbi_image_free(pixels);
		return ok;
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
			int w = 0, h = 0;
			std::vector<uint8_t> pixels;
			const bool decoded = decodePicture(path, pixels, w, h);
			std::lock_guard<std::mutex> guard(lock);
			auto it = entries.find(path);
			if(it == entries.end()) continue;
			if(!decoded) it->second.state = Entry::FAILED;
			else
			{
				it->second.rgba = std::move(pixels);
				it->second.width = w;
				it->second.height = h;
				it->second.state = Entry::DECODED;
			}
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
