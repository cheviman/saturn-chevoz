/**
 *    Name:         main.cpp
 *    Description:  chevoz, the native emulator with a window (#88): SDL3 for the window, audio, gamepads and file
 *                  dialogs, SDL_GPU to present, Dear ImGui for the menus; the machine runs on its own thread. The
 *                  gallery (#90) is the first screen once a library folder is chosen; before, the set up screen (#137).
 *    Version:      0.5.6
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (#383: the GPU draws the game's picture when Settings > Video says so; the GPU adapter named as the window's, #382), 28-12-2026 (0.5.6: a start that fails and a crash said in a message and the log, WARP when the GPU gives no
 *                  device, #374), 27-12-2026 (0.5.5: the pad in use, #371), 27-12-2026 (0.5.4: reading the library again, #368; the frame rate in the title, #370), 27-12-2026 (0.5.3: the in-game bar's strip above the picture, #366), 27-12-2026 (0.5.2: paths taken as UTF-8, #356), 26-12-2026 (0.5.1: --sci-port, #348), 22-12-2026 (#137: the set up screen), 18-12-2026 (0.4.8: the open stall after the new-window fallback, #293; 0.4.7: Direct3D 12's software
 *                  adapter, WARP, on request or when the GPU fails before the first frame, #293; 0.4.6: a lost GPU
 *                  device ends the window with a message, not a crash, #293),
 *                  17-12-2026 (0.4.5: the window opens without sound when SDL's audio can't start, cheviman/saturn-fullset#866),
 *                  16-12-2026 (0.4.4: a port's 3D pad or Arcade Racer, and port 2 plugged only with a pad, #260),
 *                  15-12-2026 (0.4.3: Metal on MTLGPUFamilyMac1 GPUs, #279), 14-12-2026
 *    Author:       Sebastian Toyos
 */

#include "app/app.h"
#include "app/bios_check.h"
#include "app/core_thread.h"
#include "app/covers.h"
#include "app/gpu_watch.h"
#include "app/icons.h"
#include "app/library.h"
#include "app/mcp_window.h"
#include "machine/host_text.h"
#include "headless/mcp_files.h"
#include "headless/alerts_run.h"
#include "app/pad_input.h"
#include "app/pictures.h"
#include "app/player_settings.h"
#include "app/present.h"
#include "app/region_check.h"
#include "app/start_report.h"
#include "app/texture_cache.h"
#include "app/ui_gallery.h"
#include "app/ui_hints.h"
#include "app/ui_theme.h"
#include "app/ui_settings.h"
#include "app/ui_user.h"
#include "machine/machine.h"
#include "machine/png.h"
#include "vdp2_gpu/gpu_composer.h"
#if CHEVOZ_DEV_LAYER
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
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

// The window at a content scale of 1: the design's frame, 1280x720 (local/ui.pen: Gallery, Settings and the
// guide are all drawn on it). It opened at 960x720 since fea136d, the game's 4:3, and the gallery showed three
// columns of the design's five with its top bar squeezed (Sebas, 30-11-2026: "no se ve como el pencil"; #137).
// While a game runs in a window the window narrows to 4:3 at its height (960x720 is 320x240 three times), so the
// picture fills it edge to edge, and it takes the gallery's size back when the game ends.
#define WINDOW_TITLE       "chevoz"
#define WINDOW_WIDTH       1280
#define WINDOW_HEIGHT      720
// 4:3: every Saturn width shows 4:3 on a TV (present.h).
#define PICTURE_ASPECT     (4.0f / 3.0f)
// The SCSP's output: stereo float at 44,100 Hz (core_thread.cpp's CORE_AUDIO_RATE, drainAudio's samples).
#define AUDIO_RATE         44100
#define AUDIO_CHANNELS     2
// The hash run waits for the core in steps this long: it only polls finished(), nothing is timed by it.
#define HASH_POLL_MS       10
#define MINIMISED_WAIT_MS  10
// The pad's second byte with no button down: R X Y Z L at 1 in bits 7-3 (ST-169-R1 table 3.10, core_thread.h).
#define PAD_SECOND_BUTTONS 0xF8
#define MS_PER_SECOND      1000.0
// Settings, Video, "Window size": multiples of the console's usual picture, 320x240 points.
#define WINDOW_BASE_WIDTH  320
#define WINDOW_BASE_HEIGHT 240
// The Saturn's two control ports.
#define PAD_PORTS          2
// The exit code of a window that could not go on: no GPU device at the start, or the device lost (#293).
#define EXIT_GPU_FAILED    1
// chevoz's SDL patch (third_party/patches/SDL/0001-d3d12-warp-adapter.patch, #293): a boolean create property that makes
// SDL_GPU's Direct3D 12 backend take the software adapter (WARP). SDL itself has no way to choose the adapter.
#define CHEVOZ_PROP_GPU_DEVICE_CREATE_D3D12_WARP_BOOLEAN "chevoz.gpu.device.create.d3d12.warp"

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
			"          [--end-state <file>] [--save-state <frame>:<file>] [--load-state <file>]\n"
			"  --library: the gallery's folders, for this run and the next (#90)\n"
			"  --data: chevoz's data folder: settings.ini, the log, the save states, the backup memories and the library's\n"
			"    cache, frames and covers (default: the user's data folder). Without a window, only its settings and\n"
			"    backup memories, and neither without --data\n"
			"  --dev: the development layer's panels from the start\n"
			"  --sci-port master:<port>[,slave:<port>]: chevoz_headless's (#348): each SH-2's SCI on a TCP port of 127.0.0.1\n"
			"  --alerts, --annotate <url> and their options: chevoz_headless's (#8), for the games the window runs; the alerts\n"
			"    are lines of the log\n"
			"  --mcp: chevoz_headless --mcp's server on stdin and stdout, on the window's machine (#92): load starts a disc as\n"
			"    the player does, paused; the window closes when stdin does\n"
			"  --files <folder>: --mcp's: the folder the client's files are in; without it, the current folder when it holds a\n"
			"    CMakeLists.txt, and else none (#357)\n"
			"  A window that can't start or crashes says why in a message box and in the log; with CHEVOZ_NO_MESSAGE_BOX set,\n"
			"    or with --pad-script or --mcp, in the log and on stderr only (#374)\n"
			"  --rate-log: a line a second with the frame, the rate and the audio queued ahead (#143)\n"
			"  --gpu-adapter <auto|hardware|warp>: for this run, over Settings > Video > Window's GPU adapter (#293): the\n"
			"    Direct3D 12 adapter that shows the finished picture in the window; the game's speed doesn't depend on it.\n"
			"    auto, the GPU, and Windows' software renderer (WARP) when the GPU fails before the first frame; hardware,\n"
			"    the GPU only; warp, the software renderer only\n"
			"  --load-state without --frames: the window's first game starts from the state\n"
			"  --record <file>: the first game's input written as it is played (the pads or the keyboard), frame by frame,\n"
			"    in chevoz_headless --record's format; chevoz_headless --replay plays it back (#261). From a --load-state,\n"
			"    the state is written beside it too, as \"<file>.state\", for the headless's --load-state\n"
			"  --replay <file>: the first game's input is the recording's, the player's once it ends\n"
			"  --frames, --frame-hashes: no window; run n frames as fast as the machine goes and write each frame as\n"
			"    \"<frame> <FNV-1a 32 of the RGBA, 8 hex digits> <width>x<height>\", chevoz_headless --frame-hashes's line.\n"
			"    Several discs power the machine on one after another in this process, each into the --frame-hashes after it.\n"
			"    Without --disc the window opens, and the game started from the gallery is the one hashed.\n"
			"  --end-state: a line a disc, in order: the machine's fields of chevoz_headless --trace's line for its last frame\n"
			"  --save-state, --load-state: one disc's state saved once <frame> frames ran, or the run started from one\n"
			"    (#91); with --load-state, --frames is the frame the run stops at\n"
#if CHEVOZ_DEV_LAYER
			"  --pad-script <file>: a virtual pad plays the file's lines (main.cpp, PadScript); <file>.log says what\n"
			"    the gallery showed\n"
			"  --lose-gpu <n>:<when>: the Direct3D 12 device is removed in the interface's frame n (1: the first), a probe\n"
			"    of what chevoz does on a lost device (#293). <when>: start, before the frame's command buffer; draw,\n"
			"    once it has its swapchain texture, before chevoz asks the device; late, after it asked, before anything\n"
			"    draws (the window the question leaves); create, the GPU gives no device at the start\n"
