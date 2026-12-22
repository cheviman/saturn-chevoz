/**
 *    Name:         ui_dev.h
 *    Description:  chevoz's development layer (#88's start of #92): built only with CHEVOZ_DEV_LAYER, drawn on top
 *                  of the user layer, never the other way round.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     22-12-2026 (#137: the set up screen), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/app.h"

namespace saturn
{
namespace app
{
	// The development layer's panels for this ImGui frame, when app.devVisible.
	void drawDevLayer(App& app);
	// Whether the video viewers' window (#262) is shown, for the in-game bar's button.
	bool& videoViewersShown();
}
}
