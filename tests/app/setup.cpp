/**
 *    Name:         setup.cpp
 *    Description:  The first screen (ui_gallery.h's drawSetup, #137) on ImGui's null backends with the real fonts:
 *                  the BIOS, the folder and the disc can all be set, in either order, without the screen leaving;
 *                  only its own buttons leave it. Driven by the pad alone and by the pointer alone.
 *    Version:      0.1.1
 *    Created:      30-11-2026
 *    Modified:     27-12-2026 (0.1.1: the marks, #371), 22-12-2026 (over the window of today)
 *    Author:       Sebastian Toyos
 */

#include "app/app.h"
#include "app/ui_gallery.h"
#include "app/ui_theme.h"

#include <imgui.h>
#include <imgui_impl_null.h>

#include <cfloat>
#include <iostream>
#include <string>

using namespace saturn::app;

// The design's window and a 60 Hz frame.
constexpr float DISPLAY_W = 1280.0f;
constexpr float DISPLAY_H = 720.0f;
constexpr float FRAME_SECONDS = 1.0f / 60.0f;
constexpr int SETTLE_FRAMES = 4;

// The screen's geometry at that size, from ui_gallery.cpp's sizes: a column 760 wide centred; between the 64-point
// top bar and the 48-point bottom one, 608 high, the steps take 72 + 3 x 96 + 20 + 44 = 424, so they start at
// 64 + 92; the buttons are 120 wide, 20 from the card's right edge.
constexpr float COLUMN_X = 260.0f;
constexpr float COLUMN_W = 760.0f;
constexpr float CARD_Y = 64.0f + 92.0f + 72.0f;
constexpr float ROW_H = 96.0f;
constexpr float BUTTON_X = COLUMN_X + COLUMN_W - 20.0f - 60.0f;
constexpr float GO_Y = CARD_Y + 3.0f * ROW_H + 20.0f + 22.0f;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

// The main loop's part of the screen: what the dialogs would answer is put in the model by the test, and the screen
// is shown or not by the same setupShown main.cpp asks.
struct Screen
{
	App& app;
	SetupState state;
	SetupModel model;
	bool open = false;

	SetupActions frame()
	{
		ImGui_ImplNullPlatform_NewFrame();
		ImGui_ImplNullRender_NewFrame();
		ImGuiIO& io = ImGui::GetIO();
		io.DisplaySize = ImVec2(DISPLAY_W, DISPLAY_H);
		io.DeltaTime = FRAME_SECONDS;
		open = setupShown(open, false, !model.biosPath.empty(), !model.folders.empty());
		ImGui::NewFrame();
		SetupActions a;
		if(open) a = drawSetup(app, state, model, ImGui::GetFontSize() / theme::FONT_SIZE);
		ImGui::Render();
		if(a.openLibrary) open = false;
		return a;
	}

	static void merge(SetupActions& to, const SetupActions& a)
	{
		to.chooseBios |= a.chooseBios;
		to.chooseFolder |= a.chooseFolder;
		to.chooseDisc |= a.chooseDisc;
		to.playDisc |= a.playDisc;
		to.openLibrary |= a.openLibrary;
		to.settings |= a.settings;
	}

	SetupActions settle()
	{
		SetupActions all;
		for(int i = 0; i < SETTLE_FRAMES; i++) merge(all, frame());
		return all;
	}

	SetupActions press(ImGuiKey key)
	{
		ImGui::GetIO().AddKeyEvent(key, true);
		SetupActions all = frame();
		merge(all, frame());
		ImGui::GetIO().AddKeyEvent(key, false);
		merge(all, settle());
		return all;
	}

	SetupActions click(float x, float y)
	{
		ImGuiIO& io = ImGui::GetIO();
		io.AddMousePosEvent(x - 1.0f, y);
		SetupActions all = frame();
		io.AddMousePosEvent(x, y);
		merge(all, frame());
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		merge(all, frame());
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		merge(all, settle());
		return all;
	}
};

// How many of the actions were asked for: a press asks for one thing.
static int count(const SetupActions& a)
{
	return a.chooseBios + a.chooseFolder + a.chooseDisc + a.playDisc + a.openLibrary + a.settings;
}

