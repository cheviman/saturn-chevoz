/**
 *    Name:         pad_input.h
 *    Description:  The SATURN pad's two bytes from the player's gamepad or keyboard, for saturn's window (#261). The
 *                  mapping per device and its menu are #264's; this is the default.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/core_thread.h"

#include <SDL3/SDL.h>

namespace saturn
{
namespace app
{
	// The pad's bytes from `gamepad` (SDL3's positional buttons) when it is not null, else from the keyboard.
	PadBytes readPad(SDL_Gamepad* gamepad);
}
}
