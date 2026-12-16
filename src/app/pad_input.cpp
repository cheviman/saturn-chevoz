/**
 *    Name:         pad_input.cpp
 *    Description:  A port's controller from the player's gamepad or keyboard, for chevoz's window (#261): a SATURN
 *                  pad, a 3D Control Pad or an Arcade Racer (#684). The mapping per device and its menu are #264's.
 *    Version:      0.3.1
 *    Created:      29-11-2026
 *    Modified:     16-12-2026 (0.3.1: the 3D pad's facts from the console; 0.3.0: the 3D pad and the Arcade
 *                  Racer, the mapping apart from SDL's devices, #684)
 *    Author:       Sebastian Toyos
 */
#include "app/pad_input.h"
#include "system_bus/system_bus.h"

#include <SDL3/SDL.h>

#include <algorithm>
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

// SDL's stick axes run -32768..32767 (left and up negative, SDL_GetGamepadAxis), its triggers 0..32767.
#define HOST_STICK_MIN -32768
#define HOST_AXIS_MAX 32767
// A stick axis as an analog device's byte: the host's 65536 steps in 256, left and up 0, right and down 255, so the
// rest (0) is 80H. ST-169-R1 table 3.11 (p. 77): coords run (0,0) at top-left to (255,255) at bottom-right.
#define STICK_TO_BYTE_SHIFT 8
// A trigger's 0..32767 as 0..255: released 0, the whole throw 255.
#define TRIGGER_TO_BYTE_SHIFT 7
// The Arcade Racer's wheel byte: left 0, right 255, centre 127 (Arcade Racer bulletin, table 1, as the bus cites
// it), so 127 steps on the left and 128 on the right.
#define WHEEL_CENTRE 127
#define WHEEL_LEFT_STEPS 127
#define WHEEL_RIGHT_STEPS 128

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

	const char* padBindingLabel(int binding)
	{
		if(binding >= 0 && binding < SB_COUNT) return SATURN_BUTTON_LABELS[binding];
		if(binding == PB_MODE) return "Analog switch";
		if(binding == PB_WHEEL) return "Wheel";
		return "";
	}

	const char* padBindingKey(int binding)
	{
		if(binding >= 0 && binding < SB_COUNT) return SATURN_BUTTON_KEYS[binding];
		if(binding == PB_MODE) return "mode";
		if(binding == PB_WHEEL) return "wheel";
		return "";
	}

	const PadKind PAD_KIND_LIST[PAD_KINDS] = { PAD_KIND_PAD, PAD_KIND_PAD3D, PAD_KIND_WHEEL };
	const char* const PAD_KIND_LABELS[PAD_KINDS] = { "SATURN pad", "3D Control Pad", "Arcade Racer" };
	const char* const PAD_KIND_KEYS[PAD_KINDS] = { "pad", "pad3d", "wheel" };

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
		m.bind[PB_MODE].button = SDL_GAMEPAD_BUTTON_LEFT_STICK;
		m.bind[PB_WHEEL].axis = SDL_GAMEPAD_AXIS_LEFTX;
		m.bind[PB_WHEEL].sign = 1;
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
		for (int i = 0; i < PB_COUNT; i++)
		{
			const std::string value = settings.get("pad." + guid + "." + padBindingKey(i), "");
			if (!value.empty())
			{
				PadBinding b;
				// The wheel is an axis: a button there would leave it at its centre.
				if (parseBinding(value, b) && (i != PB_WHEEL || b.axis >= 0))
					m.bind[i] = b;
			}
		}
		const std::string kind = settings.get("pad." + guid + ".kind", "");
		for (int k = 0; k < PAD_KINDS; k++)
			if (kind == PAD_KIND_KEYS[k]) m.kind = PAD_KIND_LIST[k];
		return m;
	}

	void savePadBinding(Settings& settings, const std::string& guid, int binding, const PadBinding& bound)
	{
		settings.set("pad." + guid + "." + padBindingKey(binding), bindingName(bound), false);
	}

	void savePadKind(Settings& settings, const std::string& guid, PadKind kind)
	{
		for (int k = 0; k < PAD_KINDS; k++)
			if (PAD_KIND_LIST[k] == kind) settings.set("pad." + guid + ".kind", PAD_KIND_KEYS[k], false);
	}

	void resetPadMap(Settings& settings, const std::string& guid)
	{
		settings.removeGlobalPrefix("pad." + guid + ".");
	}

	HostPad readHostPad(SDL_Gamepad* gamepad)
	{
		HostPad host;
		for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++)
			host.button[i] = SDL_GetGamepadButton(gamepad, (SDL_GamepadButton)i);
		for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; i++)
			host.axis[i] = SDL_GetGamepadAxis(gamepad, (SDL_GamepadAxis)i);
		return host;
	}

	// A binding's input is down: its button, or its axis past PAD_AXIS_PRESSED in its direction.
	static bool bindingDown(const HostPad& host, const PadBinding& b)
	{
		if (b.button >= 0 && b.button < SDL_GAMEPAD_BUTTON_COUNT) return host.button[b.button];
		if (b.axis >= 0 && b.axis < SDL_GAMEPAD_AXIS_COUNT) return b.sign * host.axis[b.axis] > PAD_AXIS_PRESSED;
		return false;
	}

	static uint8_t stickByte(int v)
	{
		return static_cast<uint8_t>((v - HOST_STICK_MIN) >> STICK_TO_BYTE_SHIFT);
	}

	static uint8_t triggerByte(int v)
	{
		return static_cast<uint8_t>(std::clamp(v, 0, HOST_AXIS_MAX) >> TRIGGER_TO_BYTE_SHIFT);
	}

	// The wheel's axis, turned by its sign so right is positive, as the wheel byte.
	static uint8_t wheelByte(const HostPad& host, const PadBinding& b)
	{
		if (b.axis < 0 || b.axis >= SDL_GAMEPAD_AXIS_COUNT) return WHEEL_CENTRE;
		const int d = std::clamp((b.sign < 0 ? -1 : 1) * host.axis[b.axis], -HOST_AXIS_MAX, HOST_AXIS_MAX);
		const int steps = d < 0 ? WHEEL_LEFT_STEPS : WHEEL_RIGHT_STEPS;
		// 32767 is the whole turn: -32767 gives 0, 32767 gives 255.
		return static_cast<uint8_t>(WHEEL_CENTRE + d * steps / HOST_AXIS_MAX);
	}

	PadBytes mapPad(const HostPad& host, const PadMap& map, PadPortState& state)
	{
		PadBytes pad;
		pad.kind = map.kind;

		// The 3D pad's switch changes its mode once a press.
		const bool switchDown = bindingDown(host, map.bind[PB_MODE]);
		if (map.kind == PAD_KIND_PAD3D && switchDown && !state.switchDown) state.analog = !state.analog;
		state.switchDown = switchDown;
		// The 3D pad in digital mode reports as a SATURN pad, ID 02H; in analog mode 16H (the console, 16-12-2026,
		// sdk/samples/input with a 3D Control Pad on port 1). //? that its stick moves the directions in digital mode
		// is the emulators' and libyaul's: that photo had the stick at rest.
		const bool analog = map.kind == PAD_KIND_PAD3D && state.analog;
		if (map.kind == PAD_KIND_PAD3D && !analog) pad.kind = PAD_KIND_PAD;
		// The left stick moves the directions only where it isn't an axis of its own.
		const bool stickMoves = !analog && map.kind != PAD_KIND_WHEEL;
		const int x = host.axis[SDL_GAMEPAD_AXIS_LEFTX];
		const int y = host.axis[SDL_GAMEPAD_AXIS_LEFTY];

		for (int i = 0; i < SB_COUNT; i++)
		{
			bool pressed = bindingDown(host, map.bind[i]);
			if (!pressed && stickMoves)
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

		if (analog)
		{
			// On the console the stick in analog mode clears no direction (up and left held: X 1, Y 110, no bit), and
			// the triggers at their whole throw clear the L and R bits too (AR and AL 255, L and R held) (16-12-2026,
			// sdk/samples/input). //? where in the throw they clear them isn't measured: here the map's (half the
			// throw by default).
			pad.ax = stickByte(x);
			pad.ay = stickByte(y);
			pad.ar = triggerByte(host.axis[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER]);
			pad.al = triggerByte(host.axis[SDL_GAMEPAD_AXIS_LEFT_TRIGGER]);
		}
		//? which of the Arcade Racer's controls (its shift paddles among them) clear which bits of the first byte
		// is not read here: the map binds the thirteen buttons as a pad's, and the bus sends X Y Z of the second.
		if (map.kind == PAD_KIND_WHEEL) pad.wheel = wheelByte(host, map.bind[PB_WHEEL]);
		return pad;
	}

	PadBytes readPad(SDL_Gamepad* gamepad, const PadMap& map, PadPortState& state)
	{
		if (gamepad) return mapPad(readHostPad(gamepad), map, state);

		// The keyboard is a SATURN pad.
		PadBytes pad;
		pad.kind = PAD_KIND_PAD;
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

		return pad;
	}

	PadBytes releasedPad(const PadBytes& pad)
	{
		PadBytes released;
		released.kind = pad.kind;
		return released;
	}

	void toController(const PadBytes& pad, Controller& c)
	{
		switch (pad.kind)
		{
			case PAD_KIND_PAD:
				c.kind = CONTROLLER_PAD;
				break;
			case PAD_KIND_PAD3D:
				c.kind = CONTROLLER_PAD3D;
				c.ax = pad.ax;
				c.ay = pad.ay;
				c.ar = pad.ar;
				c.al = pad.al;
				break;
			case PAD_KIND_WHEEL:
				c.kind = CONTROLLER_WHEEL;
				c.wheel = pad.wheel;
				break;
			default:
				c.kind = CONTROLLER_NONE;
				return;
		}
		c.a = pad.first;
		c.b = pad.second;
	}
}
}
