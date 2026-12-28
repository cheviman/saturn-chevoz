/**
 *    Name:         gallery.cpp
 *    Description:  Drives the gallery (ui_gallery.h) with gamepad keys alone, headless, and checks what it shows.
 *    Version:      0.1.3
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.1.3: the marks, #371), 27-12-2026 (0.1.2: reading the folders again, #368), 22-12-2026 (#137: the set up screen), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_gallery.h"
#include "app/ui_theme.h"
#include "app/library.h"

#include <imgui.h>
#include "imgui_impl_null.h"

#include <cfloat>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

// The window size: the grid gets 1280 - 360 = 920 points, 5 columns of 160-point cards.
static const int WIN_W = 1280;
static const int WIN_H = 720;

// How many frames a key press lasts: 2 down, 6 up, 8 total.
static const int FRAMES_DOWN = 2;
static const int FRAMES_UP   = 6;
static const int FRAMES_TOTAL = FRAMES_DOWN + FRAMES_UP;

namespace
{
	bool g_failed = false;

	void fail(const char* what, const std::string& got)
	{
		std::printf("FAIL %s (got %s)\n", what, got.c_str());
		g_failed = true;
	}

	void checkStr(const char* what, const std::string& expected, const std::string& got)
	{
		if (expected != got)
			fail(what, got);
	}

	void checkInt(const char* what, int expected, int got)
	{
		if (expected != got)
			fail(what, std::to_string(got));
	}

	void checkBool(const char* what, bool expected, bool got)
	{
		if (expected != got)
			fail(what, got ? "true" : "false");
	}

	saturn::app::GalleryActions merge(std::vector<saturn::app::GalleryActions>& v)
	{
		saturn::app::GalleryActions a;
		for (auto& f : v)
		{
			if (!f.start.empty())
				a.start = f.start;
			if (!f.favourite.empty())
				a.favourite = f.favourite;
			a.chooseFolder    |= f.chooseFolder;
			a.settings        |= f.settings;
			a.rescan          |= f.rescan;
		}
		return a;
	}
}

int main()
{
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_DockingEnable;   // as main.cpp
	ImGui_ImplNullPlatform_Init();
	ImGui_ImplNullRender_Init();
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

	saturn::app::theme::apply(1.0f);
	saturn::app::App app;
	app.fonts = saturn::app::theme::loadFonts(1.0f);

	// Seven discs, already sorted by title as the Library gives them.
	std::vector<saturn::app::Disc> discs;
	{
		struct Def { const char* title; const char* product; const char* path; };
		Def defs[] = {
			{ "ALPHA RACING",   "T-1001G",  "/games/alpha.cue"  },
			{ "BRAVO FIGHTER",  "T-1002G",  "/games/bravo.cue"  },
			{ "CHARLIE GOLF",   "T-1003G",  "/games/charlie.cue" },
			{ "DELTA FORCE",    "T-1004G",  "/games/delta.cue"  },
			{ "ECHO NIGHTS",    "T-1005G",  "/games/echo.cue"   },
			{ "JANUS HELLO",    "JANUS",    "/games/janus_hello.cue"  },
			{ "SONIC 3D BLAST", "MK-81062", "/games/sonic.cue"  },
		};
		for (auto& d : defs)
		{
			saturn::app::Disc disc;
			disc.path     = d.path;
			disc.title    = d.title;
			disc.product  = d.product;
			disc.version  = "V1.000";
			disc.device   = "CD-1/1";
			disc.region   = "JUE";
			discs.push_back(disc);
		}
	}

	std::map<std::string, saturn::app::DiscState> states;
	{
		saturn::app::DiscState ds;
		ds.lastPlayed    = 1764400000;
		ds.playedSeconds = 600;
		states[discs[3].key()] = ds;
	}

	saturn::app::GalleryModel model;
	model.discs = discs;
	model.state = [&states](const std::string& key) -> saturn::app::DiscState {
		auto it = states.find(key);
		return it != states.end() ? it->second : saturn::app::DiscState{};
	};
	model.picture = [](const std::string&, ImVec2&) -> ImTextureID { return ImTextureID_Invalid; };
	model.now = 1764500000;
	model.padConnected = true;

	saturn::app::GalleryState state;

	// Keep the mouse away for the whole run.
	io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);

	auto frame = [&]() -> saturn::app::GalleryActions {
		ImGui_ImplNullPlatform_NewFrame();
		ImGui_ImplNullRender_NewFrame();
		io.DisplaySize = ImVec2(WIN_W, WIN_H);
		ImGui::NewFrame();
		saturn::app::GalleryActions a =
			saturn::app::drawGallery(app, state, model,
				ImGui::GetFontSize() / saturn::app::theme::FONT_SIZE);
		ImGui::Render();
		return a;
	};

	auto press = [&](ImGuiKey key) -> saturn::app::GalleryActions {
		io.AddKeyEvent(key, true);
		std::vector<saturn::app::GalleryActions> acts;
		for (int i = 0; i < FRAMES_TOTAL; i++)
		{
			if (i == FRAMES_DOWN)
				io.AddKeyEvent(key, false);
			acts.push_back(frame());
		}
		saturn::app::GalleryActions a = merge(acts);
		// Apply the favourite to states, as the main loop does.
		if (!a.favourite.empty())
			states[a.favourite].favourite = !states[a.favourite].favourite;
		return a;
	};

	// 1. Three idle frames.
	for (int i = 0; i < 3; i++)
		frame();
	checkStr("1. focusedTitle", "ALPHA RACING", state.focusedTitle);
	checkInt("1. shown", 7, state.shown);
	// 1b. The pad's first press is A, before any move: it starts the focused card (it did nothing, 30-11-2026).
	checkStr("1b. the first A starts the first card", discs[0].path, press(ImGuiKey_GamepadFaceDown).start);

	// 2. DpadRight.
	press(ImGuiKey_GamepadDpadRight);
	checkStr("2. focusedTitle", "BRAVO FIGHTER", state.focusedTitle);

	// 3. DpadDown (row 0 col 1 → row 1 col 1 = SONIC 3D BLAST).
	press(ImGuiKey_GamepadDpadDown);
	checkStr("3. focusedTitle", "SONIC 3D BLAST", state.focusedTitle);

	// 4. FaceUp (Y): toggle favourite on SONIC.
	{
		auto a = press(ImGuiKey_GamepadFaceUp);
		checkStr("4. favourite", discs[6].key(), a.favourite);
		checkBool("4. states[SONIC].favourite", true, states[discs[6].key()].favourite);
	}

	// 5. R1 → TAB_FAVOURITES.
	press(ImGuiKey_GamepadR1);
	checkInt("5. tab", saturn::app::TAB_FAVOURITES, state.tab);
	checkInt("5. shown", 1, state.shown);
	checkStr("5. focusedTitle", "SONIC 3D BLAST", state.focusedTitle);

	// 6. R1 → TAB_RECENT.
	press(ImGuiKey_GamepadR1);
	checkInt("6. tab", saturn::app::TAB_RECENT, state.tab);
	checkInt("6. shown", 1, state.shown);
	checkStr("6. focusedTitle", "DELTA FORCE", state.focusedTitle);

	// 7. R1 → TAB_TEST.
	press(ImGuiKey_GamepadR1);
	checkInt("7. tab", saturn::app::TAB_TEST, state.tab);
	checkInt("7. shown", 1, state.shown);
	checkStr("7. focusedTitle", "JANUS HELLO", state.focusedTitle);

	// 8. R1 → TAB_ALL (wraps).
	press(ImGuiKey_GamepadR1);
	checkInt("8. tab", saturn::app::TAB_ALL, state.tab);
	checkInt("8. shown", 7, state.shown);

	// 9. Back → on-screen keyboard opens.
	press(ImGuiKey_GamepadBack);
	checkBool("9. keyboardOpen", true, state.keyboardOpen);

	// 10. Type "SO": rows "ABCDEFGHIJKLM" / "NOPQRSTUVWXYZ" / "0123456789-.'"
	//     A → Down (N) → Right×5 (S) → A (type S) → Left×4 (O) → A (type O).
	press(ImGuiKey_GamepadDpadDown);
	press(ImGuiKey_GamepadDpadRight);
	press(ImGuiKey_GamepadDpadRight);
	press(ImGuiKey_GamepadDpadRight);
	press(ImGuiKey_GamepadDpadRight);
	press(ImGuiKey_GamepadDpadRight);
	press(ImGuiKey_GamepadFaceDown);
	press(ImGuiKey_GamepadDpadLeft);
	press(ImGuiKey_GamepadDpadLeft);
	press(ImGuiKey_GamepadDpadLeft);
	press(ImGuiKey_GamepadDpadLeft);
	press(ImGuiKey_GamepadFaceDown);
	checkStr("10. search", "SO", state.search);

	// 11. Start → keyboard closes, grid filters to 1, focus lands on SONIC.
	press(ImGuiKey_GamepadStart);
	checkBool("11. keyboardOpen", false, state.keyboardOpen);
	checkInt("11. shown", 1, state.shown);
	frame();
	frame();
	checkStr("11. focusedTitle", "SONIC 3D BLAST", state.focusedTitle);

	// 12. FaceDown (A) → start the game.
	{
		auto a = press(ImGuiKey_GamepadFaceDown);
		checkStr("12. start", "/games/sonic.cue", a.start);
	}

	// 13. FaceRight (B) → clear search, back to all.
	press(ImGuiKey_GamepadFaceRight);
	checkStr("13. search", "", state.search);
	checkInt("13. shown", 7, state.shown);

	// 14. Helper text functions.
	checkStr("14. playedText(600)", "10 min", saturn::app::playedText(600));
	checkStr("14. playedText(50700)", "14 h 05", saturn::app::playedText(50700));
	checkStr("14. lastPlayedText(0, now)", "Never", saturn::app::lastPlayedText(0, 1764500000));

	// 15. The mouse alone (#90 asks for the pad and the mouse; Sebas, 29-11-2026: "no puedo hacer opciones con el
	// mouse"). Points from the design's sizes at 1280x720: the grid starts under the 64-point top bar, its first row's
	// cards at x = 24 + column * 178, y = 64 + 20 + 13 + 16; a card is 160 by 245. Play is the details' first action,
	// at x 940 and y 64 + 440, 44 high.
	auto click = [&](float x, float y, bool twice) -> saturn::app::GalleryActions {
		std::vector<saturn::app::GalleryActions> acts;
		io.AddMousePosEvent(x, y);
		acts.push_back(frame());
		for(int n = 0; n < (twice ? 2 : 1); n++)
		{
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
			acts.push_back(frame());
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			acts.push_back(frame());
		}
		acts.push_back(frame());
		return merge(acts);
	};
	const float cardY = 64 + 20 + 13 + 16 + 100;
	saturn::app::GalleryActions m = click(24 + 2 * 178 + 80, cardY, false);
	checkStr("15. a click selects CHARLIE GOLF", discs[2].path, state.selectedPath);
	checkStr("15. a click doesn't start", "", m.start);
	m = click(24 + 3 * 178 + 80, cardY, true);
	checkStr("15. a double click starts DELTA FORCE", "/games/delta.cue", m.start);
	m = click(24 + 1 * 178 + 80, cardY, false);
	m = click(1000, 64 + 440 + 22, false);
	checkStr("15. Play starts the selected BRAVO FIGHTER", "/games/bravo.cue", m.start);
	m = click(1280 - 24 - 84 - 24 - 38 - 24 - 38 - 140, 32, false);
	checkInt("15. a click on the search opens the keyboard", 1, state.keyboardOpen ? 1 : 0);

	// 16. Hovering: the pointer moved onto a card keeps it selected while it stands still, though the pad's focus
	// was on another (Sebas, 29-11-2026: it flickered back to the card selected before).
	for(int i = 0; i < 3; i++) frame();
	press(ImGuiKey_GamepadFaceRight);                   // the search's keyboard closes; the grid takes the focus
	io.AddMousePosEvent(24 + 2 * 178 + 80, cardY);      // onto CHARLIE GOLF
	frame();
	for(int i = 0; i < 10; i++) frame();                 // standing still
	checkStr("16. the hovered card stays selected", discs[2].path, state.selectedPath);

	// 17. The gallery asks for the Settings page (#91; main.cpp opens it): with Start, and with a click on the gear,
	// the button left of the pad's outline (about 84 points wide).
	checkInt("17. Start asks for the settings", 1, press(ImGuiKey_GamepadStart).settings ? 1 : 0);
	m = click(1280 - 24 - 84 - 24 - 19, 32, false);
	checkInt("17. a click on the gear asks for the settings", 1, m.settings ? 1 : 0);

	// 18. The gallery isn't drawn while the Settings page or a game covers it; when it comes back, ImGui gives its
	// window a first focus of its own on the first card, and the card left must keep the selection and the focus.
	io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
	press(ImGuiKey_GamepadFaceRight);
	press(ImGuiKey_GamepadDpadRight);
	const std::string left = state.focusedTitle;
	checkStr("18. the card left", "DELTA FORCE", left);
	for(int round = 0; round < 2; round++)
	{
		for(int i = 0; i < 5; i++)
		{
			ImGui_ImplNullPlatform_NewFrame();
			ImGui_ImplNullRender_NewFrame();
			io.DisplaySize = ImVec2(WIN_W, WIN_H);
			ImGui::NewFrame();
			ImGui::Begin("over");
			ImGui::Button("a button");
			ImGui::End();
			ImGui::Render();
		}
		for(int i = 0; i < 5; i++) frame();
		checkStr("18. back on the card left", left, state.focusedTitle);
		checkStr("18. the card left is the one selected", discs[3].path, state.selectedPath);
	}

	// 19. Two copies of one game (a .cue and a .chd of the same disc: one product, version, device and title, so one
	// Disc::key()) are two cards, and selecting one lights that one alone (Sebas, 30-11-2026: "cuando te parás en la
	// anteúltima, marca la última": both X-MEN VS STREET FIGHTER cards lit up together).
	{
		saturn::app::Disc copy = discs[0];
		copy.path = "/games/alpha.chd";
		model.discs.push_back(copy);
		for(int i = 0; i < 3; i++) frame();
		click(24 + 80, cardY, false);
		checkStr("19. a click selects the first copy", discs[0].path, state.selectedPath);
		checkInt("19. one card is lit, not the copy too", 1, state.litCards);
		checkStr("19. the copies share one key", discs[0].key(), copy.key());
	}

	// 20. Reading the folders again (#368): the button left of the folder's, and F5. The grid empties while the scan
	// runs, and the disc that was selected is selected again once it ends, with a new one before it.
	{
		click(24 + 3 * 178 + 80, cardY, false);
		const std::string chosen = state.selectedPath;
		const std::vector<saturn::app::Disc> before = model.discs;
		io.AddMousePosEvent(1280 - 24 - 84 - 24 - 38 - 24 - 38 - 8 - 19, 32);
		frame();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		frame();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		m = frame();
		checkInt("20. a click on the arrows asks for a new scan", 1, m.rescan && !m.chooseFolder && !m.settings ? 1 : 0);
		model.discs.clear();                             // as main.cpp: the scan runs from the frame that asked for it
		model.scanning = true;
		io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
		for(int i = 0; i < 3; i++) frame();
		saturn::app::Disc added = before[0];
		added.path = "/games/aardvark.cue";
		added.title = "AARDVARK";
		model.discs.push_back(added);
		for(int i = 0; i < 3; i++) frame();
		model.discs.insert(model.discs.end(), before.begin(), before.end());
		model.scanning = false;
		for(int i = 0; i < 5; i++) frame();
		checkStr("20. the disc selected before is selected again", chosen, state.selectedPath);
		checkInt("20. F5 asks for it too", 1, press(ImGuiKey_F5).rescan ? 1 : 0);
	}

	// 21. The bottom bar names a pad's buttons only while one is in use (#371): the model has had a pad connected all along.
	{
		frame();
		checkStr("21. a pad plugged in and not used: no pad buttons", "", app.hintsShown);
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
		checkInt("21. a virtual pad opens", 1, pad ? 1 : 0);
		app.hintPad = pad;
		frame();
		checkStr("21. the pad in use, by its own names", "Cross Square Triangle Circle Options Create L1 R1", app.hintsShown);
		app.hintPad = nullptr;
		frame();
		checkStr("21. the mouse again: none", "", app.hintsShown);
		if(pad) SDL_CloseGamepad(pad);
		SDL_Quit();
	}

	ImGui_ImplNullRender_Shutdown();
	ImGui_ImplNullPlatform_Shutdown();
	ImGui::DestroyContext();

	if (g_failed)
		return 1;
	std::printf("gallery: all passed\n");
	return 0;
}
