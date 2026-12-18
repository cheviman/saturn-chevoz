/**
 *    Name:         texture_cache.h
 *    Description:  Small RGBA pictures of the interface as SDL_GPU textures Dear ImGui draws (#264): the States tab's
 *                  thumbnails. ImGui's SDL_GPU backend takes an SDL_GPUTexture* as its ImTextureID.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     18-12-2026 (0.1.1: moveTo, the GPU device replaced at the start, #887), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <map>
#include <vector>

namespace saturn
{
namespace app
{
	class TextureCache
	{
	public:
		explicit TextureCache(SDL_GPUDevice* device) : device(device) {}
		~TextureCache();
		TextureCache(const TextureCache&) = delete;
		TextureCache& operator=(const TextureCache&) = delete;

		// Keeps `rgba` (width * height * 4 bytes) for `key`, to be uploaded by the next flush(); the key's texture
		// until then is the one before, if any. A picture with no pixels or too few bytes erases the key.
		void set(int key, const std::vector<uint8_t>& rgba, int width, int height);
		void erase(int key);
		void clear();
		// The GPU device replaced (#887): every texture released on the old device and forgotten, as clear(); the
		// pictures come back when their owner sets them again (the States tab, once its slots are read again).
		void moveTo(SDL_GPUDevice* next) { clear(); device = next; }
		// Uploads every picture set since the last flush through one copy pass on `cmd`; call it before any render
		// pass of `cmd`, as Presenter::upload.
		void flush(SDL_GPUCommandBuffer* cmd);
		// The key's texture (nullptr when none was uploaded), and its size.
		SDL_GPUTexture* get(int key) const;
		bool size(int key, int& width, int& height) const;

	private:
		struct Entry
		{
			SDL_GPUTexture* texture = nullptr;
			int width = 0, height = 0;
		};
		struct Pending
		{
			std::vector<uint8_t> rgba;
			int width = 0, height = 0;
		};
		SDL_GPUDevice* device;
		std::map<int, Entry> entries;
		std::map<int, Pending> pending;
	};
}
}
