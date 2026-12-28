/**
 *    Name:         ui_gallery.h
 *    Description:  chevoz's first screen once a library folder is chosen (#90): the games as a grid of cards, a
 *                  game's details beside it and the pad's hints below, as Sebas's pen.dev frame "Gallery"
 *                  (local/ui.pen). Driven by the pad alone (Dear ImGui's gamepad navigation, an on-screen keyboard
 *                  for the search) as well as by the mouse and the keyboard.
 *    Version:      0.1.2
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.1.2: reading the folders again, #368), 22-12-2026 (#137: the set up screen), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/app.h"
#include "app/library.h"

#include <imgui.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace saturn
{
namespace app
{
	enum GalleryTab { TAB_ALL, TAB_FAVOURITES, TAB_RECENT, TAB_TEST, GALLERY_TABS };

	// The gallery between frames.
	struct GalleryState
	{
		int tab = TAB_ALL;
		std::string search;
		bool keyboardOpen = false;       // the on-screen keyboard, over the grid
		bool focusGrid = true;           // put the pad's focus on the grid's first card on the next frame
		bool focusDetails = false;       // put it on the details' Play button
		bool inDetails = false;          // the pad's focus was on the details' buttons last frame (B goes back, not clear)
		// The card the details show, by its disc's path: the focused one, else the hovered one. By the path and not
		// by Disc::key(): two copies of one game (a .cue and a .chd of the same disc) have one key, and both cards
		// lit up when either was selected (Sebas, 30-11-2026: "cuando te parás en la anteúltima, marca la última").
		// What a game keeps (time played, favourite, picture) stays by its key, the copies share it.
		std::string selectedPath;
		std::string selectAfterScan;     // the card selected when a new scan was asked for, taken back once it ends (#368)
		int litCards = 0;                // the cards drawn with the accent's ring in the last frame: one, the test's check
		// Read by the pad script (main.cpp): what the grid shows this frame.
		int shown = 0;
		std::string focusedTitle;
	};

	// What the gallery reads each frame.
	struct GalleryModel
	{
		std::vector<Disc> discs;
		std::function<DiscState(const std::string&)> state;
		// The texture of a picture file and its size, ImTextureID_Invalid while it loads or when it can't.
		std::function<ImTextureID(const std::string&, ImVec2&)> picture;
		bool scanning = false;
		bool padConnected = false;
		int64_t now = 0;                 // seconds since 1970-01-01 UTC, for "last played"
	};

	// What the user asked of the gallery this frame; the main loop does it.
	struct GalleryActions
	{
		std::string start;               // a disc's path to start
		std::string favourite;           // a disc's key whose favourite mark flips
		bool chooseFolder = false;       // add a library folder (the folder dialog)
		bool rescan = false;             // read the folders and their pictures again (#368)
		bool settings = false;           // open the Settings page (ui_settings.h) on its Library section
	};

	// Draws the gallery over the main viewport's work area; not called while the Settings page covers it. `k` scales the design's points (ImGui's font size over theme::FONT_SIZE).
	GalleryActions drawGallery(App& app, GalleryState& state, const GalleryModel& model, float k);

	// The discs a tab shows for a search, in the order the grid shows them: by title, Recent by last played (the
	// most recent first, never played left out). Matches title, product number and file name, any case.
	std::vector<const Disc*> galleryView(const GalleryModel& model, int tab, const std::string& search);

	// The first screen of a run that can't show the gallery yet (#137): the BIOS, a folder of games and a single disc
	// as three steps. It stays while the player sets them, in any order, and only its own buttons leave it.
	struct SetupState
	{
		int target = -1;                 // the step the focus was last sent to (SetupTarget), -1 for none
	};

	enum SetupTarget { SETUP_BIOS, SETUP_GAMES, SETUP_GO };

	struct SetupModel
	{
		std::string biosPath, biosName, biosNote;   // the note: what is known of a dump games don't boot on
		char biosArea = 0;
		std::vector<std::string> folders;
		int discsFound = 0;
		bool scanning = false;
		std::string discPath;
		bool padConnected = false;
	};

	struct SetupActions
	{
		bool chooseBios = false, chooseFolder = false, chooseDisc = false;
		bool playDisc = false, openLibrary = false;
		bool settings = false;
	};

	// Whether the first screen has the window: never over a game; once open it stays until the caller closes it
	// (openLibrary); and it opens whenever there is no BIOS or no library folder, which the gallery needs.
	inline bool setupShown(bool open, bool running, bool bios, bool library) { return !running && (open || !bios || !library); }

	SetupActions drawSetup(App& app, SetupState& state, const SetupModel& model, float k);

	// "Today", "Yesterday", "3 days ago", the date for older, "Never".
	std::string lastPlayedText(int64_t when, int64_t now);
}
}
