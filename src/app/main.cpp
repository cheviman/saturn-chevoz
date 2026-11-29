/**
 *    Name:         main.cpp
 *    Description:  saturn, the native emulator with a window (#261): SDL3 for the window, audio, gamepads and file
 *                  dialogs, SDL_GPU to present, Dear ImGui for the menus; the machine runs on its own thread.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/app.h"
#include "app/core_thread.h"
#include "app/icons.h"
#include "app/pad_input.h"
#include "app/present.h"
#include "app/ui_theme.h"
#include "app/ui_user.h"
#if SATURN_DEV_LAYER
#include "app/ui_dev.h"
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

// The window at a content scale of 1: 4:3, so the picture fills it edge to edge (960x720 is 320x240 three times).
#define WINDOW_WIDTH       960
#define WINDOW_HEIGHT      720
// 4:3: every Saturn width shows 4:3 on a TV (present.h).
#define PICTURE_ASPECT     (4.0f / 3.0f)
// The SCSP's output: stereo float at 44,100 Hz (core_thread.cpp's CORE_AUDIO_RATE, drainAudio's samples).
#define AUDIO_RATE         44100
#define AUDIO_CHANNELS     2
// The hash run waits for the core in steps this long: it only polls finished(), nothing is timed by it.
#define HASH_POLL_MS       10
#define MINIMISED_WAIT_MS  10

namespace saturn
{
namespace app
{
	// A file the open dialog chose. SDL calls the callback on a thread of its own, so the path crosses under a lock
	// and the main loop takes it.
	struct Pending
	{
		std::mutex lock;
		std::string path;
		bool ready = false;
	};

	static void SDLCALL onFileChosen(void* userdata, const char* const* filelist, int filter)
	{
		(void)filter;
		if(!filelist || !filelist[0]) return;   // cancelled, or the dialog failed
		Pending* pending = static_cast<Pending*>(userdata);
		std::lock_guard<std::mutex> guard(pending->lock);
		pending->path = filelist[0];
		pending->ready = true;
	}

	static bool takePending(Pending& pending, std::string& into)
	{
		std::lock_guard<std::mutex> guard(pending.lock);
		if(!pending.ready) return false;
		into = pending.path;
		pending.ready = false;
		return true;
	}

	static void usage(const char* program)
	{
		std::fprintf(stderr,
			"Usage: %s [--bios <file>] [--disc <file>] [--dev]\n"
			"       %s --bios <file> --frames <n> --disc <file> --frame-hashes <file> [--disc <file> --frame-hashes <file>...]\n"
			"          [--end-state <file>]\n"
			"  --dev: the development layer's panels from the start\n"
			"  --frames, --frame-hashes: no window; run n frames as fast as the machine goes and write each frame as\n"
			"    \"<frame> <FNV-1a 32 of the RGBA, 8 hex digits> <width>x<height>\", saturn_headless --frame-hashes's line.\n"
			"    Several discs power the machine on one after another in this process, each into the --frame-hashes after it\n"
			"  --end-state: a line a disc, in order: the machine's fields of saturn_headless --trace's line for its last frame\n",
			program, program);
	}

	// The hash check of #261: the same machine and the same composition as the window, without a window, so its
	// lines compare with saturn_headless --frame-hashes's. The discs power the machine on in turn on one CoreThread,
	// as the window starts one game after another (#332), so a disc's lines here compare with its own in a fresh
	// process.
	static int runHashes(const std::string& bios, const std::vector<std::string>& discs, long long frames,
		const std::vector<std::string>& outs, const std::string& endStatePath)
	{
		if(!SDL_Init(0)) { std::fprintf(stderr, "saturn: SDL_Init: %s\n", SDL_GetError()); return 1; }
		std::ofstream endStates;
		if(!endStatePath.empty())
		{
			endStates.open(endStatePath, std::ios::binary);
			if(!endStates.is_open()) { std::fprintf(stderr, "saturn: --end-state: can't write %s\n", endStatePath.c_str()); SDL_Quit(); return 1; }
		}
		CoreThread core(nullptr);
		for(size_t i = 0; i < discs.size(); i++)
		{
			std::string error;
			if(!core.start(bios, discs[i], frames, true, error)) { std::fprintf(stderr, "saturn: %s\n", error.c_str()); SDL_Quit(); return 1; }
			while(!core.finished()) SDL_Delay(HASH_POLL_MS);
			core.stop();
			std::ofstream file(outs[i], std::ios::binary);
			if(!file.is_open()) { std::fprintf(stderr, "saturn: --frame-hashes: can't write %s\n", outs[i].c_str()); SDL_Quit(); return 1; }
			char line[64];
			for(const FrameHash& h : core.frameHashes())
			{
				std::snprintf(line, sizeof line, "%lld %08x %dx%d\n", (long long)h.number, (unsigned)h.hash, h.width, h.height);
				file << line;
			}
			if(endStates.is_open()) endStates << core.endState() << '\n';
			if(!core.failure().empty()) { std::fprintf(stderr, "saturn: %s: %s\n", discs[i].c_str(), core.failure().c_str()); SDL_Quit(); return 1; }
		}
		SDL_Quit();
		return 0;
	}

	static SDL_FColor fcolor(ImU32 c)
	{
		const ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
		return SDL_FColor{v.x, v.y, v.z, v.w};
	}

	// The present mode for vsync on or off: off is IMMEDIATE where the swapchain has it, else MAILBOX, else VSYNC.
	static SDL_GPUPresentMode presentMode(SDL_GPUDevice* device, SDL_Window* window, bool vsync)
	{
		if(vsync) return SDL_GPU_PRESENTMODE_VSYNC;
		if(SDL_WindowSupportsGPUPresentMode(device, window, SDL_GPU_PRESENTMODE_IMMEDIATE)) return SDL_GPU_PRESENTMODE_IMMEDIATE;
		if(SDL_WindowSupportsGPUPresentMode(device, window, SDL_GPU_PRESENTMODE_MAILBOX)) return SDL_GPU_PRESENTMODE_MAILBOX;
		return SDL_GPU_PRESENTMODE_VSYNC;
	}

	// The disc and the BIOS given at the start power the machine on by themselves, once; after that a disc powers it
	// on when it is chosen (powerOnWith).
	static void startIfReady(App& app)
	{
		if(app.core->started() || app.core->ran() || app.biosPath.empty() || app.discPath.empty()) return;
		std::string error;
		if(!app.core->start(app.biosPath, app.discPath, 0, false, error)) app.notice = error;
	}

	// A disc chosen once the machine has run: the game going, if any, is powered off and the machine powers on again
	// with the new disc (#332), from the state a fresh process starts from (machine::build).
	static void powerOnWith(App& app, Presenter& presenter, Frame& frame, const std::string& disc)
	{
		app.discPath = disc;
		app.core->stop();
		presenter.forget();
		frame = Frame{};
		std::string error;
		if(!app.core->start(app.biosPath, app.discPath, 0, false, error)) app.notice = error;
	}

	static int runWindow(App& app)
	{
		if(!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) { std::fprintf(stderr, "saturn: SDL_Init: %s\n", SDL_GetError()); return 1; }
		float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
		if(scale <= 0.0f) scale = 1.0f;
		SDL_Window* window = SDL_CreateWindow("saturn", (int)(WINDOW_WIDTH * scale), (int)(WINDOW_HEIGHT * scale),
			SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
		if(!window) { std::fprintf(stderr, "saturn: SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
		SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
		// SPIR-V for Vulkan, DXIL for Direct3D 12, MSL and metallib for Metal: the formats ImGui's backend carries.
		SDL_GPUDevice* device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL
			| SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_METALLIB, false, nullptr);
		if(!device || !SDL_ClaimWindowForGPUDevice(device, window))
		{
			std::fprintf(stderr, "saturn: no GPU device: %s\n", SDL_GetError());
			return 1;
		}
		bool vsync = app.present.vsync;
		SDL_SetGPUSwapchainParameters(device, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode(device, window, vsync));
		SDL_ShowWindow(window);
		app.window = window;

		SDL_AudioSpec spec{};
		spec.format = SDL_AUDIO_F32;
		spec.channels = AUDIO_CHANNELS;
		spec.freq = AUDIO_RATE;
		SDL_AudioStream* sound = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
		if(sound) SDL_ResumeAudioStreamDevice(sound);
		else app.notice = "No audio device: running without sound.";

		IMGUI_CHECKVERSION();
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_DockingEnable;
		io.IniFilename = nullptr;   // the settings file is #264's
		theme::apply(scale);
		app.fonts = theme::loadFonts(scale);
		ImGui_ImplSDL3_InitForSDLGPU(window);
		ImGui_ImplSDLGPU3_InitInfo init = {};
		init.Device = device;
		init.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(device, window);
		init.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
		ImGui_ImplSDLGPU3_Init(&init);

		{
			CoreThread core(sound);
			app.core = &core;
			Presenter presenter(device);
			Frame frame;
			Pending pendingDisc, pendingBios;
			SDL_Gamepad* gamepad = nullptr;
			bool aspectLocked = false;
			startIfReady(app);

			bool done = false;
			while(!done)
			{
				SDL_Event event;
				while(SDL_PollEvent(&event))
				{
					ImGui_ImplSDL3_ProcessEvent(&event);
					if(event.type == SDL_EVENT_QUIT) done = true;
					if(event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == SDL_GetWindowID(window)) done = true;
					if(event.type == SDL_EVENT_GAMEPAD_ADDED && !gamepad) gamepad = SDL_OpenGamepad(event.gdevice.which);
					if(event.type == SDL_EVENT_GAMEPAD_REMOVED && gamepad && SDL_GetGamepadID(gamepad) == event.gdevice.which)
					{
						SDL_CloseGamepad(gamepad);
						gamepad = nullptr;
					}
					// Home on the pad opens and closes the guide whatever has the focus, as a console's guide button.
					if(event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) toggleGuide(app);
					if(event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)
					{
						const SDL_Keycode key = event.key.key;
						const bool alt = (event.key.mod & SDL_KMOD_ALT) != 0, ctrl = (event.key.mod & SDL_KMOD_CTRL) != 0;
						if(key == SDLK_ESCAPE) toggleGuide(app);
						else if(key == SDLK_RETURN && alt) app.requests.toggleFullscreen = true;
						else if(!io.WantCaptureKeyboard && !app.guideOpen)
						{
							if(key == SDLK_SPACE && core.started()) core.setPaused(!core.paused());
							else if(key == SDLK_F10 && core.started() && core.paused()) core.stepFrame();
							else if(key == SDLK_O && ctrl) app.requests.openDisc = true;
#if SATURN_DEV_LAYER
							else if(key == SDLK_F12) app.devVisible = !app.devVisible;
#endif
						}
					}
				}
				if(done || app.requests.quit) break;
				if(SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) { SDL_Delay(MINIMISED_WAIT_MS); continue; }

				// The pad goes to the game only while nothing of the interface takes it.
				if(!app.guideOpen && !io.WantCaptureKeyboard) core.setPad(0, readPad(gamepad));
				else core.setPad(0, PadBytes{});

				std::string path;
				if(takePending(pendingBios, path)) app.biosPath = path;
				if(takePending(pendingDisc, path))
				{
					if(core.ran()) powerOnWith(app, presenter, frame, path);
					else app.discPath = path;
				}
				startIfReady(app);
				if(!core.failure().empty() && app.notice.empty()) app.notice = core.failure();

				// While a game runs in a window, the window keeps the picture's 4:3, so the picture touches every edge;
				// the start screen and full screen are free.
				const bool lockAspect = core.started() && !app.present.fullscreen;
				if(lockAspect != aspectLocked)
				{
					SDL_SetWindowAspectRatio(window, lockAspect ? PICTURE_ASPECT : 0.0f, lockAspect ? PICTURE_ASPECT : 0.0f);
					aspectLocked = lockAspect;
				}

				ImGui_ImplSDLGPU3_NewFrame();
				ImGui_ImplSDL3_NewFrame();
				ImGui::NewFrame();
#if SATURN_DEV_LAYER
				if(app.devVisible) ImGui::DockSpaceOverViewport(0, nullptr, ImGuiDockNodeFlags_PassthruCentralNode);
#endif
				drawUserLayer(app);
#if SATURN_DEV_LAYER
				drawDevLayer(app);
#endif
				ImGui::Render();

				if(app.requests.openDisc)
				{
					static const SDL_DialogFileFilter discs[] = {{"Saturn discs", "cue;iso;bin;img"}};
					SDL_ShowOpenFileDialog(onFileChosen, &pendingDisc, window, discs, 1, nullptr, false);
					app.requests.openDisc = false;
				}
				if(app.requests.openBios)
				{
					static const SDL_DialogFileFilter bioses[] = {{"BIOS", "bin;rom"}};
					SDL_ShowOpenFileDialog(onFileChosen, &pendingBios, window, bioses, 1, nullptr, false);
					app.requests.openBios = false;
				}
				if(app.requests.stop)
				{
					core.stop();
					presenter.forget();
					frame = Frame{};
					if(app.guideOpen) toggleGuide(app);
					app.requests.stop = false;
				}
				if(app.requests.toggleFullscreen)
				{
					if(SDL_SetWindowFullscreen(window, !app.present.fullscreen)) app.present.fullscreen = !app.present.fullscreen;
					app.requests.toggleFullscreen = false;
				}
				if(app.present.vsync != vsync)
				{
					vsync = app.present.vsync;
					SDL_SetGPUSwapchainParameters(device, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode(device, window, vsync));
				}

				ImDrawData* draw = ImGui::GetDrawData();
				SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device);
				if(!cmd) continue;
				if(core.started() && core.takeFrame(frame)) presenter.upload(cmd, frame);   // a stopped run keeps its last frame
				SDL_GPUTexture* swapchain = nullptr;
				Uint32 width = 0, height = 0;
				SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &swapchain, &width, &height);
				if(swapchain && draw->DisplaySize.x > 0.0f && draw->DisplaySize.y > 0.0f)
				{
					// The frame first, under the interface. The GPU only scales the frame the machine composed: the
					// frame hash is taken before it (docs/decisions.md, #261). In a game the bar floats over the
					// picture, so nothing is kept for it at the top.
					const int top = (app.menuBarVisible && !core.started()) ? (int)(ImGui::GetFrameHeight() * draw->FramebufferScale.y) : 0;
					presenter.draw(cmd, swapchain, (int)width, (int)height, top, app.present, fcolor(theme::BG));
					ImGui_ImplSDLGPU3_PrepareDrawData(draw, cmd);
					SDL_GPUColorTargetInfo target = {};
					target.texture = swapchain;
					target.load_op = SDL_GPU_LOADOP_LOAD;   // over the frame, not instead of it
					target.store_op = SDL_GPU_STOREOP_STORE;
					SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
					ImGui_ImplSDLGPU3_RenderDrawData(draw, cmd, pass);
					SDL_EndGPURenderPass(pass);
				}
				SDL_SubmitGPUCommandBuffer(cmd);
			}

			core.stop();
			SDL_WaitForGPUIdle(device);
			if(gamepad) SDL_CloseGamepad(gamepad);
			app.core = nullptr;
		}

		ImGui_ImplSDL3_Shutdown();
		ImGui_ImplSDLGPU3_Shutdown();
		ImGui::DestroyContext();
		if(sound) SDL_DestroyAudioStream(sound);
		SDL_ReleaseWindowFromGPUDevice(device, window);
		SDL_DestroyGPUDevice(device);
		SDL_DestroyWindow(window);
		SDL_Quit();
		return 0;
	}
}
}

int main(int argc, char** argv)
{
	using namespace saturn::app;
	App app;
	std::vector<std::string> discs, hashes;
	std::string endState;
	long long frames = 0;
	for(int i = 1; i < argc; i++)
	{
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
		if(arg == "--bios" && hasValue) app.biosPath = argv[++i];
		else if(arg == "--disc" && hasValue) discs.push_back(argv[++i]);
		else if(arg == "--frames" && hasValue) frames = std::atoll(argv[++i]);
		else if(arg == "--frame-hashes" && hasValue) hashes.push_back(argv[++i]);
		else if(arg == "--end-state" && hasValue) endState = argv[++i];
		else if(arg == "--dev")
		{
#if SATURN_DEV_LAYER
			app.devVisible = true;
#else
			std::fprintf(stderr, "saturn: built without the development layer\n");
			return 2;
#endif
		}
		else { usage(argv[0]); return 2; }
	}
	if(!hashes.empty() || frames > 0 || !endState.empty())
	{
		if(hashes.empty() || hashes.size() != discs.size() || frames <= 0 || app.biosPath.empty()) { usage(argv[0]); return 2; }
		return runHashes(app.biosPath, discs, frames, hashes, endState);
	}
	if(discs.size() > 1) { usage(argv[0]); return 2; }
	if(!discs.empty()) app.discPath = discs[0];
	return runWindow(app);
}