#endif
			, program, program);
	}

	// SDL_CreateGPUDevice, with Metal's "MTLGPUFamilyMac1" GPUs allowed. SDL's Metal backend wants MTLGPUFamilyMac2 by
	// default, and the oldest macOS the package runs on (Monterey, cheviman/saturn-fullset#19) runs on Mac1 GPUs: the Intel Mac on the bench
	// (Macmini7,1, Intel Iris, "Metal GPUFamily macOS 1") got "Device does not meet the hardware requirements for
	// SDL_GPU Metal" and no window (15-12-2026, #279). SDL_gpu.h allows Mac1 if the program writes no sRGB texture, and
	// chevoz writes none: its textures are R8G8B8A8_UNORM and its swapchain SDL_GPU_SWAPCHAINCOMPOSITION_SDR.
	// With `warp`, Direct3D 12's software adapter (chevoz's SDL patch, #293); `backend` is then direct3d12.
	static SDL_GPUDevice* createGpuDevice(SDL_GPUShaderFormat formats, const char* backend, bool warp)
	{
		const SDL_PropertiesID props = SDL_CreateProperties();
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, false);
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, (formats & SDL_GPU_SHADERFORMAT_SPIRV) != 0);
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, (formats & SDL_GPU_SHADERFORMAT_DXIL) != 0);
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, (formats & SDL_GPU_SHADERFORMAT_MSL) != 0);
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_METALLIB_BOOLEAN, (formats & SDL_GPU_SHADERFORMAT_METALLIB) != 0);
		SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_METAL_ALLOW_MACFAMILY1_BOOLEAN, true);
		if(backend) SDL_SetStringProperty(props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, backend);
		SDL_SetBooleanProperty(props, CHEVOZ_PROP_GPU_DEVICE_CREATE_D3D12_WARP_BOOLEAN, warp);
		SDL_GPUDevice* device = SDL_CreateGPUDeviceWithProperties(props);
		SDL_DestroyProperties(props);
		return device;
	}

	// The device's driver and adapter, as the log and Settings > Video say them (#293).
	static std::string gpuInUse(SDL_GPUDevice* device)
	{
		const char* name = SDL_GetStringProperty(SDL_GetGPUDeviceProperties(device), SDL_PROP_GPU_DEVICE_NAME_STRING, nullptr);
		return std::string(SDL_GetGPUDeviceDriver(device)) + ", " + (name ? name : "an adapter with no name");
	}

	// The frame hashes of a capped run, one line a frame, as chevoz_headless --frame-hashes writes them.
	static bool writeHashes(const CoreThread& core, const std::string& out)
	{
		std::ofstream file(pathFromUtf8(out), std::ios::binary);
		if(!file.is_open()) { std::fprintf(stderr, "chevoz: --frame-hashes: can't write %s\n", out.c_str()); return false; }
		char line[64];
		for(const FrameHash& h : core.frameHashes())
		{
			std::snprintf(line, sizeof line, "%lld %08x %dx%d\n", (long long)h.number, (unsigned)h.hash, h.width, h.height);
			file << line;
		}
		return true;
	}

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

	// What main() read from the command line beyond the App's fields.
	struct Options
	{
		std::vector<std::string> libraries;
		std::string data;
		std::string hashes;
		long long frames = 0;
		std::string padScript;
		std::string loadState;   // the window's first run starts from it (#143)
		std::string record, replayInput;   // --record, --replay: the first game's input written, or fed back (#261)
		bool rateLog = false;    // --rate-log (#143)
		long long loseGpuAt = 0; // --lose-gpu (#293): the interface frame the device is removed in; 0, never
		std::string loseGpuWhen; // --lose-gpu's start, draw or late
		std::string gpuAdapter;  // --gpu-adapter (#293): auto, hardware or warp over the setting; empty, the setting's
		FILE* mcp = nullptr;     // --mcp (#92): where the protocol is written
		std::filesystem::path files;   // --mcp's: the folder the client's files are in (#357)
		saturn::AlertsOptions alerts;   // --alerts, --annotate (#8)
		saturn::debug::SciPort* sciPort = nullptr;   // --sci-port (#348), listening
	};

	// The alerts of the core's runs (#8), null when the command line didn't ask. Their lines go where the programs' do:
	// std::clog, which the window's log takes.
	static std::unique_ptr<saturn::Alerts> watchRuns(CoreThread& core, const Options& options)
	{
		if(!options.alerts.on) return nullptr;
		auto alerts = std::make_unique<saturn::Alerts>(options.alerts, false,
			[](const std::string& line) { std::clog << line << std::endl; });
		core.setEventWatch(&alerts->watch());
		return alerts;
	}

	// The hash check of #88: the same machine and the same composition as the window, without a window, so its
	// lines compare with chevoz_headless --frame-hashes's. The discs power the machine on in turn on one CoreThread,
	// as the window starts one game after another (#130), so a disc's lines here compare with its own in a fresh
	// process.
	static int runHashes(App& app, const std::vector<std::string>& discs, long long frames,
		const std::vector<std::string>& outs, const std::string& endStatePath, long long saveFrame,
		const std::string& savePath, const std::string& loadPath, const Options& options)
	{
		if(!SDL_Init(0)) { std::fprintf(stderr, "chevoz: SDL_Init: %s\n", SDL_GetError()); return 1; }
		std::ofstream endStates;
		if(!endStatePath.empty())
		{
			endStates.open(pathFromUtf8(endStatePath), std::ios::binary);
			if(!endStates.is_open()) { std::fprintf(stderr, "chevoz: --end-state: can't write %s\n", endStatePath.c_str()); SDL_Quit(); return 1; }
		}
		std::unique_ptr<saturn::Alerts> alerts;     // outlives the core's thread, which feeds it
		CoreThread core(nullptr);
		alerts = watchRuns(core, options);
		core.setSciPort(options.sciPort);
		// --data (#91): that folder's settings.ini and backup memories, as the window uses its own.
		if(!app.settings.folder().empty()) configureCore(app, core);
		if(saveFrame > 0) core.saveAtFrame(saveFrame, savePath);
		if(!loadPath.empty()) core.loadBeforeStart(loadPath);
		core.recordNext(options.record);
		core.replayNext(options.replayInput);
		for(size_t i = 0; i < discs.size(); i++)
		{
			app.settings.setGame("");   // the disc before's own settings aren't this one's
			std::string error;
			if(!core.start(app.biosPath, discs[i], frames, true, error)) { std::fprintf(stderr, "chevoz: %s\n", error.c_str()); SDL_Quit(); return 1; }
			while(!core.finished()) SDL_Delay(HASH_POLL_MS);
			core.stop();
			if(!writeHashes(core, outs[i])) { SDL_Quit(); return 1; }
			if(endStates.is_open()) endStates << core.endState() << '\n';
			if(!core.failure().empty()) { std::fprintf(stderr, "chevoz: %s: %s\n", discs[i].c_str(), core.failure().c_str()); SDL_Quit(); return 1; }
		}
		SDL_Quit();
		return 0;
	}

#if CHEVOZ_DEV_LAYER
	// --lose-gpu's probe (#293): the device removed at the point of the frame `when` names.
	static void loseGpuProbe(const Options& options, GpuWatch& watch, uint64_t uiFrame, const char* when)
	{
		if(options.loseGpuAt <= 0 || uiFrame != (uint64_t)options.loseGpuAt || options.loseGpuWhen != when) return;
		std::string why;
		if(watch.remove(why)) std::clog << "chevoz: --lose-gpu: the device was removed in frame " << uiFrame << ", " << when << std::endl;
		else std::fprintf(stderr, "chevoz: --lose-gpu: %s\n", why.c_str());
	}
#endif

	// The game being played from the gallery: its key, for the time played and its last frame (#90).
	struct Playing
	{
		std::string key;
		std::string framePicture;
		double seconds = 0.0;
		bool active = false;
		// The no-picture notice (#130): the frames seen since power-on and whether one of them had a picture.
		uint64_t lastOrder = 0;      // Frame::order of the last frame counted
		int64_t framesSeen = 0;
		bool pictureSeen = false;
		bool noPictureSaid = false;
	};

	// Ten seconds of one-colour frames since power-on say the BIOS drew nothing (#130): every dump the emulator
	// was measured with shows its logo within 300 frames (1.01 (J) with Virtua Fighter 2 (J): the logo at frame
	// 300, 30-11-2026), and a game's own black (a fade) comes after a picture. Sebas's 1.003 (J) run showed black
	// for 20 s with no word from the window (30-11-2026).
	constexpr int NO_PICTURE_SECONDS = 10;
	constexpr int64_t NO_PICTURE_FRAMES = NO_PICTURE_SECONDS * 60;

	static int64_t nowSeconds()
	{
		return (int64_t)std::time(nullptr);
	}

	static std::string lowerText(std::string s)
	{
		for(char& c : s) c = (char)std::tolower((unsigned char)c);
		return s;
	}

