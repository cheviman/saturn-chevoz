/**
 *    Name:         ui_hints.h
 *    Description:  The marks that name a key or a pad's button on the window's screens (#371): what the player is using
 *                  (the last thing pressed or moved, a pad or the keyboard and mouse) and that pad's own names.
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/app.h"
#include "app/pad_input.h"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <string>

namespace saturn
{
namespace app
{
	// Measures in points at a scale of 1. The shapes are the pen's: a face button is a ring in its colour, a shoulder or a
	// key a raised chip. Its letters of 10 to 11 and words of 12 to 13 in grey couldn't be read (Sebas, 27-12-2026).
	constexpr float HINT_MARK = 26.0f;           // a mark's height, and a ring's width
	constexpr float HINT_MARK_TEXT = 13.0f;
	constexpr float HINT_TEXT = 14.0f;
	constexpr float HINT_MARK_GAP = 8.0f;        // the mark and what it does
	constexpr float HINT_SPACING = 24.0f;        // one hint and the next

	// The buttons the screens name, by their place on the pad or what they are for: SOUTH accepts and EAST goes back
	// on every pad, as Dear ImGui's navigation has them.
	enum class PadButton { SOUTH, EAST, WEST, NORTH, MENU, VIEW, GUIDE, LEFT_SHOULDER, RIGHT_SHOULDER };

	struct HintMark
	{
		enum Shape { NAME, CROSS, CIRCLE, SQUARE, TRIANGLE } shape = NAME;
		std::string name;          // drawn for NAME; a shape's own name otherwise
		ImU32 colour = 0;          // the ring and what is in it
		bool chip = false;         // a shoulder or a key: a chip, not a ring
	};

	// What `pad` has printed on that button: A, B, LB on an Xbox's, the shapes, L1 and Options on a PlayStation's, B
	// at the south and + on a Switch's. A pad SDL doesn't know the names of takes the Xbox's.
	HintMark padMark(SDL_Gamepad* pad, PadButton button);
	HintMark keyMark(const char* name);

	// A binding in words, for the Controllers page's chips: "D-pad up", "LB", "Left stick right". pad_input.h's bindingName
	// is SDL's spelling ("dpup", "+lefttrigger"), kept for settings.ini.
	std::string bindingLabel(SDL_Gamepad* pad, const PadBinding& bound);

	// Draws the mark with its left at `at.x` and its middle at `at.y`; returns its width. The name goes to
	// app.hintsShown, which each screen empties first: the tests' check.
	float drawMark(App& app, ImDrawList* dl, ImVec2 at, const HintMark& mark, float k);
	float markWidth(const App& app, const HintMark& mark, float k);

	// app.hintPad after an event: the pad pressed or its left stick moved, none after a key, a click or a move of the
	// mouse. A pad plugged in and left alone isn't one in use: the screens start with the keyboard's.
	void hintDevice(App& app, const SDL_Event& event);
}
}
