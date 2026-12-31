/**
 *    Name:         present.cpp
 *    Description:  The composed frame on the GPU for chevoz's window (#88): uploaded to a texture and blitted to the
 *                  swapchain at the size the presentation settings ask for. No shader of ours: SDL_BlitGPUTexture.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (0.1.1: #383, a frame the GPU drew), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/present.h"

#include "vdp2_gpu/gpu_composer.h"

#include <cstring>

namespace saturn
{
namespace app
{
	// 4:3, the aspect every Saturn video mode shows on a TV (320x240, 352x240, 640x480, 704x480).
	#define ASPECT_W 4
	#define ASPECT_H 3

	SDL_Rect frameRect(int frameW, int frameH, int targetW, int targetH, int top, bool integerScale, int aspect)
	{
		if(frameW <= 0 || frameH <= 0)
		{
			return {0, top, 0, 0};
		}

		int availH = targetH - top;
		// Stretch: the whole area, whatever the frame's shape (#91's Video setting).
		if(aspect == ASPECT_STRETCH)
		{
			return {0, top, targetW, availH};
		}
		// The picture's shape: a TV's 4:3 whatever the resolution (the console's output, every mode fills the same
		// screen), or the frame's own pixels square.
		const int aspectW = aspect == ASPECT_SQUARE ? frameW : ASPECT_W;
		const int aspectH = aspect == ASPECT_SQUARE ? frameH : ASPECT_H;
		int w, h;

		if(integerScale)
		{
			int scale = availH / frameH;
			if(scale < 1)
			{
				scale = 1;
			}
			h = frameH * scale;
			w = h * aspectW / aspectH;
			while(scale > 1 && w > targetW)
			{
				--scale;
				h = frameH * scale;
				w = h * aspectW / aspectH;
			}
		}
		else
		{
			h = availH;
			w = h * aspectW / aspectH;
			if(w > targetW)
			{
				w = targetW;
				h = w * aspectH / aspectW;
			}
		}

		int x = (targetW - w) / 2;
		int y = top + (availH - h) / 2;
		return {x, y, w, h};
	}

	Presenter::Presenter(SDL_GPUDevice* device)
		: device(device)
	{
	}

	Presenter::~Presenter()
	{
		release();
	}

	void Presenter::release()
	{
		picture.reset();
		if(texture != nullptr)
		{
			SDL_ReleaseGPUTexture(device, texture);
			texture = nullptr;
		}
		if(transfer != nullptr)
		{
			SDL_ReleaseGPUTransferBuffer(device, transfer);
			transfer = nullptr;
		}
		width = 0;
		height = 0;
	}

	void Presenter::upload(SDL_GPUCommandBuffer* cmd, const Frame& frame)
	{
		if(frame.width <= 0 || frame.height <= 0)
		{
			return;
		}
		if(frame.picture && frame.picture->texture)
		{
			picture = frame.picture;
			return;
		}
		size_t needed = (size_t)frame.width * frame.height * 4;
		if(frame.rgba.size() < needed)
		{
			return;
		}
		picture.reset();

		if(texture == nullptr || frame.width != width || frame.height != height)
		{
			release();

			SDL_GPUTextureCreateInfo info = {};
			info.type = SDL_GPU_TEXTURETYPE_2D;
			info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
			info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
			info.width = frame.width;
			info.height = frame.height;
			info.layer_count_or_depth = 1;
			info.num_levels = 1;
			texture = SDL_CreateGPUTexture(device, &info);

			SDL_GPUTransferBufferCreateInfo tinfo = {};
			tinfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
			tinfo.size = (Uint32)needed;
			transfer = SDL_CreateGPUTransferBuffer(device, &tinfo);

			if(texture == nullptr || transfer == nullptr)
			{
				release();
				return;
			}

			width = frame.width;
			height = frame.height;
		}

		void* to = SDL_MapGPUTransferBuffer(device, transfer, true);
		if(to != nullptr)
		{
			std::memcpy(to, frame.rgba.data(), needed);
			SDL_UnmapGPUTransferBuffer(device, transfer);
		}

		SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
		if(copy != nullptr)
		{
			SDL_GPUTextureTransferInfo source = {};
			source.transfer_buffer = transfer;
			source.offset = 0;

			SDL_GPUTextureRegion destination = {};
			destination.texture = texture;
			destination.w = width;
			destination.h = height;
			destination.d = 1;

			SDL_UploadToGPUTexture(copy, &source, &destination, true);
			SDL_EndGPUCopyPass(copy);
		}
	}

	void Presenter::draw(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, int targetW, int targetH, int top,
		const Presentation& present, SDL_FColor clear)
	{
		SDL_GPUColorTargetInfo colour = {};
		colour.texture = target;
		colour.clear_color = clear;
		colour.load_op = SDL_GPU_LOADOP_CLEAR;
		colour.store_op = SDL_GPU_STOREOP_STORE;

		SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &colour, 1, nullptr);
		if(pass != nullptr)
		{
			SDL_EndGPURenderPass(pass);
		}

		SDL_GPUTexture* from = picture ? picture->texture : texture;
		const int frameW = picture ? picture->width : width;
		const int frameH = picture ? picture->height : height;
		if(from == nullptr)
		{
			return;
		}

		SDL_Rect r = frameRect(frameW, frameH, targetW, targetH, top, present.integerScale, present.aspect);
		if(r.w <= 0)
		{
			return;
		}

		// The GPU scales the frame composed, by it (#383) or by the machine; the frame hash is taken before it (docs/decisions.md,
		// #88), and the blit needs no shader of ours.
		SDL_GPUBlitInfo blit = {};
		blit.source.texture = from;
		blit.source.w = frameW;
		blit.source.h = frameH;
		blit.destination.texture = target;
		blit.destination.x = r.x;
		blit.destination.y = r.y;
		blit.destination.w = r.w;
		blit.destination.h = r.h;
		blit.load_op = SDL_GPU_LOADOP_LOAD;
		blit.filter = present.linearFilter ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
		SDL_BlitGPUTexture(cmd, &blit);
	}
}
}
