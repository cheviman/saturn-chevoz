/**
 *    Name:         ui_user.h
 *    Description:  chevoz's user layer (#88): the in-game bar, the starting state, the pause guide and the notice.
 *                  The gallery (#90) and the player's menus (#91) grow from here.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/app.h"

#include <string>

namespace saturn
{
namespace app
{
	// Draws the user layer for this ImGui frame. Never draws anything of the development layer: a build without
	// CHEVOZ_DEV_LAYER has only this.
	void drawUserLayer(App& app);
	// The strip a window keeps above the picture for the in-game bar, in ImGui's units (the window's own): the bar's
	// height while a game runs in a window, 0 in full screen, where the bar floats, and with no game.
	float gameBarHeight(const App& app);
	// Opens the pause guide and pauses the game, or closes it and resumes the game if it ran when it opened.
	void toggleGuide(App& app);
	// The pause guide's words (local/ui.pen, "Pause guide (full screen)", #137). The head's line: the frame with its
	// thousands, and the time this game was played when it is known (`playedSeconds` >= 0).
	std::string pausedLine(int64_t frame, int64_t playedSeconds);
	// A slot's time, local: "Today 21:40", "Yesterday 22:15", else "2026-12-01 10:00".
	std::string slotDateText(int64_t when, int64_t now);
}
}
