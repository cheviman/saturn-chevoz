/**
 *    Name:         pad_map.cpp
 *    Description:  The pad's mapping per device (#264): SDL's names read back as the bindings they name, a device's
 *                  choices survive a restart through settings.ini, a missing key keeps the default, a reset forgets the
 *                  device's choices and no other device's. The 3D pad and the Arcade Racer (#684): for the same
 *                  positions the window's mapping leaves on the bus what the headless --input's fields set.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     16-12-2026 (0.2.0: the 3D pad and the Arcade Racer against --input, #684)
 *    Author:       Sebastian Toyos
 */

#include "app/pad_input.h"
#include "headless/frame_io.h"
#include "system_bus/system_bus.h"

#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace saturn::app;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cout << "FAIL " << what << std::endl;
	failures++;
}

// The headless --input's fields, as an input step's "set" gives them.
using Fields = std::vector<std::pair<std::string, saturn::InputValue>>;

static saturn::InputValue num(int v)
{
	saturn::InputValue value;
	value.kind = saturn::InputValue::NUMBER;
	value.number = v;
	return value;
}

static saturn::InputValue text(const std::string& v)
{
	saturn::InputValue value;
	value.kind = saturn::InputValue::STRING;
	value.text = v;
	return value;
}

// Port 1's controller after frame_io applies `set` to a bus at power-on, as a --input step does.
static saturn::Controller fromInput(const Fields& set)
{
	const auto bus = std::make_unique<saturn::SystemBus>();   // too big for the stack
	saturn::InputStep step;
	step.set = set;
	saturn::applyInputStep(*bus, step);
	return bus->ports[0];
}

// Port 1's controller after the window puts its read on the same bus.
static saturn::Controller fromWindow(const HostPad& host, const PadMap& map, PadPortState& state)
{
	const auto bus = std::make_unique<saturn::SystemBus>();
	toController(mapPad(host, map, state), bus->ports[0]);
	return bus->ports[0];
}

// Every field the pad, the 3D pad and the Arcade Racer send; "" when they are the same.
static std::string differs(const saturn::Controller& w, const saturn::Controller& i)
{
	std::string out;
	const auto field = [&](const char* name, int a, int b)
	{
		if(a != b) out += std::string(" ") + name + " " + std::to_string(a) + " (--input " + std::to_string(b) + ")";
	};
	field("kind", w.kind, i.kind);
	field("a", w.a, i.a);
	field("b", w.b, i.b);
	field("ax", w.ax, i.ax);
	field("ay", w.ay, i.ay);
	field("ar", w.ar, i.ar);
	field("al", w.al, i.al);
	field("wheel", w.wheel, i.wheel);
	return out;
}

static void same(const HostPad& host, const PadMap& map, PadPortState& state, const Fields& set, const std::string& what)
{
	const std::string d = differs(fromWindow(host, map, state), fromInput(set));
	expect(d.empty(), what + ":" + d);
}

