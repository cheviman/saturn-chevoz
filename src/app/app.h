/**
 *    Name:         app.h
 *    Description:  What saturn's window shares between its main loop and its interface layers (#261): the running
 *                  machine, the presentation settings and the requests the menus make of the main loop.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/core_thread.h"

#include <SDL3/SDL.h>

#include <string>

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
	// CPU before the GPU takes it (#261).
	struct Presentation
	{
		// The picture reaches the window's edges (Sebas, 29-11-2026: "no dejes margen de la pantalla con el output"):
		// the window keeps 4:3 while a game runs, the in-game bar floats over the picture, and whole multiples are
		// an option, not the default, since they leave a border.
		bool integerScale = false;   // whole multiples of the frame's size only
		bool stretch = false;        // fill the whole target, 4:3 or not (a 16:9 screen in full screen)
		bool linearFilter = false;   // false: nearest
		bool fullscreen = false;
		bool vsync = true;
	};

	// What a menu asks of the main loop, done there after the interface is drawn: the file dialogs and the
	// window belong to the main thread (macOS wants them there).
	struct Requests
	{
		bool openDisc = false;
		bool openBios = false;
		bool quit = false;
		bool toggleFullscreen = false;
		bool stop = false;           // end the run and go back to the start screen or the gallery
		bool chooseLibrary = false;  // the start screen's "choose a library folder" (#263)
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
		bool devVisible = false;     // the development layer's panels (--dev, or its menu)
		// The pause guide (ui_user.cpp): Home on the pad or Esc opens and closes it over the paused game, as a
		// console's guide button does (Sebas, 29-11-2026: "como tenia la 360 cuando apretabas el boton del home").
		bool guideOpen = false;
		bool guideResumes = false;   // the game ran when the guide opened, so closing it resumes
		int guideTab = 0;
		bool menuBarVisible = true;  // the start screen's menu bar; in a game the bar floats and hides (ui_user.cpp)
		// The gallery (#263) is the first screen once a library folder is chosen: main.cpp draws it, and the user
		// layer then draws neither the start screen nor its menu bar (the gallery's top bar has their place).
		bool galleryShown = false;
	};
}
}
