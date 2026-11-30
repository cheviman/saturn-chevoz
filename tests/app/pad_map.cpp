/**
 *    Name:         pad_map.cpp
 *    Description:  The pad's mapping per device (#264): SDL's names read back as the bindings they name, a device's
 *                  choices survive a restart through settings.ini, a missing key keeps the default, a reset forgets the
 *                  device's choices and no other device's.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/pad_input.h"

#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace saturn::app;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cout << "FAIL " << what << std::endl;
	failures++;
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

	fs::remove_all(folder, ec);
	if(failures) { std::cout << failures << " failure(s)" << std::endl; return 1; }
	std::cout << "pad_map: ok" << std::endl;
	return 0;
}
