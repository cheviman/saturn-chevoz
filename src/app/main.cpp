/**
 *    Name:         main.cpp
 *    Description:  saturn, the native emulator with a window (#261): SDL3 for the window, audio, gamepads and file
 *                  dialogs, SDL_GPU to present, Dear ImGui for the menus; the machine runs on its own thread.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/app.h"
#include "app/bios_check.h"
#include "app/core_thread.h"
#include "app/icons.h"
#include "app/pad_input.h"
#include "app/player_settings.h"
#include "app/present.h"
#include "app/texture_cache.h"
#include "machine/machine.h"
#include "app/ui_theme.h"
#include "app/ui_settings.h"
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
#include <iostream>
#include <iterator>
#include <mutex>
#include <string>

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
// Settings, Video, "Window size": multiples of the console's usual picture, 320x240 points.
#define WINDOW_BASE_WIDTH  320
#define WINDOW_BASE_HEIGHT 240
// A GUID's text: 32 hex digits and the terminator (SDL_GUIDToString).
// How far a stick or trigger must move to be taken as a binding: half its throw.
#define PAD_AXIS_THRESHOLD 16384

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
			"       %s --bios <file> --disc <file> --frames <n> --frame-hashes <file> [--save-state <frame>:<file>] [--load-state <file>]\n"
			"  --dev: the development layer's panels from the start\n"
			"  --frames, --frame-hashes: no window; run n frames as fast as the machine goes and write each frame as\n"
			"    \"<frame> <FNV-1a 32 of the RGBA, 8 hex digits> <width>x<height>\", saturn_headless --frame-hashes's line\n"
			"  --save-state, --load-state: a state saved once <frame> frames ran, or the run started from one (#264);\n"
			"    with --load-state, --frames is the frame the run stops at\n"
			"  --data <folder>: the hash run uses that folder's settings.ini and backup memories, as the window its own\n",
			program, program);
	}

	// The hash check of #261: the same machine and the same composition as the window, without a window, so its
	// lines compare with saturn_headless --frame-hashes's.
	// The game's own settings apply from the moment its disc is known: the region and the backup memory are set
	// between the disc's mount and the first frame (CoreThread::start calls this back).
	static void configureCore(App& app, CoreThread& core)
	{
		core.onDiscMounted([&app, &core](const std::string& product) {
			app.settings.setGame(product);
			core.setRegion(app.settings.get(KEY_REGION, "bios"));
			const std::string folder = app.settings.folder();
			core.setBackupFolder(folder.empty() ? std::string() : folder + "/" + BACKUP_FOLDER,
				app.settings.get(KEY_BACKUP_MODE, "per-game") == "shared");
			// Expansion: a cartridge by its CART_OPTIONS name, or the one the disc's serial asks for.
			const std::string cartName = app.settings.get(KEY_CART, CART_BY_DISC);
			int cart = machine::CART_BY_SERIAL;
			for(const machine::CartOption& option : machine::CART_OPTIONS)
				if(cartName == option.name) cart = option.type;
			core.setCart(cart);
		});
	}

	static int runHashes(App& app, long long frames, const std::string& out, long long saveFrame, const std::string& savePath,
		const std::string& loadPath)
	{
		const std::string bios = app.biosPath, disc = app.discPath;
		if(!SDL_Init(0)) { std::fprintf(stderr, "saturn: SDL_Init: %s\n", SDL_GetError()); return 1; }
		CoreThread core(nullptr);
		// --data (#264): that folder's settings.ini and backup memories, as the window uses its own.
		if(!app.settings.folder().empty()) configureCore(app, core);
		if(saveFrame > 0) core.saveAtFrame(saveFrame, savePath);
		if(!loadPath.empty()) core.loadBeforeStart(loadPath);
		std::string error;
		if(!core.start(bios, disc, frames, true, error)) { std::fprintf(stderr, "saturn: %s\n", error.c_str()); SDL_Quit(); return 1; }
		while(!core.finished()) SDL_Delay(HASH_POLL_MS);
		core.stop();
		std::ofstream file(out, std::ios::binary);
		if(!file.is_open()) { std::fprintf(stderr, "saturn: --frame-hashes: can't write %s\n", out.c_str()); SDL_Quit(); return 1; }
		char line[64];
		for(const FrameHash& h : core.frameHashes())
		{
			std::snprintf(line, sizeof line, "%lld %08x %dx%d\n", (long long)h.number, (unsigned)h.hash, h.width, h.height);
			file << line;
		}
		SDL_Quit();
		if(!core.failure().empty()) { std::fprintf(stderr, "saturn: %s\n", core.failure().c_str()); return 1; }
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

	static void startIfReady(App& app)
	{
		if(app.core->started() || app.core->ran() || app.biosPath.empty() || app.discPath.empty()) return;
		configureCore(app, *app.core);
		std::string error;
		if(!app.core->start(app.biosPath, app.discPath, 0, false, error))
		{
			app.notice = error;
			app.settings.setGame("");
		}
		applySettings(app);
		app.slotsStale = true;
	}

	// The BIOS the player chose (#264, #57): refused unless it is a Saturn BIOS; one chosen in the menu is remembered
	// in the settings, one given with --bios is this run's.
	static void chooseBios(App& app, const std::string& path, bool remember)
	{
		std::ifstream file(path, std::ios::binary);
		std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		const BiosCheck check = checkBios(bytes.data(), bytes.size());
		if(!file.is_open() || check.verdict == BiosVerdict::NOT_A_BIOS)
		{
			app.notice = "Not a Saturn BIOS: " + path + (file.is_open() ? " (" + check.name + ")" : " (can't read it)");
			return;
		}
		app.biosPath = path;
		app.biosName = check.verdict == BiosVerdict::KNOWN ? check.name + " (a dump the emulator was measured with)"
			: check.name + " (a Saturn BIOS, not one the emulator was measured with)";
		if(!remember) return;
		app.settings.set(KEY_BIOS, path, false);
		app.requests.saveSettings = true;
	}

	// The playback device by its name (the system's default when it is empty or gone), bound to the stream the core
	// writes to. The stream stays: only its device changes.
	static SDL_AudioDeviceID openPlayback(const std::string& name, const SDL_AudioSpec& spec)
	{
		SDL_AudioDeviceID chosen = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
		int count = 0;
		SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
		for(int i = 0; ids && i < count && !name.empty(); i++)
		{
			const char* n = SDL_GetAudioDeviceName(ids[i]);
			if(n && name == n) { chosen = ids[i]; break; }
		}
		SDL_free(ids);
		return SDL_OpenAudioDevice(chosen, &spec);
	}

	// SDL's own messages go to the log file as well (#264): a GPU or audio failure is in the bug report.
	static void SDLCALL logSdl(void* userdata, int category, SDL_LogPriority priority, const char* message)
	{
		(void)category;
		(void)priority;
		static_cast<LogFile*>(userdata)->write(std::string("SDL: ") + message);
	}

	// A gamepad's GUID as SDL_GUIDToString writes it: the key of its mapping in settings.ini.
	static std::string urlOfFolder(const std::string& folder)
	{
		std::string url = "file:///" + folder;
		for(char& c : url) if(c == '\\') c = '/';
		return url;
	}

	static int runWindow(App& app)
	{
		if(!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) { std::fprintf(stderr, "saturn: SDL_Init: %s\n", SDL_GetError()); return 1; }
		// The data folder (#264): the settings, the log, the save states and the backup memories.
		std::string dataFolder;
		if(char* pref = SDL_GetPrefPath(PREF_ORG, PREF_APP))
		{
			dataFolder = pref;
			SDL_free(pref);
			while(!dataFolder.empty() && (dataFolder.back() == '/' || dataFolder.back() == '\\')) dataFolder.pop_back();
		}
		std::string logError;
		if(app.log.open(dataFolder, logError)) SDL_SetLogOutputFunction(logSdl, &app.log);
		else app.notice = "No log file: " + logError;
		std::clog << "saturn: data folder " << (dataFolder.empty() ? std::string("(none)") : dataFolder) << std::endl;
		if(!app.settings.load(dataFolder)) app.notice = "Can't read the settings file " + app.settings.path();
		applySettings(app);
		if(!app.biosPath.empty())
		{
			const std::string chosen = app.biosPath;
			app.biosPath.clear();
			chooseBios(app, chosen, false);
		}
		float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
		if(scale <= 0.0f) scale = 1.0f;
		SDL_Window* window = SDL_CreateWindow("saturn", (int)(WINDOW_WIDTH * scale), (int)(WINDOW_HEIGHT * scale),
			SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
		if(!window) { std::fprintf(stderr, "saturn: SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
		SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
		// SPIR-V for Vulkan, DXIL for Direct3D 12, MSL and metallib for Metal: the formats ImGui's backend carries.
		// The backend the player chose (Settings, Video), or SDL's choice when it has none or it can't be made.
		const SDL_GPUShaderFormat formats = SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL
			| SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_METALLIB;
		SDL_GPUDevice* device = app.present.gpuBackend.empty() ? nullptr : SDL_CreateGPUDevice(formats, false, app.present.gpuBackend.c_str());
		if(!device && !app.present.gpuBackend.empty()) std::clog << "saturn: no " << app.present.gpuBackend << " device, SDL chooses" << std::endl;
		if(!device) device = SDL_CreateGPUDevice(formats, false, nullptr);
		if(device) std::clog << "saturn: GPU " << SDL_GetGPUDeviceDriver(device) << std::endl;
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
		// The stream the core writes to, bound to the device the player chose (#264: a device change rebinds it).
		SDL_AudioStream* sound = SDL_CreateAudioStream(&spec, &spec);
		AudioSettings audioNow = app.audio;
		SDL_AudioDeviceID playback = sound ? openPlayback(app.audio.device, spec) : 0;
		if(playback && SDL_BindAudioStream(playback, sound)) SDL_SetAudioStreamGain(sound, app.audio.volume / (float)VOLUME_MAX);
		else
		{
			if(sound) SDL_DestroyAudioStream(sound);
			sound = nullptr;
			app.notice = "No audio device: running without sound.";
		}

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
			core.setAudioLead(app.audio.latencyFrames);
			Presenter presenter(device);
			TextureCache thumbs(device);
			app.thumbs = &thumbs;
			Frame frame;
			Pending pendingDisc, pendingBios;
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
					// The first two gamepads are ports 1 and 2 (#264), each read through its own device's map.
					if(event.type == SDL_EVENT_GAMEPAD_ADDED)
						for(int port = 0; port < 2; port++)
							if(!app.pads[port])
							{
								app.pads[port] = SDL_OpenGamepad(event.gdevice.which);
								app.padMaps[port] = loadPadMap(app.settings, padGuid(app.pads[port]));
								std::clog << "saturn: port " << port + 1 << ": " << (SDL_GetGamepadName(app.pads[port]) ? SDL_GetGamepadName(app.pads[port]) : "gamepad")
									<< " (" << padGuid(app.pads[port]) << ")" << std::endl;
								break;
							}
					if(event.type == SDL_EVENT_GAMEPAD_REMOVED)
						for(int port = 0; port < 2; port++)
							if(app.pads[port] && SDL_GetGamepadID(app.pads[port]) == event.gdevice.which)
							{
								SDL_CloseGamepad(app.pads[port]);
								app.pads[port] = nullptr;
								app.padMaps[port] = defaultPadMap();
								if(app.controllersPort == port) app.padCapture = -1;
							}
					// The Controllers section waits for a press (#264): the next button, or an axis pushed past its threshold,
					// of the port's pad is the Saturn button's new binding; Back cancels.
					SDL_Gamepad* capturing = app.padCapture >= 0 ? app.pads[app.controllersPort] : nullptr;
					if(capturing && (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION)
						&& event.gdevice.which == SDL_GetGamepadID(capturing))
					{
						PadBinding bound;
						if(event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.button != SDL_GAMEPAD_BUTTON_GUIDE)
							bound.button = event.gbutton.button;
						else if(event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (event.gaxis.value > PAD_AXIS_THRESHOLD || event.gaxis.value < -PAD_AXIS_THRESHOLD))
						{
							bound.axis = event.gaxis.axis;
							bound.sign = event.gaxis.value > 0 ? 1 : -1;
						}
						if(bound.button == SDL_GAMEPAD_BUTTON_BACK) app.padCapture = -1;
						else if(bound.button >= 0 || bound.axis >= 0)
						{
							savePadBinding(app.settings, padGuid(capturing), app.padCapture, bound);
							app.padMaps[app.controllersPort] = loadPadMap(app.settings, padGuid(capturing));
							app.requests.saveSettings = true;
							app.padCapture = -1;
						}
						continue;   // the press was the binding's, not the interface's
					}
					// Home on the pad opens and closes the guide whatever has the focus, as a console's guide button.
					// With the Settings page open, Home and Esc close the page first (back to the guide, if it was under it).
					if(event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE)
					{
						if(app.settingsPageOpen) closeSettingsPage(app);
						else toggleGuide(app);
					}
					if(event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)
					{
						const SDL_Keycode key = event.key.key;
						const bool alt = (event.key.mod & SDL_KMOD_ALT) != 0, ctrl = (event.key.mod & SDL_KMOD_CTRL) != 0;
						if(key == SDLK_ESCAPE && app.settingsPageOpen) closeSettingsPage(app);
						else if(key == SDLK_ESCAPE) toggleGuide(app);
						else if(key == SDLK_RETURN && alt) app.requests.toggleFullscreen = true;
						else if(!io.WantCaptureKeyboard && !app.guideOpen && !app.settingsPageOpen)
						{
							if(key == SDLK_SPACE && core.started()) core.setPaused(!core.paused());
							else if(key == SDLK_F10 && core.started() && core.paused()) core.stepFrame();
							else if(key == SDLK_O && ctrl) app.requests.openDisc = true;
							// Quick save and quick load (#264), as other emulators put them on F2 and F4.
							else if(key == SDLK_F2 && core.started() && !core.stateBusy())
								core.saveState(stateSlotPath(app.settings.folder(), core.discProduct(), STATE_SLOT_QUICK), STATE_SLOT_QUICK);
							else if(key == SDLK_F4 && core.started() && !core.stateBusy())
								core.loadState(stateSlotPath(app.settings.folder(), core.discProduct(), STATE_SLOT_QUICK));
#if SATURN_DEV_LAYER
							else if(key == SDLK_F12) app.devVisible = !app.devVisible;
#endif
						}
					}
				}
				if(done || app.requests.quit) break;
				if(SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) { SDL_Delay(MINIMISED_WAIT_MS); continue; }

				// The pad goes to the game only while nothing of the interface takes it.
				// Port 1 reads the keyboard when it has no pad; port 2 only a pad.
				for(int port = 0; port < 2; port++)
				{
					const bool toGame = !app.guideOpen && !app.settingsPageOpen && !io.WantCaptureKeyboard && (port == 0 || app.pads[port]);
					core.setPad(port, toGame ? readPad(app.pads[port], app.padMaps[port]) : PadBytes{});
				}
				// While a binding waits for its press the pad mustn't also move the interface.
				if(app.padCapture >= 0) io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
				else io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;

				std::string path;
				if(takePending(pendingBios, path)) chooseBios(app, path, true);
				bool stateOk = false;
				std::string stateMessage;
				if(core.takeStateResult(stateOk, stateMessage))
				{
					app.stateNotice = (stateOk ? "" : "Failed: ") + stateMessage;
					app.slotsStale = true;
					std::clog << "saturn: state " << stateMessage << std::endl;
				}
				if(takePending(pendingDisc, path))
				{
					if(core.started() || core.ran()) app.notice = "Restart saturn to change the disc: the machine powers on once per run for now (#332).";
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
					app.settings.setGame("");
					applySettings(app);
					app.slotsStale = true;
				}
				if(app.requests.openLogFolder)
				{
					if(app.log.isOpen()) SDL_OpenURL(urlOfFolder(app.log.folder()).c_str());
					app.requests.openLogFolder = false;
				}
				if(app.requests.applyWindowSize)
				{
					// The window's inside: the console's 320x240 times the setting, with the menu bar above it.
					if(app.present.windowScale > 0 && !app.present.fullscreen)
						SDL_SetWindowSize(window, (int)(WINDOW_BASE_WIDTH * app.present.windowScale * scale),
							(int)((WINDOW_BASE_HEIGHT * app.present.windowScale + ImGui::GetFrameHeight() / scale) * scale));
					app.requests.applyWindowSize = false;
				}
				if(app.requests.reopenAudio)
				{
					if(sound && app.audio.device != audioNow.device)
					{
						SDL_CloseAudioDevice(playback);
						playback = openPlayback(app.audio.device, spec);
						if(!playback || !SDL_BindAudioStream(playback, sound)) app.notice = "Can't open the audio device " + app.audio.device;
					}
					if(sound) SDL_SetAudioStreamGain(sound, app.audio.volume / (float)VOLUME_MAX);
					core.setAudioLead(app.audio.latencyFrames);
					audioNow = app.audio;
					app.requests.reopenAudio = false;
				}
				if(app.requests.saveSettings)
				{
					if(!app.settings.save() && !app.settings.path().empty()) app.notice = "Can't write the settings file " + app.settings.path();
					app.requests.saveSettings = false;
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
				thumbs.flush(cmd);   // the States tab's thumbnails, before any render pass as the frame's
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
			thumbs.clear();
			app.thumbs = nullptr;
			for(SDL_Gamepad*& pad : app.pads) if(pad) { SDL_CloseGamepad(pad); pad = nullptr; }
			app.core = nullptr;
		}
		if(!app.settings.path().empty()) app.settings.save();
		if(playback) SDL_CloseAudioDevice(playback);

		ImGui_ImplSDL3_Shutdown();
		ImGui_ImplSDLGPU3_Shutdown();
		ImGui::DestroyContext();
		if(sound) SDL_DestroyAudioStream(sound);
		SDL_ReleaseWindowFromGPUDevice(device, window);
		SDL_DestroyGPUDevice(device);
		SDL_DestroyWindow(window);
		SDL_SetLogOutputFunction(SDL_GetDefaultLogOutputFunction(), nullptr);
		app.log.close();
		SDL_Quit();
		return 0;
	}
}
}

int main(int argc, char** argv)
{
	using namespace saturn::app;
	App app;
	std::string hashes, saveState, loadState, dataFolder;
	long long frames = 0;
	for(int i = 1; i < argc; i++)
	{
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
		if(arg == "--bios" && hasValue) app.biosPath = argv[++i];
		else if(arg == "--disc" && hasValue) app.discPath = argv[++i];
		else if(arg == "--frames" && hasValue) frames = std::atoll(argv[++i]);
		else if(arg == "--frame-hashes" && hasValue) hashes = argv[++i];
		else if(arg == "--save-state" && hasValue) saveState = argv[++i];
		else if(arg == "--load-state" && hasValue) loadState = argv[++i];
		else if(arg == "--data" && hasValue) dataFolder = argv[++i];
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
	if(!hashes.empty() || frames > 0)
	{
		if(hashes.empty() || frames <= 0 || app.biosPath.empty() || app.discPath.empty()) { usage(argv[0]); return 2; }
		long long saveFrame = 0;
		std::string savePath;
		if(!saveState.empty())
		{
			const size_t colon = saveState.find(':', 1);   // past a drive letter's colon is the path's own
			saveFrame = colon == std::string::npos ? 0 : std::atoll(saveState.substr(0, colon).c_str());
			savePath = colon == std::string::npos ? std::string() : saveState.substr(colon + 1);
			if(saveFrame <= 0 || savePath.empty()) { usage(argv[0]); return 2; }
		}
		if(!dataFolder.empty() && !app.settings.load(dataFolder)) { std::fprintf(stderr, "saturn: --data: can't read %s\n", app.settings.path().c_str()); return 2; }
		return runHashes(app, frames, hashes, saveFrame, savePath, loadState);
	}
	return runWindow(app);
}
