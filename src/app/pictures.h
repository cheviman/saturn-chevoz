/**
 *    Name:         pictures.h
 *    Description:  The gallery's pictures as GPU textures (#90): each image file decoded once by stb_image on a
 *                  thread of its own and uploaded to an SDL_GPU texture that Dear ImGui draws.
 *    Version:      0.1.3
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.1.3: forgetAll, #368), 27-12-2026 (0.1.2: paths taken as UTF-8, #356), 18-12-2026 (0.1.1: moveTo, the GPU device replaced at the start, #293), 29-11-2026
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
	// A picture file's RGBA pixels, row after row; false when it can't be read or decoded. `path` is UTF-8, which
	// stb_image's own file read would take as the code page's (#356).
	bool decodePicture(const std::string& path, std::vector<uint8_t>& rgba, int& width, int& height);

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
		// Every file is read again on its next get(), a failed one too: the user changed some of them (#368). Called
		// before the frame's interface is drawn: the next upload() releases the textures.
		void forgetAll();
		// The GPU device replaced (#293): the uploaded textures are released on the old device and their files
		// forgotten, so the next get() decodes them again for `next`; what is still queued or decoded waits as it was.
		void moveTo(SDL_GPUDevice* next);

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
