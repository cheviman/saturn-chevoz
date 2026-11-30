/**
 *    Name:         pictures.h
 *    Description:  The gallery's pictures as GPU textures (#263): each image file decoded once by stb_image on a
 *                  thread of its own and uploaded to an SDL_GPU texture that Dear ImGui draws.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <SDL3/SDL.h>
#include <imgui.h>

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace saturn
{
namespace app
{
	class Pictures
	{
	public:
		explicit Pictures(SDL_GPUDevice* device);
		~Pictures();   // the decoder stopped, every texture released

		// The texture of an image file and its size in pixels, asked for on the first call: decoded on the
		// decoder's thread, uploaded by the next upload(). ImTextureID_Invalid until then, and for a file that
		// can't be decoded (PNG and JPEG are; anything else isn't).
		ImTextureID get(const std::string& path, ImVec2& size);
		// Uploads what the decoder finished, in a copy pass of `cmd`; before the frame's render pass.
		void upload(SDL_GPUCommandBuffer* cmd);
		// The file changed (a new frame of the game was written): it is decoded again on the next get().
		void forget(const std::string& path);

	private:
		struct Entry
		{
			enum State { QUEUED, DECODED, READY, FAILED } state = QUEUED;
			std::vector<uint8_t> rgba;     // the decoded pixels, until uploaded
			int width = 0, height = 0;
			SDL_GPUTexture* texture = nullptr;
		};
		void decode();

		SDL_GPUDevice* device;
		std::thread decoder;
		bool quit = false;
		std::mutex lock;                   // guards entries, queue and quit
		std::condition_variable wake;
		std::map<std::string, Entry> entries;
		std::deque<std::string> queue;
		std::vector<SDL_GPUTexture*> retired;   // forgotten textures, released after the next upload's submit
	};
}
}
