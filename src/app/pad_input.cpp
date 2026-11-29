/**
 *    Name:         pad_input.cpp
 *    Description:  The SATURN pad's two bytes from the player's gamepad or keyboard, for saturn's window (#261). The
 *                  mapping per device and its menu are #264's; this is the default.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/pad_input.h"

#include <SDL3/SDL.h>

#include <cstring>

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
#define PAD_STICK_DEADZONE 8000
// Half of a trigger's 0..32767 range.
#define PAD_AXIS_PRESSED 16384

namespace saturn
{
namespace app
{
	const char* const SATURN_BUTTON_LABELS[SB_COUNT] =
	{
		"Up", "Down", "Left", "Right", "Start", "A", "B", "C", "X", "Y", "Z", "L", "R"
	};

	const char* const SATURN_BUTTON_KEYS[SB_COUNT] =
	{
		"up", "down", "left", "right", "start", "a", "b", "c", "x", "y", "z", "l", "r"
	};

	// The bit to clear and which byte holds it for each button.
	struct PadBit
	{
		int byte;
		int bit;
	};

	static const PadBit PAD_BITS[SB_COUNT] =
	{
		{ 0, PAD_UP },
		{ 0, PAD_DOWN },
		{ 0, PAD_LEFT },
		{ 0, PAD_RIGHT },
		{ 0, PAD_START },
		{ 0, PAD_A },
		{ 0, PAD_B },
		{ 0, PAD_C },
		{ 1, PAD_X },
		{ 1, PAD_Y },
		{ 1, PAD_Z },
		{ 1, PAD_L },
		{ 1, PAD_R }
	};

	PadMap defaultPadMap()
	{
		PadMap m;
		m.bind[SB_UP].button = SDL_GAMEPAD_BUTTON_DPAD_UP;
		m.bind[SB_DOWN].button = SDL_GAMEPAD_BUTTON_DPAD_DOWN;
		m.bind[SB_LEFT].button = SDL_GAMEPAD_BUTTON_DPAD_LEFT;
		m.bind[SB_RIGHT].button = SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
		m.bind[SB_START].button = SDL_GAMEPAD_BUTTON_START;
		m.bind[SB_A].button = SDL_GAMEPAD_BUTTON_SOUTH;
		m.bind[SB_B].button = SDL_GAMEPAD_BUTTON_EAST;
		m.bind[SB_C].button = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
		m.bind[SB_X].button = SDL_GAMEPAD_BUTTON_WEST;
		m.bind[SB_Y].button = SDL_GAMEPAD_BUTTON_NORTH;
		m.bind[SB_Z].button = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
		m.bind[SB_L].axis = SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
		m.bind[SB_L].sign = 1;
		m.bind[SB_R].axis = SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
		m.bind[SB_R].sign = 1;
		return m;
	}

	std::string bindingName(const PadBinding& b)
	{
		if (b.button >= 0)
		{
			const char* name = SDL_GetGamepadStringForButton((SDL_GamepadButton)b.button);
			return name ? name : "none";
		}
		if (b.axis >= 0)
		{
			const char* name = SDL_GetGamepadStringForAxis((SDL_GamepadAxis)b.axis);
			if (!name) return "none";
			return std::string(b.sign < 0 ? "-" : "+") + name;
		}
		return "none";
	}

	bool parseBinding(const std::string& text, PadBinding& b)
	{
		if (text == "none")
		{
			b = PadBinding();
			return true;
		}

		int sign = 0;
		std::string rest = text;
		if (!text.empty() && (text[0] == '+' || text[0] == '-'))
		{
			sign = (text[0] == '-') ? -1 : 1;
			rest = text.substr(1);
		}

		if (sign != 0)
		{
			SDL_GamepadAxis axis = SDL_GetGamepadAxisFromString(rest.c_str());
			if (axis != SDL_GAMEPAD_AXIS_INVALID)
			{
				b = PadBinding();
				b.axis = (int)axis;
				b.sign = sign;
				return true;
			}
			return false;
		}

		SDL_GamepadButton button = SDL_GetGamepadButtonFromString(text.c_str());
		if (button != SDL_GAMEPAD_BUTTON_INVALID)
		{
			b = PadBinding();
			b.button = (int)button;
			return true;
		}
		return false;
	}

	// 32 hex digits and the terminator (SDL_GUIDToString's size).
	constexpr int PAD_GUID_CHARS = 33;

	std::string padGuid(SDL_Gamepad* pad)
	{
		if(!pad) return "";
		char text[PAD_GUID_CHARS];
		SDL_GUIDToString(SDL_GetGamepadGUIDForID(SDL_GetGamepadID(pad)), text, sizeof text);
		return text;
	}

	PadMap loadPadMap(const Settings& settings, const std::string& guid)
	{
		PadMap m = defaultPadMap();
		for (int i = 0; i < SB_COUNT; i++)
		{
			const std::string value = settings.get("pad." + guid + "." + SATURN_BUTTON_KEYS[i], "");
			if (!value.empty())
			{
				PadBinding b;
				if (parseBinding(value, b))
					m.bind[i] = b;
			}
		}
		return m;
	}

	void savePadBinding(Settings& settings, const std::string& guid, int saturnButton, const PadBinding& binding)
	{
		settings.set("pad." + guid + "." + SATURN_BUTTON_KEYS[saturnButton], bindingName(binding), false);
	}

	void resetPadMap(Settings& settings, const std::string& guid)
	{
		settings.removeGlobalPrefix("pad." + guid + ".");
	}

	PadBytes readPad(SDL_Gamepad* gamepad, const PadMap& map)
	{
		PadBytes pad;

		if (gamepad)
		{
			const int x = SDL_GetGamepadAxis(gamepad, SDL_GAMEPAD_AXIS_LEFTX);
			const int y = SDL_GetGamepadAxis(gamepad, SDL_GAMEPAD_AXIS_LEFTY);

			for (int i = 0; i < SB_COUNT; i++)
			{
				const PadBinding& b = map.bind[i];
				bool pressed = false;

				if (b.button >= 0)
					pressed = SDL_GetGamepadButton(gamepad, (SDL_GamepadButton)b.button);
				else if (b.axis >= 0)
					pressed = b.sign * SDL_GetGamepadAxis(gamepad, (SDL_GamepadAxis)b.axis) > PAD_AXIS_PRESSED;

				// The left stick moves the directions whatever the map.
				if (!pressed)
				{
					if (i == SB_RIGHT && x > PAD_STICK_DEADZONE) pressed = true;
					if (i == SB_LEFT && x < -PAD_STICK_DEADZONE) pressed = true;
					if (i == SB_DOWN && y > PAD_STICK_DEADZONE) pressed = true;
					if (i == SB_UP && y < -PAD_STICK_DEADZONE) pressed = true;
				}

				if (pressed)
				{
					if (PAD_BITS[i].byte == 0)
						pad.first &= ~PAD_BITS[i].bit;
					else
						pad.second &= ~PAD_BITS[i].bit;
				}
			}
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