// The 3D pad and the Arcade Racer (#684), each position against the --input fields that give it.
static void kinds()
{
	PadMap pad3d = defaultPadMap();
	pad3d.kind = PAD_KIND_PAD3D;
	PadPortState state;
	HostPad host;

	// At rest, analog: the stick at 80H, as an analog device's centre (ST-169-R1 table 3.11), the triggers at 0.
	same(host, pad3d, state, { { "peripheral1", text("pad3d") }, { "pad1a", num(0xFF) }, { "pad1b", num(0xFF) },
		{ "an1x", num(0x80) }, { "an1y", num(0x80) }, { "an1r", num(0) }, { "an1l", num(0) } }, "3D pad at rest");
	// Up and left is (0,0) (table 3.11), the triggers' whole throw 255; past half they also clear L and R (the map's).
	host.axis[SDL_GAMEPAD_AXIS_LEFTX] = -32768;
	host.axis[SDL_GAMEPAD_AXIS_LEFTY] = -32768;
	host.axis[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 32767;
	host.axis[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = 32767;
	same(host, pad3d, state, { { "peripheral1", text("pad3d") }, { "pad1a", num(0xFF) }, { "pad1b", num(0x77) },
		{ "an1x", num(0) }, { "an1y", num(0) }, { "an1r", num(255) }, { "an1l", num(255) } },
		"3D pad up, left, both triggers: the stick doesn't press the directions in analog mode");
	// Down and right is (255,255); A is South.
	host = HostPad{};
	host.axis[SDL_GAMEPAD_AXIS_LEFTX] = 32767;
	host.axis[SDL_GAMEPAD_AXIS_LEFTY] = 32767;
	host.button[SDL_GAMEPAD_BUTTON_SOUTH] = true;
	same(host, pad3d, state, { { "peripheral1", text("pad3d") }, { "pad1a", num(0xFB) }, { "pad1b", num(0xFF) },
		{ "an1x", num(255) }, { "an1y", num(255) }, { "an1r", num(0) }, { "an1l", num(0) } }, "3D pad down, right, A");

	// The switch: one press, digital, a SATURN pad whose stick moves the directions; held, it stays digital; a
	// second press, analog again.
	host = HostPad{};
	host.button[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
	host.axis[SDL_GAMEPAD_AXIS_LEFTX] = -32768;
	same(host, pad3d, state, { { "peripheral1", text("pad") }, { "pad1a", num(0xBF) }, { "pad1b", num(0xFF) } },
		"3D pad switched to digital, the stick left");
	same(host, pad3d, state, { { "peripheral1", text("pad") }, { "pad1a", num(0xBF) }, { "pad1b", num(0xFF) } },
		"the switch held: still digital");
	host.button[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
	mapPad(host, pad3d, state);
	host.button[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
	host.axis[SDL_GAMEPAD_AXIS_LEFTX] = 0;
	same(host, pad3d, state, { { "peripheral1", text("pad3d") }, { "pad1a", num(0xFF) }, { "pad1b", num(0xFF) },
		{ "an1x", num(0x80) }, { "an1y", num(0x80) } }, "a second press: analog again");

	// The Arcade Racer: centre 127, left 0, right 255 (Arcade Racer bulletin, table 1); the stick turning it
	// presses no direction.
	PadMap wheel = defaultPadMap();
	wheel.kind = PAD_KIND_WHEEL;
	host = HostPad{};
	same(host, wheel, state, { { "peripheral1", text("wheel") }, { "pad1a", num(0xFF) }, { "pad1b", num(0xFF) },
		{ "wheel1", num(127) } }, "wheel at its centre");
	host.axis[SDL_GAMEPAD_AXIS_LEFTX] = -32768;
	same(host, wheel, state, { { "peripheral1", text("wheel") }, { "pad1a", num(0xFF) }, { "wheel1", num(0) } },
		"wheel turned left");
	host.axis[SDL_GAMEPAD_AXIS_LEFTX] = 32767;
	same(host, wheel, state, { { "peripheral1", text("wheel") }, { "pad1a", num(0xFF) }, { "wheel1", num(255) } },
		"wheel turned right");
	// Half the throw right: 127 + 16384 * 128 / 32767, and X (West) on the second byte.
	host.axis[SDL_GAMEPAD_AXIS_LEFTX] = 16384;
	host.button[SDL_GAMEPAD_BUTTON_WEST] = true;
	same(host, wheel, state, { { "peripheral1", text("wheel") }, { "pad1b", num(0xBF) }, { "wheel1", num(191) } },
		"wheel half right, X");
	// The binding's sign turns a wheel the other way round.
	PadMap reversed = wheel;
	parseBinding("-leftx", reversed.bind[PB_WHEEL]);
	host = HostPad{};
	host.axis[SDL_GAMEPAD_AXIS_LEFTX] = 32767;
	same(host, reversed, state, { { "peripheral1", text("wheel") }, { "wheel1", num(0) } }, "\"-leftx\": the axis's right is the wheel's left");

	// The control: the comparison sees a byte one off.
	host = HostPad{};
	host.axis[SDL_GAMEPAD_AXIS_LEFTX] = 32767;
	expect(!differs(fromWindow(host, wheel, state), fromInput({ { "peripheral1", text("wheel") }, { "wheel1", num(254) } })).empty(),
		"the control: wheel 255 against --input's 254 differs");

	// The kinds' names are --input's.
	expect(std::string(PAD_KIND_KEYS[0]) == saturn::controllerKindName(saturn::CONTROLLER_PAD), "\"pad\" is --input's");
	expect(std::string(PAD_KIND_KEYS[1]) == saturn::controllerKindName(saturn::CONTROLLER_PAD3D), "\"pad3d\" is --input's");
	expect(std::string(PAD_KIND_KEYS[2]) == saturn::controllerKindName(saturn::CONTROLLER_WHEEL), "\"wheel\" is --input's");
	// A port with nothing plugged in.
	expect(fromWindow(HostPad{}, defaultPadMap(), state).kind == saturn::CONTROLLER_PAD, "a gamepad is a SATURN pad by default");
	saturn::Controller none;
	none.kind = saturn::CONTROLLER_PAD;
	toController(PadBytes{}, none);
	expect(none.kind == saturn::CONTROLLER_NONE, "an empty port is unplugged");
	expect(releasedPad(mapPad(host, wheel, state)).kind == PAD_KIND_WHEEL && releasedPad(mapPad(host, wheel, state)).wheel == 127,
		"held off, the wheel stays plugged in at its centre");
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "pad-map-test";
	std::error_code ec;
	fs::remove_all(folder, ec);

	// The default is #261's fixed map.
	const PadMap d = defaultPadMap();
	expect(d.bind[SB_UP].button == SDL_GAMEPAD_BUTTON_DPAD_UP, "Up is the D-pad's up");
	expect(d.bind[SB_START].button == SDL_GAMEPAD_BUTTON_START, "Start is Start");
	expect(d.bind[SB_A].button == SDL_GAMEPAD_BUTTON_SOUTH, "A is South");
	expect(d.bind[SB_B].button == SDL_GAMEPAD_BUTTON_EAST, "B is East");
	expect(d.bind[SB_C].button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, "C is the right shoulder");
	expect(d.bind[SB_X].button == SDL_GAMEPAD_BUTTON_WEST, "X is West");
	expect(d.bind[SB_Y].button == SDL_GAMEPAD_BUTTON_NORTH, "Y is North");
	expect(d.bind[SB_Z].button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, "Z is the left shoulder");
	expect(d.bind[SB_L].axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER && d.bind[SB_L].sign == 1, "L is the left trigger");
	expect(d.bind[SB_R].axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER && d.bind[SB_R].sign == 1, "R is the right trigger");

	// Names: SDL's own, both ways.
	expect(bindingName(d.bind[SB_A]) == "a", "South is SDL's \"a\", got " + bindingName(d.bind[SB_A]));
	expect(bindingName(d.bind[SB_UP]) == "dpup", "the D-pad's up is \"dpup\"");
	expect(bindingName(d.bind[SB_L]) == "+lefttrigger", "the left trigger is \"+lefttrigger\", got " + bindingName(d.bind[SB_L]));
	expect(bindingName(PadBinding{}) == "none", "an unbound input is \"none\"");
	PadBinding b;
	expect(parseBinding("-leftx", b) && b.axis == SDL_GAMEPAD_AXIS_LEFTX && b.sign == -1 && b.button == -1, "\"-leftx\" reads back");
	expect(parseBinding("rightshoulder", b) && b.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER && b.axis == -1, "\"rightshoulder\" reads back");
	expect(parseBinding("none", b) && b.button == -1 && b.axis == -1, "\"none\" is unbound");
	expect(!parseBinding("not-a-button", b), "an unknown name is refused");
	expect(!parseBinding("lefttrigger", b), "an axis needs its direction");
	for(int i = 0; i < SB_COUNT; i++)
	{
		PadBinding back;
		expect(parseBinding(bindingName(d.bind[i]), back) && back == d.bind[i], std::string("the default's ") + SATURN_BUTTON_KEYS[i] + " round-trips");
	}
	expect(std::string(SATURN_BUTTON_KEYS[SB_UP]) == "up" && std::string(SATURN_BUTTON_LABELS[SB_UP]) == "Up", "the names of Up");
	expect(std::string(SATURN_BUTTON_KEYS[SB_R]) == "r" && std::string(SATURN_BUTTON_LABELS[SB_R]) == "R", "the names of R");

	// A device's choice survives a restart; another device keeps the default.
	const std::string pad1 = "03000000de280000ff11000001000000", pad2 = "030000005e040000ea02000000007801";
	{
		Settings s;
		s.load(folder.string());
		s.setGame("T-8106G");   // a game running: the mapping still goes to the global section
		PadBinding swap;
		parseBinding("b", swap);
		savePadBinding(s, pad1, SB_A, swap);
		parseBinding("-lefty", swap);
		savePadBinding(s, pad1, SB_UP, swap);
		expect(s.save(), "save");
		expect(!s.gameOverrides("pad." + pad1 + ".a"), "a pad's mapping is global, not the game's");
	}
	{
		Settings s;
		s.load(folder.string());
		const PadMap m1 = loadPadMap(s, pad1);
		expect(m1.bind[SB_A].button == SDL_GAMEPAD_BUTTON_EAST, "pad 1's A survives a restart");
		expect(m1.bind[SB_UP].axis == SDL_GAMEPAD_AXIS_LEFTY && m1.bind[SB_UP].sign == -1, "pad 1's Up survives a restart");
		expect(m1.bind[SB_B] == d.bind[SB_B], "a key not saved keeps the default");
		const PadMap m2 = loadPadMap(s, pad2);
		for(int i = 0; i < SB_COUNT; i++) expect(m2.bind[i] == d.bind[i], "another pad keeps the default");
		s.set("pad." + pad2 + ".x", "garbage", false);
		expect(loadPadMap(s, pad2).bind[SB_X] == d.bind[SB_X], "an unreadable key keeps the default");
		resetPadMap(s, pad1);
		const PadMap reset = loadPadMap(s, pad1);
		for(int i = 0; i < SB_COUNT; i++) expect(reset.bind[i] == d.bind[i], "a reset pad is the default again");
		expect(s.get("pad." + pad2 + ".x", "") == "garbage", "a reset leaves the other pad's keys");
	}

	// The kind and the two new bindings survive a restart (#684); a wheel bound to a button is refused.
	{
		Settings s;
		s.load(folder.string());
		savePadKind(s, pad1, PAD_KIND_WHEEL);
		PadBinding bound;
		parseBinding("-rightx", bound);
		savePadBinding(s, pad1, PB_WHEEL, bound);
		parseBinding("back", bound);
		savePadBinding(s, pad1, PB_MODE, bound);
		savePadKind(s, pad2, PAD_KIND_PAD3D);
		s.set("pad." + pad2 + ".wheel", "a", false);
		expect(s.save(), "save the kinds");
	}
	{
		Settings s;
		s.load(folder.string());
		const PadMap m1 = loadPadMap(s, pad1);
		expect(m1.kind == PAD_KIND_WHEEL, "pad 1 is an Arcade Racer after a restart");
		expect(m1.bind[PB_WHEEL].axis == SDL_GAMEPAD_AXIS_RIGHTX && m1.bind[PB_WHEEL].sign == -1, "pad 1's wheel survives a restart");
		expect(m1.bind[PB_MODE].button == SDL_GAMEPAD_BUTTON_BACK, "pad 1's switch survives a restart");
		const PadMap m2 = loadPadMap(s, pad2);
		expect(m2.kind == PAD_KIND_PAD3D, "pad 2 is a 3D pad after a restart");
		expect(m2.bind[PB_WHEEL] == d.bind[PB_WHEEL], "a wheel bound to a button keeps the default axis");
		expect(d.kind == PAD_KIND_PAD && d.bind[PB_MODE].button == SDL_GAMEPAD_BUTTON_LEFT_STICK
			&& d.bind[PB_WHEEL].axis == SDL_GAMEPAD_AXIS_LEFTX && d.bind[PB_WHEEL].sign == 1, "the default: a pad, the left stick's press, its X");
		s.set("pad." + pad2 + ".kind", "mouse", false);
		expect(loadPadMap(s, pad2).kind == PAD_KIND_PAD, "a kind the window doesn't offer keeps the default");
		resetPadMap(s, pad1);
		expect(loadPadMap(s, pad1).kind == PAD_KIND_PAD, "a reset pad is a SATURN pad again");
	}

	kinds();

	fs::remove_all(folder, ec);
	if(failures) { std::cout << failures << " failure(s)" << std::endl; return 1; }
	std::cout << "pad_map: ok" << std::endl;
	return 0;
}
