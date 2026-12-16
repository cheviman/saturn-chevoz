/**
 *    Name:         pad_input.h
 *    Description:  A port's controller from a host gamepad or the keyboard, through a mapping per device (#264):
 *                  SDL3's gamepad database names the host's buttons, settings.ini keeps each device's choices. The
 *                  device is a SATURN pad, a 3D Control Pad or an Arcade Racer, as its settings choose (#684).
 *    Version:      0.3.0
 *    Created:      29-11-2026
 *    Modified:     16-12-2026 (0.3.0: the 3D pad and the Arcade Racer, and the mapping apart from SDL's devices, #684)
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/core_thread.h"
#include "app/settings.h"

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>

namespace saturn
{
struct Controller;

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

	// Two more bindings after the buttons (#684): the 3D pad's digital/analog switch, a button or an axis like the
	// buttons', and the Arcade Racer's wheel, an axis whose sign says which way is right.
	enum PadExtraBinding { PB_MODE = SB_COUNT, PB_WHEEL, PB_COUNT };
	// The names of every binding, buttons first: the tab's ("Analog switch", "Wheel") and settings.ini's ("mode", "wheel").
	const char* padBindingLabel(int binding);
	const char* padBindingKey(int binding);

	// The kinds a device can be (#684), PadKind's without "none": the tab's names and settings.ini's, which are
	// --input's ("pad", "pad3d", "wheel").
	constexpr int PAD_KINDS = 3;
	extern const PadKind PAD_KIND_LIST[PAD_KINDS];
	extern const char* const PAD_KIND_LABELS[PAD_KINDS];
	extern const char* const PAD_KIND_KEYS[PAD_KINDS];

	struct PadMap
	{
		PadKind kind = PAD_KIND_PAD;
		PadBinding bind[PB_COUNT];
	};

	// The map #261 had fixed: the D-pad, Start, South A, East B, right shoulder C, West X, North Y, left shoulder Z,
	// the triggers L and R. The left stick always moves the directions too, whatever the map (PAD_STICK_DEADZONE),
	// except where it is an axis of its own: the 3D pad's stick in analog mode, the wheel. A SATURN pad; the 3D pad's
	// switch is the left stick's press, the wheel the left stick's X.
	PadMap defaultPadMap();

	// SDL's own names, as its gamepad database writes them: a button "a", "dpup", "leftshoulder"; an axis with its
	// direction "+lefttrigger", "-leftx". An unbound input is "none". parseBinding reads the same text back.
	std::string bindingName(const PadBinding& b);
	bool parseBinding(const std::string& text, PadBinding& b);

	// A device's key in settings.ini: its GUID as SDL_GUIDToString writes it (the same pad model on every machine
	// and port has the same GUID, so a mapping follows the pad, not the socket).
	// The map from settings: "pad.<guid>.<binding key>" = bindingName, "pad.<guid>.kind" = a kind's key; a key that
	// is missing or unreadable keeps the default's. Kept in the global section: a pad's mapping is the pad's, not a
	// game's.
	std::string padGuid(SDL_Gamepad* pad);   // "" for none
	PadMap loadPadMap(const Settings& settings, const std::string& guid);
	void savePadBinding(Settings& settings, const std::string& guid, int binding, const PadBinding& bound);
	void savePadKind(Settings& settings, const std::string& guid, PadKind kind);
	// Removes every "pad.<guid>." key: the device goes back to the default map.
	void resetPadMap(Settings& settings, const std::string& guid);

	// A host gamepad at one moment, as SDL reads it: every button, and every axis (sticks -32768..32767, triggers
	// 0..32767). Apart from SDL's devices, so a test can give positions.
	struct HostPad
	{
		bool button[SDL_GAMEPAD_BUTTON_COUNT] = {};
		int16_t axis[SDL_GAMEPAD_AXIS_COUNT] = {};
	};
	HostPad readHostPad(SDL_Gamepad* gamepad);

	// What a port keeps from one read to the next: the 3D pad's mode, and whether its switch was down, so one press
	// changes the mode once.
	struct PadPortState
	{
		bool analog = true;
		bool switchDown = false;
	};

	// The port's controller from a host gamepad's positions through `map`.
	PadBytes mapPad(const HostPad& host, const PadMap& map, PadPortState& state);
	// The same from `gamepad` when it is not null, else a SATURN pad from the keyboard's fixed keys.
	PadBytes readPad(SDL_Gamepad* gamepad, const PadMap& map, PadPortState& state);
	// The same controller released: its kind, nothing pressed, its axes at rest.
	PadBytes releasedPad(const PadBytes& pad);

	// The bus's Controller from the window's: the kind as --input names it, the fields its format sends. Fields the
	// kind doesn't send keep their values.
	void toController(const PadBytes& pad, Controller& controller);
}
}
