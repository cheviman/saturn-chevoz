/**
 *    Name:         ui_user.h
 *    Description:  chevoz's user layer (#261): the menu bar, the start screen while no disc runs, and the notice.
 *                  The gallery (#263) and the player's menus (#264) grow from here.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/app.h"

namespace saturn
{
namespace app
{
	// Draws the user layer for this ImGui frame. Never draws anything of the development layer: a build without
	// CHEVOZ_DEV_LAYER has only this.
	void drawUserLayer(App& app);
	// Opens the pause guide and pauses the game, or closes it and resumes the game if it ran when it opened.
	void toggleGuide(App& app);
}
}
