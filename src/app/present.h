/**
 *    Name:         present.h
 *    Description:  The composed frame on the GPU for chevoz's window (#261): uploaded to a texture and blitted to the
 *                  swapchain at the size the presentation settings ask for. No shader of ours: SDL_BlitGPUTexture.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     18-12-2026 (0.1.1: moveTo, the GPU device replaced at the start, #887), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/app.h"
#include "app/core_thread.h"

#include <SDL3/SDL.h>

namespace saturn
{
namespace app
{
	// Where the frame lands inside a target of `targetW` x `targetH` pixels, below `top` pixels kept for the menu
	// bar: a 4:3 picture (every Saturn width, 320, 352, 640 or 704, shows 4:3 on a TV), centred; with integerScale
	// its height is the largest whole multiple of the frame's height that fits (at least one), otherwise the largest
	// 4:3 that fits. Pure arithmetic, so it is tested without a GPU.
	SDL_Rect frameRect(int frameW, int frameH, int targetW, int targetH, int top, bool integerScale, int aspect);

	class Presenter
	{
	public:
		explicit Presenter(SDL_GPUDevice* device);
		~Presenter();
		Presenter(const Presenter&) = delete;
		Presenter& operator=(const Presenter&) = delete;

		// Copies `frame` into the texture through a copy pass on `cmd`, making the texture and its transfer
		// buffer again when the frame's size changed. Call before any render pass of `cmd`.
		void upload(SDL_GPUCommandBuffer* cmd, const Frame& frame);
		bool hasFrame() const { return texture != nullptr; }
		// Forgets the frame, so draw() only clears: the run was stopped.
		void forget() { release(); }
		// The GPU device replaced (#887: lost at the start, made again on WARP): what was made on the old one is
		// released there, and the next upload makes it on `next`.
		void moveTo(SDL_GPUDevice* next) { release(); device = next; }
		// Clears `target` to `clear` and blits the last uploaded frame into frameRect(...). Without a frame it only
		// clears.
		void draw(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, int targetW, int targetH, int top,
			const Presentation& present, SDL_FColor clear);

	private:
		void release();

		SDL_GPUDevice* device;
		SDL_GPUTexture* texture = nullptr;
		SDL_GPUTransferBuffer* transfer = nullptr;
		int width = 0;
		int height = 0;
	};
}
}
