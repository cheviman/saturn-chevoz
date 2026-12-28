/**
 *    Name:         ui_hints.cpp
 *    Description:  The marks that name a key or a pad's button on the window's screens (#371).
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_hints.h"
#include "app/icons.h"
#include "app/ui_theme.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>

namespace saturn
{
namespace app
{
	constexpr float MARK_PAD_X = 9.0f;           // a wide mark's name to its ends
	constexpr float CHIP_ROUNDING = 6.0f;
	constexpr float RING_LINE = 1.5f;
	constexpr float SHAPE_RADIUS = 5.0f;         // a PlayStation's shape inside its ring
	constexpr Sint16 STICK_MOVED = 16000;        // half way: a stick at rest drifts well under it

	static bool playStation(SDL_GamepadType type)
	{
		return type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5;
	}

	static bool nintendo(SDL_GamepadType type)
	{
		return type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT
			|| type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
	}

	HintMark padMark(SDL_Gamepad* pad, PadButton button)
	{
		const SDL_GamepadType type = pad ? SDL_GetGamepadType(pad) : SDL_GAMEPAD_TYPE_UNKNOWN;
		const bool ps = playStation(type), sw = nintendo(type);
		HintMark mark;
		mark.colour = theme::TEXT;
		switch(button)
		{
			case PadButton::MENU: mark.name = ps ? (type == SDL_GAMEPAD_TYPE_PS3 ? "Start" : "Options") : sw ? "+" : ICON_BARS; return mark;
			case PadButton::VIEW:
				mark.name = ps ? (type == SDL_GAMEPAD_TYPE_PS3 ? "Select" : type == SDL_GAMEPAD_TYPE_PS4 ? "Share" : "Create") : sw ? "-" : ICON_WINDOW_RESTORE;
				return mark;
			case PadButton::GUIDE: mark.name = ps ? "PS" : ICON_HOUSE; return mark;
			case PadButton::LEFT_SHOULDER: mark.name = ps ? "L1" : sw ? "L" : "LB"; mark.chip = true; return mark;
			case PadButton::RIGHT_SHOULDER: mark.name = ps ? "R1" : sw ? "R" : "RB"; mark.chip = true; return mark;
			default: break;
		}
		const SDL_GamepadButton face = button == PadButton::SOUTH ? SDL_GAMEPAD_BUTTON_SOUTH : button == PadButton::EAST ? SDL_GAMEPAD_BUTTON_EAST
			: button == PadButton::WEST ? SDL_GAMEPAD_BUTTON_WEST : SDL_GAMEPAD_BUTTON_NORTH;
		SDL_GamepadButtonLabel label = pad ? SDL_GetGamepadButtonLabel(pad, face) : SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
		if(label == SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN)
			label = button == PadButton::SOUTH ? SDL_GAMEPAD_BUTTON_LABEL_A : button == PadButton::EAST ? SDL_GAMEPAD_BUTTON_LABEL_B
				: button == PadButton::WEST ? SDL_GAMEPAD_BUTTON_LABEL_X : SDL_GAMEPAD_BUTTON_LABEL_Y;
		switch(label)
		{
			case SDL_GAMEPAD_BUTTON_LABEL_CROSS: mark.shape = HintMark::CROSS; mark.name = "Cross"; break;
			case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: mark.shape = HintMark::CIRCLE; mark.name = "Circle"; break;
			case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: mark.shape = HintMark::SQUARE; mark.name = "Square"; break;
			case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: mark.shape = HintMark::TRIANGLE; mark.name = "Triangle"; break;
			case SDL_GAMEPAD_BUTTON_LABEL_B: mark.name = "B"; break;
			case SDL_GAMEPAD_BUTTON_LABEL_X: mark.name = "X"; break;
			case SDL_GAMEPAD_BUTTON_LABEL_Y: mark.name = "Y"; break;
			default: mark.name = "A"; break;
		}
		// The colours are the pen's, an Xbox's: green A, red B, and the accent for X and Y (a yellow doesn't read on the theme).
		if(!ps && !sw)
			mark.colour = mark.name == "A" ? theme::OK : mark.name == "B" ? theme::BAD : theme::ACCENT;
		return mark;
	}

	std::string bindingLabel(SDL_Gamepad* pad, const PadBinding& bound)
	{
		const SDL_GamepadType type = pad ? SDL_GetGamepadType(pad) : SDL_GAMEPAD_TYPE_UNKNOWN;
		const bool ps = playStation(type), sw = nintendo(type), one = type == SDL_GAMEPAD_TYPE_XBOXONE;
		const char* turn = bound.sign < 0 ? " left" : " right";
		const char* tilt = bound.sign < 0 ? " up" : " down";
		switch(bound.axis)
		{
			case SDL_GAMEPAD_AXIS_LEFTX: return std::string("Left stick") + turn;
			case SDL_GAMEPAD_AXIS_LEFTY: return std::string("Left stick") + tilt;
			case SDL_GAMEPAD_AXIS_RIGHTX: return std::string("Right stick") + turn;
			case SDL_GAMEPAD_AXIS_RIGHTY: return std::string("Right stick") + tilt;
			case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: return ps ? "L2" : sw ? "ZL" : "LT";
			case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return ps ? "R2" : sw ? "ZR" : "RT";
			default: break;
		}
		switch(bound.button)
		{
			case SDL_GAMEPAD_BUTTON_DPAD_UP: return "D-pad up";
			case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "D-pad down";
			case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "D-pad left";
			case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "D-pad right";
			case SDL_GAMEPAD_BUTTON_SOUTH: return padMark(pad, PadButton::SOUTH).name;
			case SDL_GAMEPAD_BUTTON_EAST: return padMark(pad, PadButton::EAST).name;
			case SDL_GAMEPAD_BUTTON_WEST: return padMark(pad, PadButton::WEST).name;
			case SDL_GAMEPAD_BUTTON_NORTH: return padMark(pad, PadButton::NORTH).name;
			case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return padMark(pad, PadButton::LEFT_SHOULDER).name;
			case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return padMark(pad, PadButton::RIGHT_SHOULDER).name;
			// An icon on an Xbox's: here its word.
			case SDL_GAMEPAD_BUTTON_START: return ps || sw ? padMark(pad, PadButton::MENU).name : one ? "Menu" : "Start";
			case SDL_GAMEPAD_BUTTON_BACK: return ps || sw ? padMark(pad, PadButton::VIEW).name : one ? "View" : "Back";
			case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "Left stick press";
			case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "Right stick press";
			case SDL_GAMEPAD_BUTTON_GUIDE: return ps ? "PS" : "Guide";
			default: break;
		}
		// A paddle, a touchpad: SDL's name is the only one there is.
		const std::string name = bindingName(bound);
		return name == "none" ? "Nothing" : name;
	}

	HintMark keyMark(const char* name)
	{
		HintMark mark;
		mark.name = name;
		mark.colour = theme::TEXT;
		mark.chip = true;
		return mark;
	}

	static bool isIcon(const HintMark& mark) { return (unsigned char)mark.name[0] >= 0xEE; }   // icons.h: U+F000 and above

	float markWidth(const App& app, const HintMark& mark, float k)
	{
		if(mark.shape != HintMark::NAME || isIcon(mark)) return HINT_MARK * k;
		const float text = app.fonts.uiBold->CalcTextSizeA(HINT_MARK_TEXT * k, FLT_MAX, 0.0f, mark.name.c_str()).x;
		return std::max(HINT_MARK * k, text + 2.0f * MARK_PAD_X * k);
	}

	float drawMark(App& app, ImDrawList* dl, ImVec2 at, const HintMark& mark, float k)
	{
		const float w = markWidth(app, mark, k), h = HINT_MARK * k, line = RING_LINE * k;
		const ImVec2 lo(at.x, at.y - h * 0.5f), hi(at.x + w, at.y + h * 0.5f), c(at.x + w * 0.5f, at.y);
		if(mark.chip)
		{
			dl->AddRectFilled(lo, hi, theme::RAISED, CHIP_ROUNDING * k);
			dl->AddRect(lo, hi, theme::DIM, CHIP_ROUNDING * k);
		}
		else dl->AddRect(ImVec2(lo.x + line * 0.5f, lo.y + line * 0.5f), ImVec2(hi.x - line * 0.5f, hi.y - line * 0.5f), mark.colour, h * 0.5f, 0, line);
		const float r = SHAPE_RADIUS * k;
		if(mark.shape == HintMark::CROSS)
		{
			dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), mark.colour, line);
			dl->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x - r, c.y + r), mark.colour, line);
		}
		else if(mark.shape == HintMark::CIRCLE) dl->AddCircle(c, r, mark.colour, 0, line);
		else if(mark.shape == HintMark::SQUARE) dl->AddRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), mark.colour, 0.0f, 0, line);
		else if(mark.shape == HintMark::TRIANGLE)
			dl->AddTriangle(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y + r * 0.7f), ImVec2(c.x - r, c.y + r * 0.7f), mark.colour, line);
		else if(isIcon(mark)) theme::drawIcon(dl, app.fonts.ui, HINT_MARK_TEXT * k, c, mark.colour, mark.name.c_str());
		else
		{
			const ImVec2 ts = app.fonts.uiBold->CalcTextSizeA(HINT_MARK_TEXT * k, FLT_MAX, 0.0f, mark.name.c_str());
			dl->AddText(app.fonts.uiBold, HINT_MARK_TEXT * k, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), mark.colour, mark.name.c_str());
		}
		if(!app.hintsShown.empty()) app.hintsShown += ' ';
		app.hintsShown += mark.name;
		return w;
	}

	void hintDevice(App& app, const SDL_Event& event)
	{
		SDL_JoystickID which = 0;
		switch(event.type)
		{
			case SDL_EVENT_KEY_DOWN:
			case SDL_EVENT_MOUSE_MOTION:
			case SDL_EVENT_MOUSE_BUTTON_DOWN:
			case SDL_EVENT_MOUSE_WHEEL:
				app.hintPad = nullptr;
				return;
			case SDL_EVENT_GAMEPAD_REMOVED:
				if(app.hintPad && SDL_GetGamepadID(app.hintPad) == event.gdevice.which) app.hintPad = nullptr;
				return;
			case SDL_EVENT_GAMEPAD_BUTTON_DOWN: which = event.gbutton.which; break;
			case SDL_EVENT_GAMEPAD_AXIS_MOTION:
				// The left stick alone, which moves the focus: a trigger or a pedal may rest at an end.
				if(event.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTX && event.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTY) return;
				if(event.gaxis.value < STICK_MOVED && event.gaxis.value > -STICK_MOVED) return;
				which = event.gaxis.which;
				break;
			default: return;
		}
		for(SDL_Gamepad* pad : app.pads)
			if(pad && SDL_GetGamepadID(pad) == which)
			{
				app.hintPad = pad;
				// Dear ImGui drops the pointer's hover only once the pad moves the focus, and gives it back when the mouse
				// moves: opening the guide left the in-game bar's button lit under a resting pointer, two focuses at once.
				if(ImGuiContext* ctx = ImGui::GetCurrentContext()) ctx->NavHighlightItemUnderNav = true;
			}
	}
}
}
