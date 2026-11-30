/**
 *    Name:         main.cpp
 *    Description:  saturn, the native emulator with a window (#261): SDL3 for the window, audio, gamepads and file
 *                  dialogs, SDL_GPU to present, Dear ImGui for the menus; the machine runs on its own thread. The
 *                  gallery (#263) is the first screen once a library folder is chosen.
 *    Version:      0.3.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/app.h"
#include "app/core_thread.h"
#include "app/covers.h"
#include "app/icons.h"
#include "app/library.h"
#include "app/pad_input.h"
#include "app/pictures.h"
#include "app/present.h"
#include "app/ui_gallery.h"
#include "app/ui_theme.h"
#include "app/ui_user.h"
#include "machine/png.h"
#if SATURN_DEV_LAYER
#include "app/ui_dev.h"
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_internal.h>   // the pad script's log: the window under the mouse
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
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
// The folder of saturn's own files (the library's settings, cache and state, the games' frames and covers) in the
// user's data folder, as SDL_GetPrefPath names it: %APPDATA%\saturn-fullset\saturn on Windows,
// ~/.local/share/saturn-fullset/saturn on Linux, ~/Library/Application Support/saturn-fullset/saturn on macOS.
#define PREF_ORG           "saturn-fullset"
#define PREF_APP           "saturn"
// The pad's second byte with no button down: R X Y Z L at 1 in bits 7-3 (ST-169-R1 table 3.10, core_thread.h).
#define PAD_SECOND_BUTTONS 0xF8
#define MS_PER_SECOND      1000.0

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
			"Usage: %s [--bios <file>] [--disc <file>] [--library <folder>]... [--data <folder>] [--dev]\n"
			"       %s --bios <file> --frames <n> --disc <file> --frame-hashes <file> [--disc <file> --frame-hashes <file>...]\n"
			"          [--end-state <file>]\n"
			"  --library: the gallery's folders, for this run and the next (#263); --data: where saturn keeps its\n"
			"    settings, the library's cache and the games' frames and covers (default: the user's data folder)\n"
			"  --dev: the development layer's panels from the start\n"
			"  --frames, --frame-hashes: no window; run n frames as fast as the machine goes and write each frame as\n"
			"    \"<frame> <FNV-1a 32 of the RGBA, 8 hex digits> <width>x<height>\", saturn_headless --frame-hashes's line.\n"
			"    Several discs power the machine on one after another in this process, each into the --frame-hashes after it.\n"
			"    Without --disc the window opens, and the game started from the gallery is the one hashed.\n"
			"  --end-state: a line a disc, in order: the machine's fields of saturn_headless --trace's line for its last frame\n"
#if SATURN_DEV_LAYER
			"  --pad-script <file>: a virtual pad plays the file's lines (main.cpp, PadScript); <file>.log says what\n"
			"    the gallery showed\n"
#endif
			, program, program);
	}

	// The frame hashes of a capped run, one line a frame, as saturn_headless --frame-hashes writes them.
	static bool writeHashes(const CoreThread& core, const std::string& out)
	{
		std::ofstream file(out, std::ios::binary);
		if(!file.is_open()) { std::fprintf(stderr, "saturn: --frame-hashes: can't write %s\n", out.c_str()); return false; }
		char line[64];
		for(const FrameHash& h : core.frameHashes())
		{
			std::snprintf(line, sizeof line, "%lld %08x %dx%d\n", (long long)h.number, (unsigned)h.hash, h.width, h.height);
			file << line;
		}
		return true;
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
			if(!writeHashes(core, outs[i])) { SDL_Quit(); return 1; }
			if(endStates.is_open()) endStates << core.endState() << '\n';
			if(!core.failure().empty()) { std::fprintf(stderr, "saturn: %s: %s\n", discs[i].c_str(), core.failure().c_str()); SDL_Quit(); return 1; }
		}
		SDL_Quit();
		return 0;
	}

	// What main() read from the command line beyond the App's fields.
	struct Options
	{
		std::vector<std::string> libraries;
		std::string data;
		std::string hashes;
		long long frames = 0;
		std::string padScript;
	};

	// The game being played from the gallery: its key, for the time played and its last frame (#263).
	struct Playing
	{
		std::string key;
		std::string framePicture;
		double seconds = 0.0;
		bool active = false;
	};

	static int64_t nowSeconds()
	{
		return (int64_t)std::time(nullptr);
	}

	static std::string lowerText(std::string s)
	{
		for(char& c : s) c = (char)std::tolower((unsigned char)c);
		return s;
	}

#if SATURN_DEV_LAYER
	// A virtual pad for #263's measurements: SDL's virtual joystick, typed as a gamepad so SDL maps it, plays a
	// script's lines. The gallery is then driven as a pad drives it (ImGui reads it through SDL), with no mouse
	// and no keyboard. One line each, # starts a comment:
	//   wait <frames>         wait-scan            press <a|b|x|y|start|back|up|down|left|right|lb|rb>
	//   expect focus <text>   expect shown <n>     expect search <text>    expect favourite <text>
	//   expect opened <n>     expect cached <n>    log <text>              quit
	//   downloads <on|off>    find-covers          (the network checks' control: the settings' checkbox and button)
	//   mouse <x> <y>         click                dclick                  (design points, times the display scale)
	//   expect selected <text>   expect running|settings|keyboard <0|1>   expect tab <n>
	// "focus" matches the focused card's title, any case; "favourite" a disc's title marked favourite; "opened" and
	// "cached" the library's discFilesOpened() and discsFromCache(). <file>.log gets each line with what the gallery
	// showed; a failed expect writes FAIL and makes saturn's exit code 3.
	class PadScript
	{
	public:
		bool open(const std::string& path)
		{
			std::ifstream in(path);
			if(!in.is_open()) return false;
			std::string line;
			while(std::getline(in, line))
			{
				if(!line.empty() && line.back() == '\r') line.pop_back();
				const size_t start = line.find_first_not_of(" \t");
				if(start == std::string::npos || line[start] == '#') continue;
				lines.push_back(line.substr(start));
			}
			log.open(path + ".log", std::ios::binary);
			// SDL drops a pad's events while the window isn't focused (its default): a scripted run on a machine in use
			// lost a press that way (measured), so the script's pad works in the background. Only here: a real pad
			// stays tied to the focused window.
			SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
			SDL_VirtualJoystickDesc desc;
			SDL_INIT_INTERFACE(&desc);
			desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
			desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
			desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
			desc.name = "saturn pad script";
			const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
			if(id) joystick = SDL_OpenJoystick(id);
			if(!joystick) { say(std::string("FAIL no virtual pad: ") + SDL_GetError()); return false; }
			return true;
		}

		~PadScript()
		{
			if(!joystick) return;
			const SDL_JoystickID id = SDL_GetJoystickID(joystick);
			SDL_CloseJoystick(joystick);
			SDL_DetachVirtualJoystick(id);
		}

		// One step a frame of the interface, before ImGui's frame reads the pad.
		void step(App& app, Library& library, Covers* covers, const GalleryState& gallery, CoreThread& core, uint64_t frame)
		{
			window = app.window;
			if(release > 0 && --release == 0)
			{
				if(clicks > 0)
				{
					// A double click is a second press with clicks = 2, PRESS_FRAMES after the first is let go.
					button(false, clickNumber);
					if(clickNumber < clicks) { clickNumber++; button(true, clickNumber); release = PRESS_FRAMES; }
					else clicks = 0;
				}
				else SDL_SetJoystickVirtualButton(joystick, held, false);
			}
			if(release > 0) return;
			if(wait > 0) { wait--; return; }
			if(waitScan) { if(library.scanning()) return; waitScan = false; }
			if(at >= lines.size()) return;
			const std::string line = lines[at++];
			std::istringstream words(line);
			std::string verb, what;
			words >> verb;
			std::getline(words, what);
			if(!what.empty() && what[0] == ' ') what.erase(0, 1);
			const std::string head = "frame " + std::to_string(frame) + ": ";
			const std::string state = " | focus=\"" + gallery.focusedTitle + "\" shown=" + std::to_string(gallery.shown) +
				" tab=" + std::to_string(gallery.tab) + " search=\"" + gallery.search + "\" keyboard=" +
				(gallery.keyboardOpen ? "1" : "0") + " settings=" + (gallery.settingsOpen ? "1" : "0") + " selected=\"" + gallery.selectedKey + "\"" + " running=" +
				(core.started() ? "1" : "0") + " disc=\"" + app.discPath + "\" mouse=" +
				std::to_string((int)ImGui::GetIO().MousePos.x) + "," + std::to_string((int)ImGui::GetIO().MousePos.y) + " over=\"" +
				(ImGui::GetCurrentContext()->HoveredWindow ? ImGui::GetCurrentContext()->HoveredWindow->Name : "") + "\" active=" +
				std::to_string(ImGui::GetCurrentContext()->ActiveId) + " hovered=" + std::to_string(ImGui::GetCurrentContext()->HoveredId) +
				" navwin=\"" + (ImGui::GetCurrentContext()->NavWindow ? ImGui::GetCurrentContext()->NavWindow->Name : "") + "\" navhl=" +
				std::to_string((int)ImGui::GetCurrentContext()->NavHighlightItemUnderNav) + " navvis=" + std::to_string((int)ImGui::GetCurrentContext()->NavCursorVisible) +
				" down=" + std::to_string((int)ImGui::GetIO().MouseDown[0]) + " display=" +
				std::to_string((int)ImGui::GetIO().DisplaySize.x) + "x" + std::to_string((int)ImGui::GetIO().DisplaySize.y) + " font=" + std::to_string(ImGui::GetFontSize());
			if(verb == "wait") wait = std::max(0, std::atoi(what.c_str()));
			else if(verb == "wait-scan") waitScan = true;
			else if(verb == "press")
			{
				const int button = buttonOf(what);
				if(button < 0) { say(head + line + " FAIL unknown button"); failed = true; return; }
				held = button;
				SDL_SetJoystickVirtualButton(joystick, held, true);
				release = PRESS_FRAMES;
				wait = PRESS_GAP;
			}
			else if(verb == "expect")
			{
				std::istringstream rest(what);
				std::string kind, value;
				rest >> kind;
				std::getline(rest, value);
				if(!value.empty() && value[0] == ' ') value.erase(0, 1);
				bool ok = false;
				if(kind == "focus") ok = !value.empty() && lowerText(gallery.focusedTitle).find(lowerText(value)) != std::string::npos;
				else if(kind == "shown") ok = gallery.shown == std::atoi(value.c_str());
				else if(kind == "search") ok = gallery.search == value;
				else if(kind == "opened") ok = library.discFilesOpened() == std::atoi(value.c_str());
				else if(kind == "cached") ok = library.discsFromCache() == std::atoi(value.c_str());
				else if(kind == "selected")
				{
					for(const Disc& disc : library.discs())
						if(disc.key() == gallery.selectedKey && !value.empty()) ok = lowerText(disc.title).find(lowerText(value)) != std::string::npos;
				}
				else if(kind == "running") ok = core.started() == (value == "1");
				else if(kind == "settings") ok = gallery.settingsOpen == (value == "1");
				else if(kind == "keyboard") ok = gallery.keyboardOpen == (value == "1");
				else if(kind == "tab") ok = gallery.tab == std::atoi(value.c_str());
				else if(kind == "favourite")
				{
					for(const Disc& d : library.discs())
						if(lowerText(d.title).find(lowerText(value)) != std::string::npos && library.state(d.key()).favourite) ok = true;
				}
				say(head + line + (ok ? " ok" : " FAIL") + state + " opened=" + std::to_string(library.discFilesOpened()) +
					" cached=" + std::to_string(library.discsFromCache()));
				if(!ok) failed = true;
				return;
			}
			else if(verb == "log") { say(head + what + state); return; }
			// The mouse, into ImGui's input queue after the SDL3 backend's frame (inject()): SDL events pushed into
			// the window lost to the backend, which takes the real cursor's place whenever that cursor isn't over the
			// window (measured: ImGui's mouse stayed at the real cursor, -716,146). At the design's points times the
			// interface's scale, the display's content scale the fonts are loaded at.
			else if(verb == "mouse")
			{
				std::istringstream xy(what);
				float x = 0.0f, y = 0.0f;
				xy >> x >> y;
				const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
				mouseX = x * (scale > 0.0f ? scale : 1.0f);
				mouseY = y * (scale > 0.0f ? scale : 1.0f);
				mouseOwned = true;
				wait = PRESS_GAP;
			}
			else if(verb == "click" || verb == "dclick")
			{
				clicks = verb == "click" ? 1 : 2;
				clickNumber = 1;
				button(true, 1);
				release = PRESS_FRAMES;
				wait = PRESS_GAP;
			}
			// The control of the network checks: what the settings' checkbox and "Find covers" button do.
			else if(verb == "downloads") { library.downloads = what == "on"; }
			else if(verb == "find-covers") { if(covers) covers->find(library.discs()); }
			else if(verb == "quit") app.requests.quit = true;
			else { say(head + line + " FAIL unknown line"); failed = true; return; }
			say(head + line + state);
		}

		bool ok() const { return !failed; }

		// After the SDL3 backend's NewFrame, before ImGui's: the script's mouse wins over the real cursor.
		void inject(ImGuiIO& io)
		{
			// Until a "mouse" line places it, the pointer is kept off the window: the real cursor moving over the
			// window took the focus in a run on a machine in use (measured), so the script owns the mouse throughout.
			if(!mouseOwned) { io.AddMousePosEvent(-FLT_MAX, -FLT_MAX); return; }
			io.AddMousePosEvent(mouseX, mouseY);
			if(buttonPending) io.AddMouseButtonEvent(ImGuiMouseButton_Left, buttonDown);
			buttonPending = false;
		}

		void say(const std::string& text)
		{
			if(log.is_open()) { log << text << "\n"; log.flush(); }
		}

	private:
		// A press is down for PRESS_FRAMES frames of the interface, then PRESS_GAP frames up before the next line:
		// ImGui takes a press on the frame its key goes down, and repeats it only after its repeat delay.
		static constexpr int PRESS_FRAMES = 2;
		static constexpr int PRESS_GAP = 6;

		static int buttonOf(const std::string& name)
		{
			static const struct { const char* name; SDL_GamepadButton button; } BUTTONS[] = {
				{ "a", SDL_GAMEPAD_BUTTON_SOUTH }, { "b", SDL_GAMEPAD_BUTTON_EAST }, { "x", SDL_GAMEPAD_BUTTON_WEST },
				{ "y", SDL_GAMEPAD_BUTTON_NORTH }, { "start", SDL_GAMEPAD_BUTTON_START }, { "back", SDL_GAMEPAD_BUTTON_BACK },
				{ "up", SDL_GAMEPAD_BUTTON_DPAD_UP }, { "down", SDL_GAMEPAD_BUTTON_DPAD_DOWN },
				{ "left", SDL_GAMEPAD_BUTTON_DPAD_LEFT }, { "right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT },
				{ "lb", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER }, { "rb", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER } };
			for(const auto& b : BUTTONS) if(name == b.name) return b.button;
			return -1;
		}

		std::vector<std::string> lines;
		size_t at = 0;
		// The left button down or up, given to ImGui by the next inject().
		void button(bool down, int count)
		{
			(void)count;   // ImGui tells a double click by the time between the presses
			buttonPending = true;
			buttonDown = down;
		}

		int wait = 0, release = 0, held = 0, clicks = 0, clickNumber = 0;
		float mouseX = 0.0f, mouseY = 0.0f;
		bool mouseOwned = false, buttonPending = false, buttonDown = false;
		SDL_Window* window = nullptr;
		bool waitScan = false, failed = false;
		SDL_Joystick* joystick = nullptr;
		std::ofstream log;
	};
#endif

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

	// The play that ends: its time and its day go to the library, and its last frame becomes the game's picture
	// until the user gives one (#263: "the last screen played").
	static void endPlay(Playing& playing, Library& library, Pictures* pictures, const Frame& frame)
	{
		if(!playing.active) return;
		playing.active = false;
		library.addPlayed(playing.key, (int64_t)playing.seconds, nowSeconds());
		// A frame of one colour (the display off, the BIOS's black before the game draws) is no picture of the game:
		// a play stopped during the boot left a black card (seen 29-11-2026), so the picture before it stays.
		bool oneColour = frame.displayOff || frame.rgba.size() < 4;
		if(!oneColour)
		{
			oneColour = true;
			for(size_t i = 4; i + 3 < frame.rgba.size() && oneColour; i += 4)
				oneColour = std::equal(frame.rgba.begin() + i, frame.rgba.begin() + i + 3, frame.rgba.begin());
		}
		if(!oneColour && frame.number >= 0 && frame.width > 0 && machine::writePng(playing.framePicture, frame.width, frame.height, frame.rgba))
		{
			library.frameWritten(playing.key);
			if(pictures) pictures->forget(playing.framePicture);
		}
	}

	// Powers the machine on with `disc`, from the state a fresh process starts from (machine::build, #332): the one
	// way the window starts a game. The game going, if any, is closed first as Stop closes it, so its time and its
	// last frame go to the library before the new game takes its place. `frames` > 0 caps the run and keeps its
	// frame hashes (a gallery-started run hashed as the command line's).
	static bool powerOnWith(App& app, Library& library, Pictures& pictures, Presenter& presenter, Frame& frame,
		Playing& playing, const std::string& disc, long long frames)
	{
		app.core->stop();
		endPlay(playing, library, &pictures, frame);
		presenter.forget();
		frame = Frame{};
		if(app.guideOpen) toggleGuide(app);   // it was over the game just closed
		app.discPath = disc;
		std::string error;
		if(!app.core->start(app.biosPath, disc, frames, false, error)) { app.notice = error; return false; }
		playing = Playing{};
		for(const Disc& d : library.discs())
			if(d.path == disc) { playing.key = d.key(); playing.framePicture = d.framePicture; playing.active = true; }
		return true;
	}

	static int runWindow(App& app, const Options& options)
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

		int exitCode = 0;
		{
			CoreThread core(sound);
			app.core = &core;
			Presenter presenter(device);
			Frame frame;
			Pending pendingDisc, pendingBios, pendingFolder;
			SDL_Gamepad* gamepad = nullptr;
			bool aspectLocked = false;

			// The library (#263): its folders from the settings, or the command line's for this run and the next.
			std::string dataDir = options.data;
			if(dataDir.empty())
			{
				char* pref = SDL_GetPrefPath(PREF_ORG, PREF_APP);
				if(pref) { dataDir = pref; SDL_free(pref); }
			}
			else
			{
				std::error_code made;
				std::filesystem::create_directories(dataDir, made);
				if(dataDir.back() != '/' && dataDir.back() != '\\') dataDir += '/';
			}
			Library library(dataDir);
			library.loadSettings();
			if(!options.libraries.empty())
			{
				library.folders = options.libraries;
				library.saveSettings();
			}
			if(app.biosPath.empty()) app.biosPath = library.bios;
			if(!library.folders.empty()) library.scan();
			Covers covers(library);
			Pictures pictures(device);
			GalleryState gallery;
			Playing playing;
			// A disc asked for (the command line, the open dialog or the gallery): it waits here until there is a BIOS.
			std::string wanted = app.discPath;
			bool padHeld = false;        // the press that started a game stays off the game until let go
			const long long hashFrames = options.hashes.empty() ? 0 : options.frames;
			uint64_t uiFrame = 0;
			Uint64 lastTicks = SDL_GetTicks();
#if SATURN_DEV_LAYER
			PadScript script;
			const bool scripted = !options.padScript.empty();
			if(scripted && !script.open(options.padScript))
			{
				std::fprintf(stderr, "saturn: --pad-script: can't run %s\n", options.padScript.c_str());
				exitCode = 2;
				app.requests.quit = true;
			}
#endif

			bool done = false;
			const char* endedBy = "a quit asked for (the menu, the script or the hash run's end)";
			while(!done)
			{
				SDL_Event event;
				while(SDL_PollEvent(&event))
				{
					ImGui_ImplSDL3_ProcessEvent(&event);
					// SDL's quit after the window's close request is the window closing; alone, a signal (SIGINT, SIGTERM).
					if(event.type == SDL_EVENT_QUIT) { done = true; if(std::strcmp(endedBy, "the window closed") != 0) endedBy = "SDL's quit event (a signal, or the system)"; }
					if(event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == SDL_GetWindowID(window)) { done = true; endedBy = "the window closed"; }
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
						// In the gallery Esc belongs to its panels (the search, the settings); the guide is for a game.
						if(key == SDLK_ESCAPE && !app.galleryShown) toggleGuide(app);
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
				const Uint64 ticks = SDL_GetTicks();
				const double elapsed = (double)(ticks - lastTicks) / MS_PER_SECOND;
				lastTicks = ticks;
				uiFrame++;

				// The pad goes to the game only while nothing of the interface takes it, and not the press that
				// started the game from the gallery: it is held off until every button is let go.
				const PadBytes pad = readPad(gamepad);
				if(padHeld && pad.first == 0xFF && (pad.second & PAD_SECOND_BUTTONS) == PAD_SECOND_BUTTONS) padHeld = false;
				if(!padHeld && !app.guideOpen && !io.WantCaptureKeyboard) core.setPad(0, pad);
				else core.setPad(0, PadBytes{});

				std::string path;
				if(takePending(pendingBios, path))
				{
					app.biosPath = library.bios = path;
					library.saveSettings();
				}
				if(takePending(pendingDisc, path)) wanted = path;
				if(takePending(pendingFolder, path))
				{
					if(std::find(library.folders.begin(), library.folders.end(), path) == library.folders.end()) library.folders.push_back(path);
					library.saveSettings();
					library.scan();
				}
				if(!wanted.empty() && app.biosPath.empty()) app.discPath = wanted;   // the start screen names it
				else if(!wanted.empty())
				{
					if(powerOnWith(app, library, pictures, presenter, frame, playing, wanted, hashFrames)) padHeld = true;
					wanted.clear();
				}
				if(playing.active && core.started() && !core.paused() && !core.finished()) playing.seconds += elapsed;
				if(!core.failure().empty() && app.notice.empty()) app.notice = core.failure();
				if(hashFrames > 0 && core.started() && core.finished())
				{
					// The gallery-started run, hashed as the command line's: written once it has run its frames.
					core.takeFrame(frame);
					core.stop();
					endPlay(playing, library, &pictures, frame);
					if(!writeHashes(core, options.hashes)) exitCode = 1;
					app.requests.quit = true;
				}

				// While a game runs in a window, the window keeps the picture's 4:3, so the picture touches every edge;
				// the start screen and full screen are free.
				const bool lockAspect = core.started() && !app.present.fullscreen;
				if(lockAspect != aspectLocked)
				{
					SDL_SetWindowAspectRatio(window, lockAspect ? PICTURE_ASPECT : 0.0f, lockAspect ? PICTURE_ASPECT : 0.0f);
					aspectLocked = lockAspect;
				}
				app.galleryShown = !core.started() && !library.folders.empty();
#if SATURN_DEV_LAYER
				if(scripted) script.step(app, library, &covers, gallery, core, uiFrame);
#endif

				ImGui_ImplSDLGPU3_NewFrame();
				ImGui_ImplSDL3_NewFrame();
#if SATURN_DEV_LAYER
				if(scripted) script.inject(io);
#endif
				ImGui::NewFrame();
#if SATURN_DEV_LAYER
				if(app.devVisible) ImGui::DockSpaceOverViewport(0, nullptr, ImGuiDockNodeFlags_PassthruCentralNode);
#endif
				if(app.galleryShown && !app.guideOpen)
				{
					GalleryModel model;
					model.discs = library.discs();
					model.state = [&library](const std::string& key) { return library.state(key); };
					model.picture = [&pictures](const std::string& file, ImVec2& size) { return pictures.get(file, size); };
					model.scanning = library.scanning();
					model.padConnected = gamepad != nullptr;
					model.now = nowSeconds();
					model.library = &library;
					model.coversRunning = covers.running();
					model.coversStatus = covers.status();
					const GalleryActions actions = drawGallery(app, gallery, model, ImGui::GetFontSize() / theme::FONT_SIZE);
					if(!actions.favourite.empty()) library.setFavourite(actions.favourite, !library.state(actions.favourite).favourite);
					if(actions.settingsChanged) library.saveSettings();
					if(actions.rescan) library.scan();
					if(actions.findCovers) covers.find(library.discs());
					if(actions.chooseFolder) app.requests.chooseLibrary = true;
					if(actions.chooseBios) app.requests.openBios = true;
					if(!actions.start.empty())
					{
						wanted = actions.start;
						if(app.biosPath.empty())
						{
							app.requests.openBios = true;
							app.notice = "Choose a BIOS to play: saturn carries none.";
						}
					}
				}
				drawUserLayer(app);
#if SATURN_DEV_LAYER
				drawDevLayer(app);
#endif
				ImGui::Render();

				if(app.requests.openDisc)
				{
					static const SDL_DialogFileFilter discs[] = {{"Saturn discs", "cue;chd;iso;bin;img"}};
					SDL_ShowOpenFileDialog(onFileChosen, &pendingDisc, window, discs, 1, nullptr, false);
					app.requests.openDisc = false;
				}
				if(app.requests.openBios)
				{
					static const SDL_DialogFileFilter bioses[] = {{"BIOS", "bin;rom"}};
					SDL_ShowOpenFileDialog(onFileChosen, &pendingBios, window, bioses, 1, nullptr, false);
					app.requests.openBios = false;
				}
				if(app.requests.chooseLibrary)
				{
					SDL_ShowOpenFolderDialog(onFileChosen, &pendingFolder, window, nullptr, false);
					app.requests.chooseLibrary = false;
				}
				if(app.requests.stop)
				{
					core.stop();
					endPlay(playing, library, &pictures, frame);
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
				pictures.upload(cmd);
				SDL_GPUTexture* swapchain = nullptr;
				Uint32 width = 0, height = 0;
				SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &swapchain, &width, &height);
				if(swapchain && draw->DisplaySize.x > 0.0f && draw->DisplaySize.y > 0.0f)
				{
					// The frame first, under the interface. The GPU only scales the frame the machine composed: the
					// frame hash is taken before it (docs/decisions.md, #261). In a game the bar floats over the
					// picture, so nothing is kept for it at the top.
					const int top = (app.menuBarVisible && !core.started() && !app.galleryShown) ? (int)(ImGui::GetFrameHeight() * draw->FramebufferScale.y) : 0;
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
			endPlay(playing, library, &pictures, frame);
			SDL_WaitForGPUIdle(device);
			if(gamepad) SDL_CloseGamepad(gamepad);
			app.core = nullptr;
#if SATURN_DEV_LAYER
			if(scripted)
			{
				script.say("end: discs=" + std::to_string(library.discs().size()) + " opened=" + std::to_string(library.discFilesOpened()) +
					" cached=" + std::to_string(library.discsFromCache()) + " ended by " + endedBy + "; the game ran " +
					std::to_string(core.frameCount()) + " frames" + (core.failure().empty() ? "" : ", failed: " + core.failure()) +
					(script.ok() ? " ok" : " FAIL"));
				if(!script.ok() && exitCode == 0) exitCode = 3;
			}
#endif
		}

		ImGui_ImplSDL3_Shutdown();
		ImGui_ImplSDLGPU3_Shutdown();
		ImGui::DestroyContext();
		if(sound) SDL_DestroyAudioStream(sound);
		SDL_ReleaseWindowFromGPUDevice(device, window);
		SDL_DestroyGPUDevice(device);
		SDL_DestroyWindow(window);
		SDL_Quit();
		return exitCode;
	}
}
}

int main(int argc, char** argv)
{
	using namespace saturn::app;
	App app;
	Options options;
	std::vector<std::string> discs, hashes;
	std::string endState;
	for(int i = 1; i < argc; i++)
	{
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
		if(arg == "--bios" && hasValue) app.biosPath = argv[++i];
		else if(arg == "--disc" && hasValue) discs.push_back(argv[++i]);
		else if(arg == "--frames" && hasValue) options.frames = std::atoll(argv[++i]);
		else if(arg == "--frame-hashes" && hasValue) hashes.push_back(argv[++i]);
		else if(arg == "--end-state" && hasValue) endState = argv[++i];
		else if(arg == "--library" && hasValue) options.libraries.push_back(argv[++i]);
		else if(arg == "--data" && hasValue) options.data = argv[++i];
#if SATURN_DEV_LAYER
		else if(arg == "--pad-script" && hasValue) options.padScript = argv[++i];
#endif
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
	if(!hashes.empty() || options.frames > 0 || !endState.empty())
	{
		if(hashes.empty() || options.frames <= 0) { usage(argv[0]); return 2; }
		// With discs, no window, a --frame-hashes each. Without one, the game the gallery starts is the one hashed
		// (#263): one --frame-hashes and no --end-state.
		if(!discs.empty())
		{
			if(hashes.size() != discs.size() || app.biosPath.empty()) { usage(argv[0]); return 2; }
			return runHashes(app.biosPath, discs, options.frames, hashes, endState);
		}
		if(hashes.size() > 1 || !endState.empty()) { usage(argv[0]); return 2; }
		options.hashes = hashes[0];
	}
	if(discs.size() > 1) { usage(argv[0]); return 2; }
	if(!discs.empty()) app.discPath = discs[0];
	return runWindow(app, options);
}