#if CHEVOZ_DEV_LAYER
	// A virtual pad for #90's measurements: SDL's virtual joystick, typed as a gamepad so SDL maps it, plays a
	// script's lines. The gallery is then driven as a pad drives it (ImGui reads it through SDL), with no mouse
	// and no keyboard. One line each, # starts a comment:
	//   wait <frames>         wait-scan            press <a|b|x|y|start|back|up|down|left|right|lb|rb|guide>
	//   expect focus <text>   expect shown <n>     expect search <text>    expect favourite <text>
	//   expect opened <n>     expect cached <n>    log <text>              quit            dismiss
	//   downloads <on|off>    find-covers          (the network checks' control: the settings' checkbox and button)
	//   mouse <x> <y>         click                dclick                  (design points, times the display scale)
	//   minimise              (the window; nothing after it runs: a minimised window's script waits)
	//   open <disc>           (the open dialog's answer, as File > Open disc gives it: the disc powers the machine on,
	//                         the game going closed first, #130)
	//   folder <path>         (the folder dialog's answer: added to the library, #367)
	//   wait-game <frames>    (until the game going has run that many frames of its own)
	//   expect selected <text>   expect running|settings|keyboard|setup <0|1>   expect tab <n>   expect notice <text>
	// "focus" matches the focused card's title, any case; "favourite" a disc's title marked favourite; "opened" and
	// "cached" the library's discFilesOpened() and discsFromCache(). <file>.log gets each line with what the gallery
	// showed; a failed expect writes FAIL and makes chevoz's exit code 3.
	class PadScript
	{
	public:
		bool open(const std::string& path)
		{
			std::ifstream in(pathFromUtf8(path));
			if(!in.is_open()) return false;
			std::string line;
			while(std::getline(in, line))
			{
				if(!line.empty() && line.back() == '\r') line.pop_back();
				const size_t start = line.find_first_not_of(" \t");
				if(start == std::string::npos || line[start] == '#') continue;
				lines.push_back(line.substr(start));
			}
			log.open(pathFromUtf8(path + ".log"), std::ios::binary);
			// SDL drops a pad's events while the window isn't focused (its default): a scripted run on a machine in use
			// lost a press that way (measured), so the script's pad works in the background. Only here: a real pad
			// stays tied to the focused window.
			SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
			SDL_VirtualJoystickDesc desc;
			SDL_INIT_INTERFACE(&desc);
			desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
			desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
			desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
			desc.name = "chevoz pad script";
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
			if(waitGame >= 0) { if(core.started() && core.frameCount() < waitGame) return; waitGame = -1; }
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
				(gallery.keyboardOpen ? "1" : "0") + " settings=" + (app.settingsPageOpen ? std::to_string(app.settingsSection + 1) : std::string("0")) + " selected=\"" + gallery.selectedPath + "\"" + " running=" +
				(core.started() ? "1" : "0") + " frames=" + std::to_string(core.frameCount()) + " paused=" + (core.paused() ? "1" : "0") +
				" disc=\"" + app.discPath + "\" mouse=" +
				std::to_string((int)ImGui::GetIO().MousePos.x) + "," + std::to_string((int)ImGui::GetIO().MousePos.y) + " over=\"" +
				(ImGui::GetCurrentContext()->HoveredWindow ? ImGui::GetCurrentContext()->HoveredWindow->Name : "") + "\" active=" +
				std::to_string(ImGui::GetCurrentContext()->ActiveId) + " hovered=" + std::to_string(ImGui::GetCurrentContext()->HoveredId) +
				" navwin=\"" + (ImGui::GetCurrentContext()->NavWindow ? ImGui::GetCurrentContext()->NavWindow->Name : "") + "\" navhl=" +
				std::to_string((int)ImGui::GetCurrentContext()->NavHighlightItemUnderNav) + " navvis=" + std::to_string((int)ImGui::GetCurrentContext()->NavCursorVisible) +
				" down=" + std::to_string((int)ImGui::GetIO().MouseDown[0]) + " display=" +
				std::to_string((int)ImGui::GetIO().DisplaySize.x) + "x" + std::to_string((int)ImGui::GetIO().DisplaySize.y) + " font=" + std::to_string(ImGui::GetFontSize());
			if(verb == "wait") wait = std::max(0, std::atoi(what.c_str()));
			else if(verb == "wait-scan") waitScan = true;
			else if(verb == "dismiss") app.notice.clear();   // the notice's X, so the next notice is the one expected (#130)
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
						if(disc.path == gallery.selectedPath && !value.empty()) ok = lowerText(disc.title).find(lowerText(value)) != std::string::npos;
				}
				else if(kind == "running") ok = core.started() == (value == "1");
				else if(kind == "setup") ok = app.setupOpen == (value == "1");
				else if(kind == "notice") ok = value.empty() ? app.notice.empty() : lowerText(app.notice).find(lowerText(value)) != std::string::npos;
				else if(kind == "settings") ok = app.settingsPageOpen == (value == "1");
				else if(kind == "keyboard") ok = gallery.keyboardOpen == (value == "1");
				else if(kind == "hints") ok = app.hintsShown == value;   // "" for none, "Esc", a pad's marks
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
				app.hintPad = nullptr;   // as hintDevice after SDL's own mouse event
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
			else if(verb == "downloads")
			{
				app.settings.setBool(KEY_DOWNLOADS, what == "on", false);
				applySettings(app);
				app.requests.saveSettings = true;
			}
			else if(verb == "find-covers") { if(covers) covers->find(library.discs()); }
			else if(verb == "minimise") SDL_MinimizeWindow(window);
			else if(verb == "open")
			{
				if(what.empty()) { say(head + line + " FAIL no disc"); failed = true; return; }
				disc = what;
			}
			else if(verb == "folder")
			{
				if(what.empty()) { say(head + line + " FAIL no folder"); failed = true; return; }
				folder = what;
			}
			else if(verb == "wait-game") waitGame = std::max(0, std::atoi(what.c_str()));
			else if(verb == "quit") app.requests.quit = true;
			else { say(head + line + " FAIL unknown line"); failed = true; return; }
			say(head + line + state);
		}

		bool ok() const { return !failed; }
		// The disc an "open" line asked for, taken by the loop as the open dialog's (empty: none).
		std::string disc;
		std::string folder;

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
				{ "lb", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER }, { "rb", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER },
				{ "guide", SDL_GAMEPAD_BUTTON_GUIDE } };   // Home: the pause guide over a game (#90, #130)
			for(const auto& b : BUTTONS) if(name == b.name) return b.button;
			return -1;
		}

		std::vector<std::string> lines;
		size_t at = 0;
		long long waitGame = -1;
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
	// until the user gives one (#90: "the last screen played").
	static void endPlay(Playing& playing, Library& library, Pictures* pictures, const Frame& frame)
	{
		if(!playing.active) return;
		playing.active = false;
		library.addPlayed(playing.key, (int64_t)playing.seconds, nowSeconds());
		// A frame of one colour (the display off, the BIOS's black before the game draws) is no picture of the game:
		// a play stopped during the boot left a black card (seen 29-11-2026), so the picture before it stays.
		if(!oneColour(frame) && frame.number >= 0 && frame.width > 0 && machine::writePng(playing.framePicture, frame.width, frame.height, frame.rgba))
		{
			library.frameWritten(playing.key);
			if(pictures) pictures->forget(playing.framePicture);
		}
	}

	// Closes the game going, if any: its thread ends (and writes the backup memories it has to), its time and its
	// last frame go to the library, the guide over it closes and its own settings stop applying.
	static void closeGame(App& app, Library& library, Pictures& pictures, Presenter& presenter, Frame& frame, Playing& playing)
	{
		app.core->stop();
		app.core->takeLast(frame);
		endPlay(playing, library, &pictures, frame);
		presenter.forget();
		frame = Frame{};
		if(app.guideOpen) toggleGuide(app);
		app.settings.setGame("");
		applySettings(app);
		app.slotsStale = true;
	}

	// Powers the machine on with `disc`, from the state a fresh process starts from (machine::build, #130): the one
	// way the window starts a game, closing the one going first. The disc's own settings apply from its mount
	// (configureCore). `frames` > 0 caps the run and keeps its frame hashes (a gallery-started run hashed as the
	// command line's).
	static bool powerOnWith(App& app, Library& library, Pictures& pictures, Presenter& presenter, Frame& frame,
		Playing& playing, const std::string& disc, long long frames)
	{
		closeGame(app, library, pictures, presenter, frame, playing);
		if(app.settingsPageOpen) closeSettingsPage(app);
		app.stateNotice.clear();
		app.discPath = disc;
		configureCore(app, *app.core);
		std::string error;
		const bool started = app.core->start(app.biosPath, disc, frames, false, error);
		if(!started)
		{
			app.notice = error;
			app.settings.setGame("");
		}
		applySettings(app);
		app.slotsStale = true;
		if(!started) return false;
		playing = Playing{};
		playing.lastOrder = frame.order;   // the frame kept from the last run isn't this one's
		for(const Disc& d : library.discs())
			if(d.path == disc) { playing.key = d.key(); playing.framePicture = d.framePicture; playing.active = true; }
		// The region notice (#130): when the disc isn't for the console's area, said now, before the BIOS's black.
		// The game's own Region value applies, as configureCore gave it to the core.
		if(app.notice.empty())
			for(const Disc& d : library.discs())
				if(d.path == disc)
				{
					const std::string mode = app.settings.get(KEY_REGION, "bios");
					app.notice = regionNotice(d.title, d.region, consoleArea(mode, app.biosArea), mode == "bios");
				}
		return true;
	}

	// The BIOS the player chose (#91, cheviman/saturn-recomp#5): refused unless it is a Saturn BIOS; one chosen in the menu is remembered
	// in the settings, one given with --bios is this run's.
	static void chooseBios(App& app, const std::string& path, bool remember)
	{
		std::ifstream file(pathFromUtf8(path), std::ios::binary);
		std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		const BiosCheck check = checkBios(bytes.data(), bytes.size(), path);
		if(!file.is_open() || check.verdict == BiosVerdict::NOT_A_BIOS)
		{
			app.notice = "Not a Saturn BIOS: " + path + (file.is_open() ? " (" + check.name + ")" : " (can't read it)");
			return;
		}
		app.biosPath = path;
		app.biosArea = check.area;
		app.biosNote = check.note;
		app.biosName = check.verdict == BiosVerdict::KNOWN ? check.name + " (a dump the emulator was measured with)"
			: check.verdict == BiosVerdict::OPEN_BIOS ? check.name + " (the open boot ROM: discs of every region)"
			: check.name + " (a Saturn BIOS, not one the emulator was measured with)";
		// A dump games don't boot on says so the moment it is chosen (#130: Sebas chose 1.003 (J) by its file name,
		// "Sega Saturn BIOS (Oct 12, 1994)", and every game stayed black with no word from the window, 30-11-2026).
		if(!check.note.empty()) app.notice = check.name + ": " + check.note;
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

	// SDL's own messages go to the log file as well (#91): a GPU or audio failure is in the bug report.
	static void SDLCALL logSdl(void* userdata, int category, SDL_LogPriority priority, const char* message)
	{
		(void)category;
		(void)priority;
		static_cast<LogFile*>(userdata)->write(std::string("SDL: ") + message);
	}

	static std::string urlOfFolder(const std::string& folder)
	{
		std::string url = "file:///" + folder;
		for(char& c : url) if(c == '\\') c = '/';
		return url;
	}

	// What the window says in its notice goes to the log too, once each (#374): a report from another machine then
	// says what was on its screen.
	static void logNotice(const App& app, std::string& logged)
	{
		if(app.notice == logged) return;
		logged = app.notice;
		if(!logged.empty()) std::clog << "chevoz: notice: " << logged << std::endl;
	}

	static int runWindow(App& app, const Options& options)
	{
		// The data folder and its log first (#374): whatever fails from here is in the log.
		// The data folder (#91): the settings, the log, the save states, the backup memories and the library's files.
		std::string dataFolder = options.data;
		if(!dataFolder.empty())
		{
			std::error_code made;
			std::filesystem::create_directories(pathFromUtf8(dataFolder), made);
		}
		else if(char* pref = SDL_GetPrefPath(PREF_ORG, PREF_APP))
		{
			dataFolder = pref;
			SDL_free(pref);
		}
		while(!dataFolder.empty() && (dataFolder.back() == '/' || dataFolder.back() == '\\')) dataFolder.pop_back();
		std::string logError;
		if(app.log.open(dataFolder, logError)) SDL_SetLogOutputFunction(logSdl, &app.log);
		else app.notice = "No log file: " + logError;
		reportTo(&app.log, !options.padScript.empty() || options.mcp);
		catchCrashes();
		std::clog << "chevoz: data folder " << (dataFolder.empty() ? std::string("(none)") : dataFolder) << std::endl;
		std::clog << "chevoz: " << machineLine() << std::endl;
		if(!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD))
		{
			reportFailure("can't start SDL (video and gamepads): " + std::string(SDL_GetError()));
			return 1;
		}
		// Audio on its own (cheviman/saturn-fullset#866): on a Linux without ALSA's library SDL's audio can't start ("Failed loading
		// libasound.so.2", cheviman/saturn-fullset#740's clean run), and asked together with the video it took the window down. Without it
		// the window runs without sound, as when the library loads and no device answers.
		std::string audioError;
		if(!SDL_InitSubSystem(SDL_INIT_AUDIO))
		{
			audioError = SDL_GetError();
			std::fprintf(stderr, "chevoz: no audio: %s\n", audioError.c_str());
		}
		if(!audioError.empty()) app.log.write("SDL: no audio: " + audioError);
		if(!app.settings.load(dataFolder)) app.notice = "Can't read the settings file " + app.settings.path();
		else if(importLibraryIni(app.settings)) app.requests.saveSettings = true;
		applySettings(app);
		if(!app.biosPath.empty())
		{
			const std::string chosen = app.biosPath;
			app.biosPath.clear();
			chooseBios(app, chosen, false);
		}
		std::string noticeLogged;
		logNotice(app, noticeLogged);
		float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
		if(scale <= 0.0f) scale = 1.0f;
		// The interface's own scale: Dear ImGui draws a font at a whole number of pixels, so the design's 14 points at
		// a content scale of 1.25 are 18 pixels, not 17.5, and every size follows the font (k = font / 14 in the
		// ui_*.cpp files). The window is sized by that scale, or the design's 1280 points don't fit in it: the gallery
		// showed four columns of its five (seen 30-11-2026, #137).
		const float uiScale = (float)(int)(theme::FONT_SIZE * scale + 0.5f) / theme::FONT_SIZE;
		SDL_Window* window = SDL_CreateWindow(WINDOW_TITLE, (int)(WINDOW_WIDTH * uiScale + 0.5f), (int)(WINDOW_HEIGHT * uiScale + 0.5f),
			SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
		if(!window)
		{
			reportFailure("can't open the window: " + std::string(SDL_GetError()));
			return 1;
		}
		SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
		// SPIR-V for Vulkan, DXIL for Direct3D 12, MSL and metallib for Metal: the formats ImGui's backend carries.
		// The backend the player chose (Settings, Video), or SDL's choice when it has none or it can't be made.
		const SDL_GPUShaderFormat formats = SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL
			| SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_METALLIB;
		// Direct3D 12's adapter (#293): the command line's, or Settings > Video's. WARP is Direct3D 12's, so it takes
		// that backend whatever the backend setting says; elsewhere than Windows there is no WARP and no fallback.
		const std::string adapterChoice = options.gpuAdapter.empty() ? app.present.gpuAdapter : options.gpuAdapter;
#ifdef _WIN32
		bool onWarp = adapterChoice == "warp";
		const bool warpFallback = adapterChoice != "hardware" && adapterChoice != "warp";
#else
		bool onWarp = false;
		const bool warpFallback = false;
		if(adapterChoice == "warp") std::clog << "chevoz: --gpu-adapter warp is Direct3D 12's, Windows only: the GPU runs" << std::endl;
#endif
		SDL_GPUDevice* device = nullptr;
		if(onWarp) device = createGpuDevice(formats, "direct3d12", true);
		else if(!app.present.gpuBackend.empty()) device = createGpuDevice(formats, app.present.gpuBackend.c_str(), false);
		if(!device && (onWarp || !app.present.gpuBackend.empty()))
			std::clog << "chevoz: no " << (onWarp ? std::string("direct3d12 software (WARP)") : app.present.gpuBackend) << " device, SDL chooses" << std::endl;
		if(!device)
		{
			onWarp = false;
			device = createGpuDevice(formats, nullptr, false);
		}
#if CHEVOZ_DEV_LAYER
		// --lose-gpu <n>:create: the GPU gives no device at the start (#374).
		if(device && options.loseGpuWhen == "create" && !onWarp)
		{
			SDL_DestroyGPUDevice(device);
			device = nullptr;
			SDL_SetError("--lose-gpu: no device given");
		}
#endif
		if(device)
		{
			app.gpuInUse = gpuInUse(device);
			std::clog << "chevoz: GPU " << app.gpuInUse << std::endl;
		}
		bool claimed = device && SDL_ClaimWindowForGPUDevice(device, window);
		// A GPU that gives no device at all, or one that can't take the window: the software device too, as for one lost
		// at the first frame (#374).
		if(!claimed && warpFallback && !onWarp)
		{
			const std::string why = SDL_GetError();
			std::clog << "chevoz: no GPU device (" << why << "), trying Direct3D 12's software adapter (WARP)" << std::endl;
			if(device) SDL_DestroyGPUDevice(device);
			device = createGpuDevice(formats, "direct3d12", true);
			claimed = device && SDL_ClaimWindowForGPUDevice(device, window);
			if(claimed)
			{
				onWarp = true;
				app.gpuInUse = gpuInUse(device);
				std::clog << "chevoz: GPU " << app.gpuInUse << std::endl;
				app.notice = "The GPU gave no device (" + why + "): Windows' software renderer (WARP) shows the window, slower.";
			}
		}
		if(!claimed)
		{
			reportFailure("no GPU device: " + std::string(SDL_GetError()) +
				"\nchevoz needs Direct3D 12, Vulkan or Metal. An updated graphics driver may give it one.");
			return EXIT_GPU_FAILED;
		}
		// The device-lost question (#293), where it can be asked: Direct3D 12. Elsewhere the loss is seen when an SDL call
		// fails.
		GpuWatch watch;
		std::string watchWhy;
		if(watch.attach(device, watchWhy)) std::clog << "chevoz: the GPU device is asked whether it was lost before every frame" << std::endl;
		else std::clog << "chevoz: the GPU device can't be asked whether it was lost: " << watchWhy << std::endl;
		bool vsync = app.present.vsync;
		SDL_SetGPUSwapchainParameters(device, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode(device, window, vsync));
		SDL_ShowWindow(window);
		app.window = window;

		SDL_AudioSpec spec{};
		spec.format = SDL_AUDIO_F32;
		spec.channels = AUDIO_CHANNELS;
		spec.freq = AUDIO_RATE;
		// The stream the core writes to, bound to the device the player chose (#91: a device change rebinds it).
		SDL_AudioStream* sound = audioError.empty() ? SDL_CreateAudioStream(&spec, &spec) : nullptr;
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
		io.IniFilename = nullptr;   // the settings file is #91's
		theme::apply(scale);
		app.fonts = theme::loadFonts(scale);
		ImGui_ImplSDL3_InitForSDLGPU(window);
		ImGui_ImplSDLGPU3_InitInfo init = {};
		init.Device = device;
		init.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(device, window);
		init.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
		ImGui_ImplSDLGPU3_Init(&init);

		int exitCode = 0;
		std::unique_ptr<saturn::Alerts> alerts;     // outlives the core's thread, which feeds it
		{
			vdp2_gpu::GpuComposer gpuComposer;      // outlives the core's thread, which draws with it (#383)
			CoreThread core(sound);
			alerts = watchRuns(core, options);
			core.setSciPort(options.sciPort);
			app.core = &core;
			core.setAudioLead(app.audio.latencyFrames);
			core.setRateLog(options.rateLog);
			if(!options.loadState.empty()) core.loadBeforeStart(options.loadState);
			core.recordNext(options.record);
			core.replayNext(options.replayInput);
			Presenter presenter(device);
			TextureCache thumbs(device);
			app.thumbs = &thumbs;
			Frame frame;
			Pending pendingDisc, pendingBios, pendingFolder;
			bool aspectLocked = false;
			int galleryW = 0, galleryH = 0;   // the window's size before a game narrowed it to 4:3
			float barStrip = 0.0f;            // the in-game bar's strip above the picture, as of the last frame drawn
			int aspectW = 0;                  // the window's width and strip its aspect was last set for
			float aspectStrip = 0.0f;

			// The library (#90): its folders from the settings, or the command line's for this run and the next.
			Library library(dataFolder.empty() ? std::string() : dataFolder + "/");
			Covers covers(library);
			app.library = &library;
			app.covers = &covers;
			applySettings(app);   // the library's own: whether covers are downloaded
			if(!options.libraries.empty()) setLibraryFolders(app, options.libraries);
			else
			{
				library.folders = libraryFolders(app.settings);
				if(!library.folders.empty()) library.scan();
			}
			Pictures pictures(device);
			GalleryState gallery;
			Playing playing;
			SetupState setup;
			std::string titleShown = WINDOW_TITLE;
			// A disc asked for (the command line, the open dialog or the gallery), started on the next turn of the loop.
			std::string wanted = app.discPath;
			// --mcp (#92): the client's lines are read on a thread of their own and served once an interface frame.
			std::unique_ptr<McpWindow> mcp;
			std::unique_ptr<McpLines> mcpLines;
			if(options.mcp)
			{
				mcp = std::make_unique<McpWindow>([out = options.mcp](const std::string& line)
					{ std::fwrite(line.data(), 1, line.size(), out); std::fputc('\n', out); std::fflush(out); },
					[&wanted](const std::string& disc) { wanted = disc; });
				mcp->setAlerts(alerts.get());
				mcp->setFiles(options.files);
				mcpLines = std::make_unique<McpLines>();
			}
			bool padHeld = false;        // the press that started a game stays off the game until let go
			const long long hashFrames = options.hashes.empty() ? 0 : options.frames;
			uint64_t uiFrame = 0;
			Uint64 lastTicks = SDL_GetTicks();
#if CHEVOZ_DEV_LAYER
			PadScript script;
			const bool scripted = !options.padScript.empty();
			if(scripted && !script.open(options.padScript))
			{
				std::fprintf(stderr, "chevoz: --pad-script: can't run %s\n", options.padScript.c_str());
				exitCode = 2;
				app.requests.quit = true;
			}
#endif

			bool done = false;
			const char* endedBy = "a quit asked for (the menu, the script or the hash run's end)";
			// The GPU device lost (#293), and why: SDL's error or the removal reason the device gives.
			bool gpuLost = false;
			std::string gpuError;
			// Until the window's first frame is done on the GPU (#293): a device lost by then is replaced by one on
			// Direct3D 12's software adapter (WARP), when the adapter setting allows it. Windows Sandbox's
			// paravirtualized GPU is lost there: "Could not create buffer! 0x887A0006" (DXGI_ERROR_DEVICE_HUNG) at the
			// first frame, seen with the diag build of 18-12-2026. A device lost later ends the window as before.
			bool firstFramePending = true;
			// The VDP2's picture on the window's GPU (#383), Settings > Video's last row: from the game's first picture
			// on, as the no-picture notice looks at the pixels until then. `gpuRefused`: it couldn't, said once, and the
			// processor draws until the row is turned off and on.
			bool gpuDrawing = false, gpuRefused = false;
			// The composer opens on a thread of its own: the driver took 2.0 s with the shader the first time on
			// Direct3D 12 and 1.5 s on Vulkan (0.01 s from its cache after that, RTX 3090, 31-12-2026). The processor
			// draws meanwhile. Nothing else touches the composer until it is done.
			std::string gpuOpenWhy;
			std::future<bool> gpuOpening;
			auto stopGpu = [&]()
			{
				core.setGpu({});
				gpuDrawing = false;
			};
			auto closeGpu = [&]()
			{
				stopGpu();
				if(gpuOpening.valid()) gpuOpening.get();
				gpuComposer.close();
			};
			auto refuseGpu = [&](const std::string& why)
			{
				closeGpu();
				gpuRefused = true;
				const std::string line = "The GPU can't draw the game's picture (" + why + "): the processor draws it.";
				app.log.write("chevoz: " + line);
				if(app.notice.empty()) app.notice = line;
			};
			auto chooseDrawer = [&]()
			{
				if(!app.present.gpuDraws) gpuRefused = false;
				const bool wantsGpu = app.present.gpuDraws && !gpuRefused && hashFrames == 0 && core.started() && playing.pictureSeen;
				if(gpuDrawing && gpuComposer.failed()) refuseGpu("an error of the GPU's: the log has it");
				else if(gpuDrawing && !wantsGpu) stopGpu();
				else if(!gpuDrawing && wantsGpu)
				{
					if(gpuOpening.valid())
					{
						if(gpuOpening.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
						if(!gpuOpening.get()) { refuseGpu(gpuOpenWhy); return; }
					}
					else if(!gpuComposer.isOpen())
					{
						gpuOpening = std::async(std::launch::async, [&gpuComposer, &gpuOpenWhy, on = device]() { return gpuComposer.open(on, gpuOpenWhy); });
						return;
					}
					core.setGpu([&gpuComposer, said = false](Vdp2& vdp2, Vdp1& vdp1, bool& displayOff) mutable
					{
						std::string reason;
						std::shared_ptr<vdp2_gpu::Picture> picture = gpuComposer.draw(vdp2, vdp1, displayOff, reason);
						// A frame left to the processor is as good a frame: the log says the first one's reason
						if(!picture && !said)
						{
							said = true;
							std::clog << "chevoz: the GPU left a frame to the processor: " << reason << std::endl;
						}
						return picture;
					});
					gpuDrawing = true;
				}
			};
			// The window's device made again on WARP: what was made on the lost device is released there and made
			// again on the new one (the frame, the gallery's pictures, the States tab's thumbnails, Dear ImGui's
			// textures). False with gpuError extended when it can't be, and then the window ends as for any loss.
			auto moveToWarp = [&]() -> bool
			{
				const std::string lostOne = app.gpuInUse;
				// Everything of the lost device goes first. SDL makes a Direct3D 12 device only after checking the first
				// adapter's (D3D12_PrepareDriver), and Direct3D 12 hands back the lost device for that adapter while any
				// reference to it lives: with the old device still up, SDL said "SDL_HINT_GPU_DRIVER direct3d12
				// unsupported!" (measured with --lose-gpu 1:start, 18-12-2026).
				// The game's picture goes back to the processor (#383): the software device is slower at it.
				closeGpu();
				gpuRefused = true;
				SDL_WaitForGPUIdle(device);
				ImGui_ImplSDLGPU3_Shutdown();
				presenter.moveTo(nullptr);
				thumbs.moveTo(nullptr);
				pictures.moveTo(nullptr);
				SDL_ReleaseWindowFromGPUDevice(device, window);
				watch.release();
				SDL_DestroyGPUDevice(device);
				device = createGpuDevice(formats, "direct3d12", true);
				if(!device)
				{
					app.gpuInUse.clear();
					gpuError += "; no software (WARP) device either: " + std::string(SDL_GetError());
					return false;
				}
				onWarp = true;
				app.gpuInUse = gpuInUse(device);
				presenter.moveTo(device);
				thumbs.moveTo(device);
				pictures.moveTo(device);
				app.slotsStale = true;   // the States tab sets its thumbnails again
				// A window takes one swapchain, and the lost device's can outlive it: a present queued on the lost device
				// kept it, and DXGI refused the software device's ("Could not create swapchain! ... 0x80070005",
				// --lose-gpu 1:draw in the gallery, 5 runs of 5). Then the window is made again, as it was, and the old
				// one goes with the swapchain it keeps.
				//? One run of this path with a game (tiles, --lose-gpu 1:draw, 1500 frames, 18-12-2026) stayed at the
				//? game's frame 0 for 12 minutes, the window answering; killed before its stacks were taken. Not seen
				//? again in 42 runs: 22 that day, then 0 of 20 with that run's exact command line (#293).
				if(!SDL_ClaimWindowForGPUDevice(device, window))
				{
					const std::string refused = SDL_GetError();
					int x = 0, y = 0, w = 0, h = 0;
					SDL_GetWindowPosition(window, &x, &y);
					SDL_GetWindowSize(window, &w, &h);
					SDL_Window* fresh = SDL_CreateWindow(WINDOW_TITLE, w, h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
					if(!fresh || !SDL_ClaimWindowForGPUDevice(device, fresh))
					{
						gpuError += "; the software (WARP) device can't take the window (" + refused + ") nor a new one: " + SDL_GetError();
						if(fresh) SDL_DestroyWindow(fresh);
						return false;
					}
					SDL_SetWindowPosition(fresh, x, y);
					if(app.present.fullscreen) SDL_SetWindowFullscreen(fresh, true);
					ImGui_ImplSDL3_Shutdown();
					ImGui_ImplSDL3_InitForSDLGPU(fresh);
					SDL_ShowWindow(fresh);
					SDL_DestroyWindow(window);
					window = fresh;
					app.window = fresh;
					std::clog << "chevoz: the software device took a new window: the old one kept the lost device's swapchain (" << refused << ")" << std::endl;
				}
				SDL_SetGPUSwapchainParameters(device, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode(device, window, vsync));
				init.Device = device;
				init.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(device, window);
				ImGui_ImplSDLGPU3_Init(&init);
				std::string why;
				if(watch.attach(device, why)) std::clog << "chevoz: the software device is asked whether it was lost before every frame" << std::endl;
				else std::clog << "chevoz: the software device can't be asked whether it was lost: " << why << std::endl;
				const std::string line = "chevoz: the GPU device (" + lostOne + ") was lost before the first frame was done (" +
					gpuError + "); the window goes on with " + app.gpuInUse;
				std::clog << line << std::endl;
				app.log.write(line);
				app.notice = "The GPU (" + lostOne + ") failed at the start: Windows' software renderer (WARP) shows the window, "
					"slower. Settings > Video > Window's GPU adapter chooses.";
				return true;
			};
			while(!done)
			{
				logNotice(app, noticeLogged);
				SDL_Event event;
				while(SDL_PollEvent(&event))
				{
					ImGui_ImplSDL3_ProcessEvent(&event);
					hintDevice(app, event);
					// SDL's quit after the window's close request is the window closing; alone, a signal (SIGINT, SIGTERM).
					if(event.type == SDL_EVENT_QUIT) { done = true; if(std::strcmp(endedBy, "the window closed") != 0) endedBy = "SDL's quit event (a signal, or the system)"; }
					if(event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == SDL_GetWindowID(window)) { done = true; endedBy = "the window closed"; }
					// The first two gamepads are ports 1 and 2 (#91), each read through its own device's map.
					if(event.type == SDL_EVENT_GAMEPAD_ADDED)
						for(int port = 0; port < PAD_PORTS; port++)
							if(!app.pads[port])
							{
								app.pads[port] = SDL_OpenGamepad(event.gdevice.which);
								app.padMaps[port] = loadPadMap(app.settings, padGuid(app.pads[port]));
								app.padStates[port] = PadPortState{};
								std::clog << "chevoz: port " << port + 1 << ": " << (SDL_GetGamepadName(app.pads[port]) ? SDL_GetGamepadName(app.pads[port]) : "gamepad")
									<< " (" << padGuid(app.pads[port]) << ")" << std::endl;
								break;
							}
					if(event.type == SDL_EVENT_GAMEPAD_REMOVED)
						for(int port = 0; port < PAD_PORTS; port++)
							if(app.pads[port] && SDL_GetGamepadID(app.pads[port]) == event.gdevice.which)
							{
								SDL_CloseGamepad(app.pads[port]);
								app.pads[port] = nullptr;
								app.padMaps[port] = defaultPadMap();
								app.padStates[port] = PadPortState{};
								if(app.controllersPort == port) app.padCapture = -1;
							}
					// The Controllers section waits for a press (#91, ui_settings.h).
					if(captureBinding(app, event)) continue;
					// A press on the pad after the pointer moved: the pointer hides ImGui's nav cursor, and ImGui drops
					// the pad's A while it is hidden, so changing from the mouse to the pad lost the first press.
					if(event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) ImGui::SetNavCursorVisible(true);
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
						// In the gallery Esc belongs to its search; the guide is for a game.
						else if(key == SDLK_ESCAPE && (core.started() || app.guideOpen)) toggleGuide(app);
						else if(key == SDLK_RETURN && alt) app.requests.toggleFullscreen = true;
						// Before the keyboard's check below: the gallery and the first screen hold ImGui's keyboard focus,
						// so both keys were dead there, and with the old menu bar gone (#137) nothing else opens them.
						else if(key == SDLK_O && ctrl && !app.guideOpen && !app.settingsPageOpen) app.requests.openDisc = true;
#if CHEVOZ_DEV_LAYER
						else if(key == SDLK_F12) app.devVisible = !app.devVisible;
#endif
						else if(!io.WantCaptureKeyboard && !app.guideOpen && !app.settingsPageOpen)
						{
							if(key == SDLK_SPACE && core.started()) core.setPaused(!core.paused());
							else if(key == SDLK_F10 && core.started() && core.paused()) core.stepFrame();
							// Quick save and quick load (#91), as other emulators put them on F2 and F4.
							else if(key == SDLK_F2 && core.started() && !core.stateBusy())
								core.saveState(stateSlotPath(app.settings.folder(), core.discProduct(), STATE_SLOT_QUICK), STATE_SLOT_QUICK);
							else if(key == SDLK_F4 && core.started() && !core.stateBusy())
								core.loadState(stateSlotPath(app.settings.folder(), core.discProduct(), STATE_SLOT_QUICK));
						}
					}
				}
				if(hashFrames > 0 && core.started() && core.finished())
				{
					// The gallery-started run, hashed as the command line's: written once it has run its frames, before
					// the wait of a minimised window, where the game runs on and this wasn't looked at.
					core.takeFrame(frame);
					core.stop();
					endPlay(playing, library, &pictures, frame);
					if(!writeHashes(core, options.hashes)) exitCode = 1;
					app.requests.quit = true;
				}
				if(done || app.requests.quit) break;
				// The MCP is served with the window minimised too. The client closing its end closes the window.
				if(mcp)
				{
					std::string line;
					while(mcpLines->take(line, false)) mcp->push(std::move(line));
					if(!mcp->poll(core) && mcpLines->ended()) app.requests.quit = true;
				}
				if(wanted.empty() && (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED)) { SDL_Delay(MINIMISED_WAIT_MS); continue; }
				const Uint64 ticks = SDL_GetTicks();
				const double elapsed = (double)(ticks - lastTicks) / MS_PER_SECOND;
				lastTicks = ticks;
				uiFrame++;

				// The pads go to the game only while nothing of the interface takes them, and not the press that started
				// the game: it is held off until every button is let go. Port 1 reads the keyboard when it has no pad;
				// port 2 only a pad, and is empty without one. Each port is the kind its device's settings choose (#260);
				// held off, it stays plugged in with nothing pressed.
				PadBytes pads[PAD_PORTS];
				bool released = true;
				for(int port = 0; port < PAD_PORTS; port++)
				{
					if(port == 0 || app.pads[port]) pads[port] = readPad(app.pads[port], app.padMaps[port], app.padStates[port]);
					if(pads[port].first != 0xFF || (pads[port].second & PAD_SECOND_BUTTONS) != PAD_SECOND_BUTTONS) released = false;
				}
				if(released) padHeld = false;
				const bool toGame = !padHeld && !app.guideOpen && !app.settingsPageOpen && !io.WantCaptureKeyboard;
				for(int port = 0; port < PAD_PORTS; port++) core.setPad(port, toGame ? pads[port] : releasedPad(pads[port]));
				// While a binding waits for its press the pad mustn't also move the interface.
				if(app.padCapture >= 0) io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
				else io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;

				std::string path;
				bool stateOk = false;
				std::string stateMessage;
				if(core.takeStateResult(stateOk, stateMessage))
				{
					app.stateNotice = (stateOk ? "" : "Failed: ") + stateMessage;
					app.slotsStale = true;
					std::clog << "chevoz: state " << stateMessage << std::endl;
				}
				if(takePending(pendingBios, path)) chooseBios(app, path, true);
				if(!app.requests.useBios.empty())
				{
					chooseBios(app, app.requests.useBios, true);
					app.requests.useBios.clear();
				}
				// On the first screen a disc chosen is a step done, not a start: its button starts it (#137).
				if(takePending(pendingDisc, path)) (app.setupOpen ? app.discPath : wanted) = path;
				if(takePending(pendingFolder, path))
				{
					std::vector<std::string> folders = library.folders;
					if(std::find(folders.begin(), folders.end(), path) == folders.end()) folders.push_back(path);
					setLibraryFolders(app, folders);
				}
				if(app.requests.rescanLibrary)
				{
					// The pictures too: a texture is kept by its file's path, so a cover replaced stayed the old one (#368).
					// Here, before the interface is drawn, and not with the requests after it: the frame drawn names the
					// textures, and the upload that comes before its render pass releases the forgotten ones (it crashed).
					pictures.forgetAll();
					library.scan();
					app.requests.rescanLibrary = false;
				}
				if(!wanted.empty() && app.biosPath.empty())
				{
					app.discPath = wanted;   // the command line's disc with no BIOS: the first screen names it
					wanted.clear();
				}
				else if(!wanted.empty())
				{
					if(powerOnWith(app, library, pictures, presenter, frame, playing, wanted, hashFrames)) padHeld = true;
					wanted.clear();
				}
				if(playing.active && core.started() && !core.paused() && !core.finished()) playing.seconds += elapsed;
				app.playedSeconds = playing.active ? library.state(playing.key).playedSeconds + static_cast<int64_t>(playing.seconds) : -1;
				// The no-picture notice (#130): NO_PICTURE_FRAMES frames since power-on, every one of one colour. The
				// check ends at the first frame with a picture, so the frame is scanned only while the screen is
				// black. The region notice, when it is up, already says why the screen is black.
				if(core.started() && !playing.pictureSeen && frame.order != playing.lastOrder)
				{
					playing.lastOrder = frame.order;
					playing.framesSeen++;
					if(!oneColour(frame)) playing.pictureSeen = true;
					else if(playing.framesSeen >= NO_PICTURE_FRAMES && !playing.noPictureSaid)
					{
						playing.noPictureSaid = true;
						if(app.notice.empty()) app.notice = noPictureNotice(app.biosName, NO_PICTURE_SECONDS, app.biosNote);
					}
				}
				chooseDrawer();
				if(!core.failure().empty() && app.notice.empty()) app.notice = core.failure();
				// The starting state (#130): from Play until the first frame with a picture the screen is the BIOS's
				// black, and nothing said the game was coming (Sebas, 30-11-2026: "no sabés si se colgó o no"). The user
				// layer draws it over the black; the pause guide and a finished run have the screen for themselves.
				app.starting = core.started() && !core.finished() && !playing.pictureSeen;
				if(app.starting) app.startingFrames = playing.framesSeen;

				// While a game runs in a window, the window keeps 4:3 for the picture under the bar's strip, so the
				// picture touches every edge left; the start screen and full screen are free.
				const bool lockAspect = core.started() && !app.present.fullscreen;
				if(lockAspect != aspectLocked)
				{
					// The size goes with the lock: 4:3 at the window's height for the game, the size the gallery had
					// when the game ends. A maximised window keeps its size (SDL ignores the call), and the lock alone
					// then letterboxes nothing: the presenter fits the picture.
					int w = 0, h = 0;
					SDL_GetWindowSize(window, &w, &h);
					if(lockAspect)
					{
						galleryW = w;
						galleryH = h;
						SDL_SetWindowSize(window, (int)((h - barStrip) * PICTURE_ASPECT + 0.5f), h);
						aspectW = 0;
					}
					else SDL_SetWindowAspectRatio(window, 0.0f, 0.0f);
					if(!lockAspect && galleryW > 0 && !app.present.fullscreen) SDL_SetWindowSize(window, galleryW, galleryH);
					aspectLocked = lockAspect;
				}
				// The strip doesn't grow with the window, so the window's aspect depends on its width and is set again
				// when that changes: a drag keeps the aspect it began with, and its end takes the few lines of
				// difference off the height. A maximised window's size isn't the one it goes back to.
				if(aspectLocked && !(SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED))
				{
					int w = 0, h = 0;
					SDL_GetWindowSize(window, &w, &h);
					if(w > 0 && (w != aspectW || barStrip != aspectStrip))
					{
						const float aspect = (float)w / (float)(int)(w / PICTURE_ASPECT + barStrip + 0.5f);
						SDL_SetWindowAspectRatio(window, aspect, aspect);
						aspectW = w;
						aspectStrip = barStrip;
					}
				}
				// The title (#370): the frames the machine ran in its last second, which the core counts once a second. A
				// paused core counts nothing and would leave its last figure standing.
				std::string title = WINDOW_TITLE;
				if(core.started() && !core.finished() && app.settings.getBool(KEY_TITLE_RATE, false))
				{
					char rate[32];
					std::snprintf(rate, sizeof rate, " \xC2\xB7 %.1f fps", core.rate());
					title += core.paused() ? " \xC2\xB7 paused" : rate;
				}
				if(title != titleShown && SDL_SetWindowTitle(window, title.c_str())) titleShown = title;
				app.setupOpen = setupShown(app.setupOpen, core.started(), !app.biosPath.empty(), !library.folders.empty());
				app.galleryShown = !core.started() && !app.setupOpen;
#if CHEVOZ_DEV_LAYER
				if(scripted) script.step(app, library, &covers, gallery, core, uiFrame);
				if(scripted && !script.disc.empty()) { wanted = script.disc; script.disc.clear(); }
				if(scripted && !script.folder.empty())
				{
					std::vector<std::string> folders = library.folders;
					folders.push_back(script.folder);
					setLibraryFolders(app, folders);
					script.folder.clear();
				}
#endif

				ImGui_ImplSDLGPU3_NewFrame();
				ImGui_ImplSDL3_NewFrame();
#if CHEVOZ_DEV_LAYER
				if(scripted) script.inject(io);
#endif
				ImGui::NewFrame();
#if CHEVOZ_DEV_LAYER
				if(app.devVisible) ImGui::DockSpaceOverViewport(0, nullptr, ImGuiDockNodeFlags_PassthruCentralNode);
#endif
				// The Settings page covers the window, so the gallery under it is neither drawn nor driven.
				if(app.galleryShown && !app.guideOpen && !app.settingsPageOpen)
				{
					GalleryModel model;
					model.discs = library.discs();
					model.state = [&library](const std::string& key) { return library.state(key); };
					model.picture = [&pictures](const std::string& file, ImVec2& size) { return pictures.get(file, size); };
					model.scanning = library.scanning();
					model.padConnected = app.pads[0] || app.pads[1];
					model.now = nowSeconds();
					const GalleryActions actions = drawGallery(app, gallery, model, ImGui::GetFontSize() / theme::FONT_SIZE);
					if(!actions.favourite.empty()) library.setFavourite(actions.favourite, !library.state(actions.favourite).favourite);
					if(actions.settings) openSettingsPage(app, SECTION_LIBRARY);
					if(actions.chooseFolder) app.requests.chooseLibrary = true;
					if(actions.rescan) app.requests.rescanLibrary = true;
					if(!actions.start.empty()) wanted = actions.start;
				}
				else if(app.setupOpen && !app.guideOpen && !app.settingsPageOpen)
				{
					SetupModel model;
					model.biosPath = app.biosPath;
					model.biosName = app.biosName;
					model.biosNote = app.biosNote;
					model.biosArea = app.biosArea;
					model.folders = library.folders;
					model.discsFound = (int)library.discs().size();
					model.scanning = library.scanning();
					model.discPath = app.discPath;
					model.padConnected = app.pads[0] || app.pads[1];
					const SetupActions actions = drawSetup(app, setup, model, ImGui::GetFontSize() / theme::FONT_SIZE);
					if(actions.chooseBios) app.requests.openBios = true;
					if(actions.chooseFolder) app.requests.chooseLibrary = true;
					if(actions.chooseDisc) app.requests.openDisc = true;
					if(actions.settings) openSettingsPage(app, SECTION_BIOS);
					if(actions.openLibrary) app.setupOpen = false;
					if(actions.playDisc) wanted = app.discPath;
				}
				drawUserLayer(app);
				barStrip = gameBarHeight(app);
#if CHEVOZ_DEV_LAYER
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
					closeGame(app, library, pictures, presenter, frame, playing);
					app.requests.stop = false;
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
					if(SDL_SetWindowFullscreen(window, !app.present.fullscreen))
					{
						app.present.fullscreen = !app.present.fullscreen;
						// Alt+Enter and the menu change the setting as well: applySettings runs again when a game starts
						// or closes, and it would take the window out of full screen.
						if(app.settings.getBool(KEY_FULLSCREEN, false) != app.present.fullscreen)
						{
							app.settings.setBool(KEY_FULLSCREEN, app.present.fullscreen, app.settings.gameOverrides(KEY_FULLSCREEN));
							app.requests.saveSettings = true;
						}
					}
					app.requests.toggleFullscreen = false;
				}
				if(app.present.vsync != vsync)
				{
					vsync = app.present.vsync;
					SDL_SetGPUSwapchainParameters(device, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode(device, window, vsync));
				}

				ImDrawData* draw = ImGui::GetDrawData();
#if CHEVOZ_DEV_LAYER
				loseGpuProbe(options, watch, uiFrame, "start");
#endif
				// A lost device (#293). SDL 3.4.20 draws on with what it could not make: its uniform push and blit
				// dereference the uniform buffer its pool could not create (D3D12_INTERNAL_PushUniformData: the Sandbox's
				// crash at the first present), and Dear ImGui's SDL_GPU backend copies into a transfer buffer it could
				// not create (ImGui_ImplSDLGPU3_UpdateTexture). SDL won't change that: a lost device "is not intended to
				// be recoverable" (libsdl-org/SDL#16260, closed). So the device is asked (GpuWatch) once the frame has a
				// command buffer and again before it draws, and nothing reaches SDL's drawing on a lost one. Besides, a
				// command buffer, a swapchain texture or a submit that fails is taken as the loss: these three fail only
				// on an error, a minimised or busy window gives no texture and true (SDL_gpu.h,
				// SDL_WaitAndAcquireGPUSwapchainTexture). A device lost before the first frame is done is replaced by a
				// software one (moveToWarp); a later loss ends the window, which says why.
				// The frame's GPU part: a lost device leaves it (break) with gpuLost set.
				do
				{
					SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device);
					if(!cmd)
					{
						gpuLost = true;
						gpuError = SDL_GetError();
						break;
					}
					if(watch.lost(gpuError))
					{
						gpuLost = true;
						SDL_CancelGPUCommandBuffer(cmd);
						break;
					}
					if(core.started() && core.takeFrame(frame)) presenter.upload(cmd, frame);   // a stopped run keeps its last frame
					pictures.upload(cmd);
					thumbs.flush(cmd);   // the States tab's thumbnails, before any render pass as the frame's
					SDL_GPUTexture* swapchain = nullptr;
					Uint32 width = 0, height = 0;
					if(!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &swapchain, &width, &height))
					{
						gpuLost = true;
						gpuError = SDL_GetError();
						SDL_CancelGPUCommandBuffer(cmd);
						break;
					}
#if CHEVOZ_DEV_LAYER
					loseGpuProbe(options, watch, uiFrame, "draw");
#endif
					if(watch.lost(gpuError)) gpuLost = true;
					else if(swapchain && draw->DisplaySize.x > 0.0f && draw->DisplaySize.y > 0.0f)
					{
						// //? A device lost after the question and before SDL's own calls below still crashes inside SDL
						// (forced with --lose-gpu <n>:late); SDL won't guard it (libsdl-org/SDL#16260).
#if CHEVOZ_DEV_LAYER
						loseGpuProbe(options, watch, uiFrame, "late");
#endif
						// The frame first, under the interface. The GPU scales the frame composed, by it (#383) or by the machine: the
						// frame hash is taken before it (docs/decisions.md, #88). In a window the picture starts below
						// the in-game bar's strip; the swapchain is in pixels, the strip in the window's units.
						const int top = (int)(barStrip * (float)height / draw->DisplaySize.y + 0.5f);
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
					// Submitted even when the device was found lost: a command buffer with a swapchain texture can't be
					// cancelled (SDL_gpu.h, SDL_CancelGPUCommandBuffer).
					// The first frame's submit is waited for (#293): a device lost by its end is still "at the start".
					SDL_GPUFence* fence = nullptr;
					const bool submitted = firstFramePending ? (fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd)) != nullptr
						: SDL_SubmitGPUCommandBuffer(cmd);
					if(!submitted && !gpuLost)
					{
						gpuLost = true;
						gpuError = SDL_GetError();
					}
					if(fence)
					{
						if(!SDL_WaitForGPUFences(device, true, &fence, 1) && !gpuLost)
						{
							gpuLost = true;
							gpuError = SDL_GetError();
						}
						SDL_ReleaseGPUFence(device, fence);
						if(!gpuLost && watch.lost(gpuError)) gpuLost = true;
					}
				} while(false);
				if(gpuLost && firstFramePending && warpFallback && !onWarp && moveToWarp())
				{
					gpuLost = false;
					gpuError.clear();
					continue;   // the next frame, on the new device
				}
				if(gpuLost) break;
				firstFramePending = false;
			}
			if(gpuLost)
			{
				stopGpu();   // the game goes on behind the message below, on the processor
				if(gpuError.empty()) gpuError = "SDL gave no error";
				reportFailure("the GPU device was lost: " + gpuError);
				endedBy = "the GPU device lost";
				exitCode = EXIT_GPU_FAILED;
			}

			core.stop();
			core.takeLast(frame);
			closeGpu();
			endPlay(playing, library, &pictures, frame);
			if(device) SDL_WaitForGPUIdle(device);   // none when the software device couldn't be made (#293)
			thumbs.clear();
			app.thumbs = nullptr;
			for(SDL_Gamepad*& pad : app.pads) if(pad) { SDL_CloseGamepad(pad); pad = nullptr; }
			app.core = nullptr;
			app.library = nullptr;
			app.covers = nullptr;
#if CHEVOZ_DEV_LAYER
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
		if(!app.settings.path().empty()) app.settings.save();
		if(playback) SDL_CloseAudioDevice(playback);

		ImGui_ImplSDL3_Shutdown();
		// Not up when a lost device's replacement couldn't take the window (#293, moveToWarp).
		if(ImGui::GetIO().BackendRendererUserData) ImGui_ImplSDLGPU3_Shutdown();
		ImGui::DestroyContext();
		if(sound) SDL_DestroyAudioStream(sound);
		if(device)
		{
			SDL_ReleaseWindowFromGPUDevice(device, window);
			watch.release();
			SDL_DestroyGPUDevice(device);
		}
		SDL_DestroyWindow(window);
		SDL_SetLogOutputFunction(SDL_GetDefaultLogOutputFunction(), nullptr);
		alerts.reset();     // the notes still due are the log's too
		app.log.close();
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
	std::string endState, saveState, loadState, sciPortSpec;
	std::string filesGiven;   // --files
	saturn::debug::SciPort sciPort;   // --sci-port (#348): it outlives every run of the core
	for(int i = 1; i < argc; i++)
	{
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
		if(arg == "--bios" && hasValue) app.biosPath = argv[++i];
		else if(arg == "--disc" && hasValue) discs.push_back(argv[++i]);
		else if(arg == "--frames" && hasValue) options.frames = std::atoll(argv[++i]);
		else if(arg == "--frame-hashes" && hasValue) hashes.push_back(argv[++i]);
		else if(arg == "--end-state" && hasValue) endState = argv[++i];
		else if(arg == "--save-state" && hasValue) saveState = argv[++i];
		else if(arg == "--load-state" && hasValue) loadState = argv[++i];
		else if(arg == "--library" && hasValue) options.libraries.push_back(argv[++i]);
		else if(arg == "--data" && hasValue) options.data = argv[++i];
		else if(arg == "--rate-log") options.rateLog = true;
		else if(arg == "--sci-port" && hasValue) sciPortSpec = argv[++i];
		else if(arg == "--record" && hasValue) options.record = argv[++i];
		else if(arg == "--replay" && hasValue) options.replayInput = argv[++i];
		else if(arg == "--gpu-adapter" && hasValue)
		{
			options.gpuAdapter = argv[++i];
			if(options.gpuAdapter != "auto" && options.gpuAdapter != "hardware" && options.gpuAdapter != "warp") { usage(argv[0]); return 2; }
		}
#if CHEVOZ_DEV_LAYER
		else if(arg == "--pad-script" && hasValue) options.padScript = argv[++i];
		else if(arg == "--lose-gpu" && hasValue)
		{
			const std::string value = argv[++i];
			const size_t colon = value.find(':');
			options.loseGpuAt = std::atoll(value.substr(0, colon).c_str());
			options.loseGpuWhen = colon == std::string::npos ? std::string() : value.substr(colon + 1);
			if(options.loseGpuAt <= 0 || (options.loseGpuWhen != "start" && options.loseGpuWhen != "draw" && options.loseGpuWhen != "late" && options.loseGpuWhen != "create")) { usage(argv[0]); return 2; }
		}
#endif
		else if(std::string error; saturn::takeAlertOption(argc, argv, i, options.alerts, error))
		{
			if(!error.empty()) { std::fprintf(stderr, "chevoz: %s\n", error.c_str()); return 2; }
		}
		else if(arg == "--files" && hasValue) filesGiven = argv[++i];
		else if(arg == "--mcp")
		{
			options.mcp = saturn::mcpTakeStdout();
			if(!options.mcp) { std::fprintf(stderr, "chevoz: --mcp: stdout can't be taken\n"); return 2; }
		}
		else if(arg == "--dev")
		{
#if CHEVOZ_DEV_LAYER
			app.devVisible = true;
#else
			std::fprintf(stderr, "chevoz: built without the development layer\n");
			return 2;
#endif
		}
		else { usage(argv[0]); return 2; }
	}
	if(!filesGiven.empty() && !options.mcp) { usage(argv[0]); return 2; }
	if(options.mcp && !saturn::mcpFilesFolder(saturn::pathFromUtf8(filesGiven), options.files))
	{
		std::fprintf(stderr, "chevoz: --files %s: no such folder\n", filesGiven.c_str());
		return 2;
	}
	if(!sciPortSpec.empty())
	{
		std::string error;
		if(!sciPort.listen(sciPortSpec, error)) { std::fprintf(stderr, "chevoz: --sci-port %s\n", error.c_str()); return 2; }
		options.sciPort = &sciPort;
		for(int i = 0; i < 2; i++)
			if(sciPort.listening(i)) std::fprintf(stderr, "SCI: %s listening on 127.0.0.1:%u\n", i ? "slave" : "master", sciPort.port(i));
	}
	if(!hashes.empty() || options.frames > 0 || !endState.empty())
	{
		if(hashes.empty() || options.frames <= 0) { usage(argv[0]); return 2; }
		// With discs, no window, a --frame-hashes each. Without one, the game the gallery starts is the one hashed
		// (#90): one --frame-hashes and no --end-state or state.
		if(!discs.empty())
		{
			if(hashes.size() != discs.size() || app.biosPath.empty()) { usage(argv[0]); return 2; }
			// A state is one disc's: with several, which one it would be isn't said.
			if(discs.size() > 1 && (!saveState.empty() || !loadState.empty())) { usage(argv[0]); return 2; }
			// A recording is one disc's too (#261).
			if(discs.size() > 1 && (!options.record.empty() || !options.replayInput.empty())) { usage(argv[0]); return 2; }
			long long saveFrame = 0;
			std::string savePath;
			if(!saveState.empty())
			{
				const size_t colon = saveState.find(':');   // the first: the path after it may have a drive letter's
				saveFrame = colon == std::string::npos ? 0 : std::atoll(saveState.substr(0, colon).c_str());
				savePath = colon == std::string::npos ? std::string() : saveState.substr(colon + 1);
				if(saveFrame <= 0 || savePath.empty()) { usage(argv[0]); return 2; }
			}
			if(!options.data.empty() && !app.settings.load(options.data))
			{
				std::fprintf(stderr, "chevoz: --data: can't read %s\n", app.settings.path().c_str());
				return 2;
			}
			return runHashes(app, discs, options.frames, hashes, endState, saveFrame, savePath, loadState, options);
		}
		if(hashes.size() > 1 || !endState.empty() || !saveState.empty() || !loadState.empty()) { usage(argv[0]); return 2; }
		options.hashes = hashes[0];
	}
	if(discs.size() > 1) { usage(argv[0]); return 2; }
	if(!discs.empty()) app.discPath = discs[0];
	// A state to start the window's first game from; a capped run took its own above.
	if(hashes.empty()) options.loadState = loadState;
	return runWindow(app, options);
}
