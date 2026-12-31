/**
 *    Name:         app.h
 *    Description:  What chevoz's window shares between its main loop and its interface layers (#88): the running
 *                  machine, the presentation settings and the requests the menus make of the main loop.
 *    Version:      0.2.5
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.2.5: the pad in use, #371), 22-12-2026 (#137: the set up screen), 18-12-2026 (0.2.3: gpuAdapter, the adapter in use, #293), 16-12-2026 (0.2.2: each port's pad state, the 3D pad's mode, #260)
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/core_thread.h"
#include "app/log_file.h"
#include "app/pad_input.h"
#include "app/settings.h"
#include "app/state_slots.h"

#include <SDL3/SDL.h>

#include <string>
#include <vector>

struct ImFont;

namespace saturn
{
namespace app
{
	// The interface's fonts (ui_theme.cpp), each with Font Awesome 7 Free's solid glyphs merged in.
	struct Fonts
	{
		ImFont* ui = nullptr;        // Inter Regular
		ImFont* uiBold = nullptr;    // Inter SemiBold
		ImFont* mono = nullptr;      // JetBrains Mono Regular: frame numbers, product numbers, addresses
	};

	// How the frame reaches the screen. None of it touches the frame hash: the core's frame is composed on the
	// CPU before the GPU takes it (#88).
	// The picture's shape (Settings, Video: "Aspect"): a TV's 4:3, the frame's pixels square, or the whole window.
	enum Aspect { ASPECT_TV = 0, ASPECT_SQUARE = 1, ASPECT_STRETCH = 2 };

	struct Presentation
	{
		// The picture reaches the window's edges (Sebas, 29-11-2026: "no dejes margen de la pantalla con el output"):
		// in a window the in-game bar has its own strip and the window keeps 4:3 for the picture below it (Sebas,
		// 27-12-2026, of the bar floating over it: "la barra de play y pausa pisa contenido de la pantalla"); in full
		// screen the bar floats and hides. Whole multiples are an option, not the default, since they leave a border.
		bool integerScale = false;   // whole multiples of the frame's size only
		bool linearFilter = false;   // false: nearest
		bool fullscreen = false;
		bool vsync = true;
		int aspect = ASPECT_TV;
		int windowScale = 0;         // the window's size as a multiple of 320x240 points; 0 keeps the user's
		std::string gpuBackend;      // SDL_GPU's driver name ("direct3d12", "vulkan", "metal"); empty: SDL's choice
		// Windows (#293): "auto", the GPU, and Direct3D 12's software adapter (WARP) when the GPU's device is lost before
		// the window's first frame is done; "hardware", the GPU only; "warp", the software adapter only.
		std::string gpuAdapter = "auto";
		bool gpuDraws = false;       // the window's GPU puts the VDP2's picture together, not the processor (#383)
	};

	// What a menu asks of the main loop, done there after the interface is drawn: the file dialogs and the
	// window belong to the main thread (macOS wants them there).
	struct Requests
	{
		bool openDisc = false;
		bool openBios = false;
		std::string useBios;         // a BIOS of the Settings page's list to choose (its path); empty for none
		bool quit = false;
		bool toggleFullscreen = false;
		bool stop = false;           // end the run and go back to the first screen or the gallery
		bool chooseLibrary = false;  // choose a library folder (#90)
		bool rescanLibrary = false;  // the library's folders and their pictures read again (#368)
		bool openLogFolder = false;  // the system's file browser on the log's folder (#91)
		bool applyWindowSize = false;
		bool reopenAudio = false;    // the audio device or its latency changed
		bool saveSettings = false;   // a menu changed a setting: written at the end of the frame
	};

	// The sound as the player set it (Settings, Audio). The SCSP's samples are never touched: the volume is the
	// audio stream's gain, after the machine (the frame and the sound hash are the machine's, #88).
	struct AudioSettings
	{
		std::string device;          // the playback device's name; empty: the system's default
		int volume = 100;            // percent
		int latencyFrames = 3;       // frames of sound queued ahead (core_thread.cpp's CORE_AUDIO_FRAMES_AHEAD)
	};

	struct App
	{
		SDL_Window* window = nullptr;
		CoreThread* core = nullptr;
		Fonts fonts;
		Presentation present;
		Requests requests;
		std::string biosPath;        // the BIOS the user chose; the run starts once both are set
		std::string discPath;
		std::string notice;          // one line the user layer shows until dismissed (a load error, a failure)
		// From Play until the game's first frame with a picture (main.cpp): the user layer says the game is starting.
		bool starting = false;
		long long startingFrames = 0;   // the frames the machine ran since power-on, all of one colour so far
		bool devVisible = false;     // the development layer's panels (--dev, or its menu)
		// The pause guide (ui_user.cpp): Home on the pad or Esc opens and closes it over the paused game, as a
		// console's guide button does (Sebas, 29-11-2026: "como tenia la 360 cuando apretabas el boton del home").
		bool guideOpen = false;
		bool guideResumes = false;   // the game ran when the guide opened, so closing it resumes
		int guideTab = 0;
		// The screens' button marks (ui_hints.h, #371): the pad the player is using, none with the keyboard and mouse.
		SDL_Gamepad* hintPad = nullptr;
		std::string hintsShown;      // the marks the last screen drew, by name: the tests' check
		// The seconds the running game was played, this run's included, for the guide's head; -1 when not kept (a
		// disc that isn't the library's).
		int64_t playedSeconds = -1;
		// The first screen (ui_gallery.h's drawSetup, #137): open with no BIOS or no library folder, and until the
		// player leaves it. The gallery (#90) is the screen otherwise while no game runs. main.cpp draws both.
		bool setupOpen = false;
		bool galleryShown = false;

		// #91: the settings file, the log and the save states.
		Settings settings;
		LogFile log;
		AudioSettings audio;
		// The Settings page (ui_settings.cpp): the whole window over whatever shows, on one section.
		bool settingsPageOpen = false;
		bool settingsPageFocus = false;   // the pad's focus goes to the section's name (the page opens, or Left leaves its rows)
		bool settingsRowsFocus = false;   // the pad's focus goes to the section's first row (Right or A on its name)
		bool settingsInRows = false;      // the focus was on a row in the last frame
		bool settingsForGame = false;     // the page writes the running game's own values, not the global ones
		// The page's own folder list (#91), for a gamepad, which can't drive the system's file window: what it chooses
		// (BROWSE_NONE when closed) and the folder shown, "" for the list of drives.
		enum Browse { BROWSE_NONE = 0, BROWSE_BIOS = 1, BROWSE_LIBRARY = 2 };
		int browse = BROWSE_NONE;
		std::string browseFolder;
		int settingsSection = 0;          // a SettingsSection
		std::string biosName;           // what checkBios called the BIOS file, for the BIOS section
		char biosArea = 0;              // the console's area the BIOS gives ('J', 'U', 'E'; bios_check.h), for the region notice (#130)
		std::string biosNote;           // what bios_check.h knows of the dump when games don't boot on it, for the no-picture notice
		std::vector<StateSlot> slots;   // the States tab's slots, read again when slotsStale
		bool slotsStale = true;
		int slotSelected = 0;
		class TextureCache* thumbs = nullptr;
		std::string gpuInUse;           // the window's GPU device: its driver and adapter (#293), for Settings > Video
		// The gallery's library and its covers (#90), the window's: the Settings page's Library section changes them.
		class Library* library = nullptr;
		class Covers* covers = nullptr;
		std::string stateNotice;        // the last save or load's result, shown under the slots
		// Controllers (#91): the first two gamepads connected are ports 1 and 2, each read through its device's map.
		SDL_Gamepad* pads[2] = {nullptr, nullptr};
		PadMap padMaps[2];
		PadPortState padStates[2];      // the 3D pad's mode on each port (#260)
		int controllersPort = 0;        // the port the Controllers section shows
		int padCapture = -1;            // the binding (PadMap::bind's index) waiting for a press on that port's pad, -1 for none
	};
}
}
