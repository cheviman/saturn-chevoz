/**
 *    Name:         pad_input.cpp
 *    Description:  The SATURN pad's two bytes from the player's gamepad or keyboard, for saturn's window (#261). The
 *                  mapping per device and its menu are #264's; this is the default.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/pad_input.h"

#include <SDL3/SDL.h>

// ST-169-R1 table 3.10
#define PAD_RIGHT 0x80
// ST-169-R1 table 3.10
#define PAD_LEFT 0x40
// ST-169-R1 table 3.10
#define PAD_DOWN 0x20
// ST-169-R1 table 3.10
#define PAD_UP 0x10
// ST-169-R1 table 3.10
#define PAD_START 0x08
// ST-169-R1 table 3.10
#define PAD_A 0x04
// ST-169-R1 table 3.10
#define PAD_C 0x02
// ST-169-R1 table 3.10
#define PAD_B 0x01
// ST-169-R1 table 3.10
#define PAD_R 0x80
// ST-169-R1 table 3.10
#define PAD_X 0x40
// ST-169-R1 table 3.10
#define PAD_Y 0x20
// ST-169-R1 table 3.10
#define PAD_Z 0x10
// ST-169-R1 table 3.10
#define PAD_L 0x08

// About a quarter of SDL's 32767 throw, past a worn stick's rest.
#define STICK_DEADZONE 8000
// Half of a trigger's 0..32767 range.
#define TRIGGER_PRESSED 16384

namespace saturn
{
namespace app
{
	PadBytes readPad(SDL_Gamepad* gamepad)
	{
		PadBytes pad;

		if (gamepad)
		{
			// D-pad buttons or left stick beyond the deadzone give the directions.
			int x = SDL_GetGamepadAxis(gamepad, SDL_GAMEPAD_AXIS_LEFTX);
			int y = SDL_GetGamepadAxis(gamepad, SDL_GAMEPAD_AXIS_LEFTY);

			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || x > STICK_DEADZONE)
				pad.first &= ~PAD_RIGHT;
			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || x < -STICK_DEADZONE)
				pad.first &= ~PAD_LEFT;
			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || y > STICK_DEADZONE)
				pad.first &= ~PAD_DOWN;
			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_DPAD_UP) || y < -STICK_DEADZONE)
				pad.first &= ~PAD_UP;

			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_START))
				pad.first &= ~PAD_START;
			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_SOUTH))
				pad.first &= ~PAD_A;
			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_EAST))
				pad.first &= ~PAD_B;
			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER))
				pad.first &= ~PAD_C;

			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_WEST))
				pad.second &= ~PAD_X;
			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_NORTH))
				pad.second &= ~PAD_Y;
			if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))
				pad.second &= ~PAD_Z;

			if (SDL_GetGamepadAxis(gamepad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > TRIGGER_PRESSED)
				pad.second &= ~PAD_L;
			if (SDL_GetGamepadAxis(gamepad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > TRIGGER_PRESSED)
				pad.second &= ~PAD_R;
		}
		else
		{
			// SDL_GetKeyboardState returns a bool per scancode, not a bit mask.
			const bool* keys = SDL_GetKeyboardState(nullptr);

			if (keys[SDL_SCANCODE_RIGHT])
				pad.first &= ~PAD_RIGHT;
			if (keys[SDL_SCANCODE_LEFT])
				pad.first &= ~PAD_LEFT;
			if (keys[SDL_SCANCODE_DOWN])
				pad.first &= ~PAD_DOWN;
			if (keys[SDL_SCANCODE_UP])
				pad.first &= ~PAD_UP;

			if (keys[SDL_SCANCODE_RETURN])
				pad.first &= ~PAD_START;
			if (keys[SDL_SCANCODE_Z])
				pad.first &= ~PAD_A;
			if (keys[SDL_SCANCODE_C])
				pad.first &= ~PAD_C;
			if (keys[SDL_SCANCODE_X])
				pad.first &= ~PAD_B;

			if (keys[SDL_SCANCODE_A])
				pad.second &= ~PAD_X;
			if (keys[SDL_SCANCODE_S])
				pad.second &= ~PAD_Y;
			if (keys[SDL_SCANCODE_D])
				pad.second &= ~PAD_Z;

			if (keys[SDL_SCANCODE_Q])
				pad.second &= ~PAD_L;
			if (keys[SDL_SCANCODE_W])
				pad.second &= ~PAD_R;
		}

		return pad;
	}
}
}
