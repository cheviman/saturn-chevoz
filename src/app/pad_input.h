/**
 *    Name:         pad_input.h
 *    Description:  The SATURN pad's bytes from a host gamepad or the keyboard, through a mapping per device (#264):
 *                  SDL3's gamepad database names the host's buttons, settings.ini keeps each device's choices.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/core_thread.h"
#include "app/settings.h"

#include <SDL3/SDL.h>

#include <string>

namespace saturn
{
namespace app
{
	// The digital pad's thirteen buttons (ST-169-R1 table 3.10), in the order the Controllers tab lists them.
	enum SaturnButton { SB_UP, SB_DOWN, SB_LEFT, SB_RIGHT, SB_START, SB_A, SB_B, SB_C, SB_X, SB_Y, SB_Z, SB_L, SB_R, SB_COUNT };
	// Their names as the tab shows them ("Up", "A", "L"...) and as settings.ini's keys say them ("up", "a", "l"...).
	extern const char* const SATURN_BUTTON_LABELS[SB_COUNT];
	extern const char* const SATURN_BUTTON_KEYS[SB_COUNT];

	// One host input: a gamepad button, or an axis pushed past PAD_AXIS_PRESSED in one direction (a trigger is an
	// axis that only goes positive). Both -1: unbound.
	struct PadBinding
	{
		int button = -1;   // an SDL_GamepadButton
		int axis = -1;     // an SDL_GamepadAxis
		int sign = 0;      // +1 or -1 for an axis
		bool operator==(const PadBinding& o) const { return button == o.button && axis == o.axis && sign == o.sign; }
	};

	struct PadMap
	{
		PadBinding bind[SB_COUNT];
	};

	// The map #261 had fixed: the D-pad, Start, South A, East B, right shoulder C, West X, North Y, left shoulder Z,
	// the triggers L and R. The left stick always moves the directions too, whatever the map (PAD_STICK_DEADZONE).
	PadMap defaultPadMap();

	// SDL's own names, as its gamepad database writes them: a button "a", "dpup", "leftshoulder"; an axis with its
	// direction "+lefttrigger", "-leftx". An unbound input is "none". parseBinding reads the same text back.
	std::string bindingName(const PadBinding& b);
	bool parseBinding(const std::string& text, PadBinding& b);

	// A device's key in settings.ini: its GUID as SDL_GUIDToString writes it (the same pad model on every machine
	// and port has the same GUID, so a mapping follows the pad, not the socket).
	// The map from settings: "pad.<guid>.<button key>" = bindingName; a key that is missing or unreadable keeps the
	// default's binding. Kept in the global section: a pad's mapping is the pad's, not a game's.
	std::string padGuid(SDL_Gamepad* pad);   // "" for none
	PadMap loadPadMap(const Settings& settings, const std::string& guid);
	void savePadBinding(Settings& settings, const std::string& guid, int saturnButton, const PadBinding& binding);
	// Removes every "pad.<guid>." key: the device goes back to the default map.
	void resetPadMap(Settings& settings, const std::string& guid);

	// The pad's bytes from `gamepad` through `map` when it is not null, else from the keyboard's fixed keys.
	PadBytes readPad(SDL_Gamepad* gamepad, const PadMap& map);
}
}
