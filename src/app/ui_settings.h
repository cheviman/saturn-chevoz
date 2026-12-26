/**
 *    Name:         ui_settings.h
 *    Description:  chevoz's Settings page (#91): the whole window, a side bar of sections and their rows, as the
 *                  design's "Settings · Video" and "Settings · Controllers" (local/ui.pen) draw it.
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
	// The side bar's sections, in the design's order; Expansion (the cartridge slot) is Sebas's, 29-11-2026: "para
	// bios, controles, expansion, directorios de trabajo".
	enum SettingsSection
	{
		SECTION_VIDEO, SECTION_AUDIO, SECTION_CONTROLLERS, SECTION_STATES, SECTION_BACKUP, SECTION_BIOS,
		SECTION_EXPANSION, SECTION_SAROO, SECTION_LIBRARY, SECTION_LOG, SECTION_COUNT
	};

	// Opens the page on `section` over whatever is showing (the start screen, the pause guide); the game stays as
	// it was (paused under the guide). Closing it shows what was under it again.
	void openSettingsPage(App& app, int section);
	void closeSettingsPage(App& app);
	// Draws the page when it is open; B on the pad or Esc closes it (Esc through main.cpp's key handling).
	void drawSettingsPage(App& app);
	// The Controllers section waiting for a press (app.padCapture): `event` of the port's pad, a button or an axis
	// past half its throw, becomes the binding; Back cancels. True when the event was the binding's, so the interface
	// doesn't take it too.
	bool captureBinding(App& app, const SDL_Event& event);
}
}