int main()
{
	// 1. When the screen is shown.
	expect(setupShown(false, false, false, false) && setupShown(false, false, true, false) && setupShown(false, false, false, true),
		"1. no BIOS or no folder: shown");
	expect(!setupShown(false, false, true, true), "1. a BIOS and a folder from the settings: straight to the gallery");
	expect(setupShown(true, false, true, true), "1. open, it stays when the last of both is set");
	expect(!setupShown(true, true, false, false), "1. never over a game");

	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
	ImGui_ImplNullPlatform_Init();
	ImGui_ImplNullRender_Init();
	App app;
	app.fonts = theme::loadFonts(1.0f);
	theme::apply(1.0f);
	io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);

	// 2. By the pad alone: the focus starts on what is missing and follows it, and nothing leaves the screen until
	// its own button does.
	{
		Screen s{app};
		s.model.padConnected = true;
		s.settle();
		SetupActions a = s.press(ImGuiKey_GamepadFaceDown);
		expect(a.chooseBios && count(a) == 1, "2. A on the first focus chooses the BIOS");
		s.model.biosPath = "/bios/us.bin";
		s.model.biosName = "Saturn 1.01a (U/E)";
		s.model.biosArea = 'U';
		s.settle();
		expect(s.open, "2. the BIOS set: the screen stays");
		a = s.press(ImGuiKey_GamepadFaceDown);
		expect(a.chooseFolder && count(a) == 1, "2. the focus went to the games folder");
		a = s.press(ImGuiKey_GamepadDpadDown);
		a = s.press(ImGuiKey_GamepadFaceDown);
		expect(a.chooseDisc && count(a) == 1, "2. Down goes to the single disc");
		s.model.folders.push_back("/games");
		s.model.discsFound = 11;
		s.settle();
		expect(s.open, "2. the folder set too: the screen stays");
		s.press(ImGuiKey_GamepadDpadUp);
		a = s.press(ImGuiKey_GamepadFaceDown);
		expect(a.chooseDisc && count(a) == 1, "2. Up from the way out: the disc can still be set");
		s.model.discPath = "/games/one.cue";
		s.settle();
		expect(s.open, "2. all three set: the screen stays");
		a = s.press(ImGuiKey_GamepadStart);
		expect(a.settings && count(a) == 1, "2. Start asks for the settings");
		s.press(ImGuiKey_GamepadDpadDown);
		a = s.press(ImGuiKey_GamepadFaceDown);
		expect((a.openLibrary || a.playDisc) && count(a) == 1, "2. Down and A: the way out");
	}

	// 3. By the pointer alone, the other way round: the disc and the folder first, the BIOS last.
	{
		Screen s{app};
		s.settle();
		SetupActions a = s.click(COLUMN_X + COLUMN_W * 0.5f, GO_Y);
		expect(count(a) == 0, "3. nothing set: there is no way out to click");
		a = s.click(BUTTON_X, CARD_Y + 2.5f * ROW_H);
		expect(a.chooseDisc && count(a) == 1, "3. a click chooses the disc");
		s.model.discPath = "/games/one.cue";
		a = s.click(BUTTON_X, CARD_Y + 1.5f * ROW_H);
		expect(a.chooseFolder && count(a) == 1, "3. a click chooses the folder");
		s.model.folders.push_back("/games");
		a = s.click(COLUMN_X + COLUMN_W * 0.25f, GO_Y);
		expect(count(a) == 0 && s.open, "3. no BIOS yet: no way out");
		a = s.click(BUTTON_X, CARD_Y + 0.5f * ROW_H);
		expect(a.chooseBios && count(a) == 1, "3. a click chooses the BIOS");
		s.model.biosPath = "/bios/j1003.bin";
		s.model.biosName = "Saturn 1.003 (J)";
		s.model.biosNote = "This dump drew nothing in the emulator.";
		s.model.biosArea = 'J';
		a = s.settle();
		expect(s.open && count(a) == 0, "3. the BIOS last: the screen stays and nothing starts");
		a = s.click(COLUMN_X + COLUMN_W * 0.75f, GO_Y);
		expect(a.playDisc && count(a) == 1 && s.open, "3. the right button plays the disc");
		a = s.click(COLUMN_X + COLUMN_W * 0.25f, GO_Y);
		expect(a.openLibrary && count(a) == 1 && !s.open, "3. the left one opens the library, and the screen leaves");
		s.settle();
		expect(!s.open, "3. it doesn't come back");
	}

	// 4. A disc alone, with no folder: the whole width plays it.
	{
		Screen s{app};
		s.model.biosPath = "/bios/us.bin";
		s.model.discPath = "/games/one.cue";
		s.settle();
		const SetupActions a = s.click(COLUMN_X + COLUMN_W * 0.25f, GO_Y);
		expect(a.playDisc && count(a) == 1, "4. a BIOS and a disc: the one button plays it");
	}

	// 5. The bottom bar names a pad's buttons only while one is in use (#371).
	{
		Screen s{app};
		s.model.padConnected = true;
		s.settle();
		expect(app.hintsShown.empty(), "5. a pad plugged in and not used: no pad buttons, not \"" + app.hintsShown + "\"");
		SDL_InitSubSystem(SDL_INIT_GAMEPAD);
		SDL_VirtualJoystickDesc desc;
		SDL_INIT_INTERFACE(&desc);
		desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
		desc.vendor_id = 0x054C;                         // a PlayStation 5's
		desc.product_id = 0x0CE6;
		desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
		desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
		const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
		SDL_Gamepad* pad = id ? SDL_OpenGamepad(id) : nullptr;
		expect(pad != nullptr, "5. a virtual pad opens");
		app.hintPad = pad;
		s.settle();
		expect(app.hintsShown == "Cross Options", "5. the pad in use, by its own names: \"" + app.hintsShown + "\"");
		app.hintPad = nullptr;
		if(pad) SDL_CloseGamepad(pad);
		SDL_Quit();
	}

	ImGui_ImplNullRender_Shutdown();
	ImGui_ImplNullPlatform_Shutdown();
	ImGui::DestroyContext();
	if(failures)
	{
		std::cerr << failures << " failure(s)" << std::endl;
		return 1;
	}
	std::cout << "setup: every check passed" << std::endl;
	return 0;
}
