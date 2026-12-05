/**
 *    Name:         ui_dev.h
 *    Description:  chevoz's development layer (#261's start of #266): built only with CHEVOZ_DEV_LAYER, drawn on top
 *                  of the user layer, never the other way round.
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
	// The "Development" menu, drawn inside the user layer's menu bar (between BeginMainMenuBar and its End).
	void drawDevMenu(App& app);
	// The development layer's panels for this ImGui frame, when app.devVisible.
	void drawDevLayer(App& app);
}
}
