/**
 *    Name:         texture_cache.cpp
 *    Description:  Uploads small RGBA interface pictures as SDL_GPU textures for Dear ImGui to draw.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/texture_cache.h"

#include <cstring>

namespace saturn
{
namespace app
{
	TextureCache::~TextureCache()
	{
		clear();
	}

	void TextureCache::set(int key, const std::vector<uint8_t>& rgba, int width, int height)
	{
		if(width <= 0 || height <= 0 || rgba.size() < (size_t)width * height * 4)
		{
			erase(key);
			return;
		}
		pending[key] = Pending{rgba, width, height};
	}

	void TextureCache::erase(int key)
	{
		pending.erase(key);
		auto it = entries.find(key);
		if(it != entries.end())
		{
			if(it->second.texture != nullptr)
			{
				SDL_ReleaseGPUTexture(device, it->second.texture);
			}
			entries.erase(it);
		}
	}

	void TextureCache::clear()
	{
		for(auto& [key, entry] : entries)
		{
			if(entry.texture != nullptr)
			{
				SDL_ReleaseGPUTexture(device, entry.texture);
			}
		}
		entries.clear();
		pending.clear();
	}

	void TextureCache::flush(SDL_GPUCommandBuffer* cmd)
	{
		if(pending.empty())
		{
			return;
		}

		SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
		if(copy == nullptr)
		{
			pending.clear();
			return;
		}

		for(auto& [key, p] : pending)
		{
			size_t bytes = (size_t)p.width * p.height * 4;

			auto it = entries.find(key);
			if(it != entries.end())
			{
				if(it->second.texture != nullptr && (it->second.width != p.width || it->second.height != p.height))
				{
					SDL_ReleaseGPUTexture(device, it->second.texture);
					it->second.texture = nullptr;
				}
			}

			if(it == entries.end() || it->second.texture == nullptr)
			{
				SDL_GPUTextureCreateInfo info = {};
				info.type = SDL_GPU_TEXTURETYPE_2D;
				info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
				info.width = p.width;
				info.height = p.height;
				info.layer_count_or_depth = 1;
				info.num_levels = 1;
				SDL_GPUTexture* tex = SDL_CreateGPUTexture(device, &info);
				if(tex == nullptr)
				{
					continue;
				}
				if(it == entries.end())
				{
					it = entries.emplace(key, Entry{tex, p.width, p.height}).first;
				}
				else
				{
					it->second.texture = tex;
					it->second.width = p.width;
					it->second.height = p.height;
				}
			}

			SDL_GPUTransferBufferCreateInfo tinfo = {};
			tinfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
			tinfo.size = (Uint32)bytes;
			SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device, &tinfo);
			if(transfer == nullptr)
			{
				if(it->second.texture != nullptr)
				{
					SDL_ReleaseGPUTexture(device, it->second.texture);
					it->second.texture = nullptr;
				}
				continue;
			}

			void* to = SDL_MapGPUTransferBuffer(device, transfer, false);
			if(to != nullptr)
			{
				std::memcpy(to, p.rgba.data(), bytes);
				SDL_UnmapGPUTransferBuffer(device, transfer);

				SDL_GPUTextureTransferInfo source = {};
				source.transfer_buffer = transfer;
				source.offset = 0;

				SDL_GPUTextureRegion destination = {};
				destination.texture = it->second.texture;
				destination.w = p.width;
				destination.h = p.height;
				destination.d = 1;

				SDL_UploadToGPUTexture(copy, &source, &destination, true);
			}

			// The transfer buffer is kept alive by the command buffer until it is done.
			SDL_ReleaseGPUTransferBuffer(device, transfer);
		}

		SDL_EndGPUCopyPass(copy);
		pending.clear();
	}

	SDL_GPUTexture* TextureCache::get(int key) const
	{
		auto it = entries.find(key);
		if(it != entries.end())
		{
			return it->second.texture;
		}
		return nullptr;
	}

	bool TextureCache::size(int key, int& width, int& height) const
	{
		auto it = entries.find(key);
		if(it != entries.end())
		{
			width = it->second.width;
			height = it->second.height;
			return true;
		}
		return false;
	}
}
}
