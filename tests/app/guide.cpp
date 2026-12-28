/**
 *    Name:         guide.cpp
 *    Description:  The pause guide driven by the pad alone, over a running game (#90, #130): the user layer on
 *                  ImGui's null backends, the real fonts and theme, only gamepad key events, and a CoreThread on a
 *                  disc written here. The dpad goes from the guide's tabs down into its body, reaches the Game
 *                  tab's Stop, and A ends the run: the way back to the gallery without a pointer, since the in-game
 *                  bar's Stop is the pointer's. B closes the guide with the game going again. On the build before,
 *                  the pad stayed on the tabs (the body wasn't NavFlattened) and the guide had no Stop. The
 *                  pointer switches the tabs too: a click on a tab's label selects it.
 *    Version:      0.2.0
 *    Created:      30-11-2026
 *    Modified:     27-12-2026 (0.2.0: the marks, #371; the icons' centres, #373), 30-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/app.h"
#include "app/core_thread.h"
#include "app/icons.h"
#include "app/test_discs.h"
#include "app/ui_theme.h"
#include "app/ui_hints.h"
#include "app/ui_user.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_null.h>
#include <ctime>

#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace saturn::app;

// The design's window, 1280x720 points, and a 60 Hz frame.
constexpr float DISPLAY_W = 1280.0f;
constexpr float DISPLAY_H = 720.0f;
constexpr float FRAME_SECONDS = 1.0f / 60.0f;
// Frames between a press and the next: ImGui moves its focus on the frame after the event.
constexpr int SETTLE_FRAMES = 3;
// Moves right along the Game tab's row before Stop is given up on: it has four buttons.
constexpr int RIGHTS = 6;
constexpr auto DEADLINE = std::chrono::seconds(60);
// A point of the scrim: the window's lower left corner, far from the 880-point panel centred in it and under the
// in-game bar, which is a window of its own along the top.
constexpr float SCRIM_X = 20.0f;
constexpr float SCRIM_Y = 700.0f;

// A BIOS that loops at its reset vector, as app_core_thread's: the SH-2 takes its PC from vector 0 and its SP
// from vector 1 at power-on (SH7604 manual, table 4.4).
constexpr size_t ROM_BYTES = 0x80000;
constexpr uint32_t CODE_AT = 0x100;
constexpr uint32_t RESET_SP = 0x06100000;
constexpr uint16_t BRA_SELF = 0xAFFE;   // BRA -2: PC + 4 - 4, itself (SH7604 manual, table 2.16)
constexpr uint16_t NOP = 0x0009;        // its delay slot

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

static std::vector<uint8_t> bootRom()
{
	std::vector<uint8_t> rom(ROM_BYTES, 0);
	auto word = [&rom](uint32_t at, uint16_t v) { rom[at] = static_cast<uint8_t>(v >> 8); rom[at + 1] = static_cast<uint8_t>(v); };
	auto longword = [&word](uint32_t at, uint32_t v) { word(at, static_cast<uint16_t>(v >> 16)); word(at + 2, static_cast<uint16_t>(v)); };
	longword(0, CODE_AT);
	longword(4, RESET_SP);
	word(CODE_AT, BRA_SELF);
	word(CODE_AT + 2, NOP);
	return rom;
}

// Waits for the core's thread to get somewhere; a thread that never does fails the test instead of hanging it.
static bool waitFor(const std::function<bool()>& ready)
{
	const auto end = std::chrono::steady_clock::now() + DEADLINE;
	while(!ready())
	{
		if(std::chrono::steady_clock::now() > end) return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return true;
}

static void frame(App& app)
{
	ImGui_ImplNull_NewFrame();
	ImGuiIO& io = ImGui::GetIO();
	io.DisplaySize = ImVec2(DISPLAY_W, DISPLAY_H);
	io.DeltaTime = FRAME_SECONDS;
	ImGui::NewFrame();
	drawUserLayer(app);
	ImGui::Render();
}

// One press of a pad button: down for a frame, up, then the frames the focus takes to settle.
static void press(App& app, ImGuiKey key)
{
	ImGuiIO& io = ImGui::GetIO();
	io.AddKeyEvent(key, true);
	frame(app);
	io.AddKeyEvent(key, false);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
}

// A click of the pointer at a point: the pointer moves there (ImGui lets the pointer hover again only after it
// moves, once the pad has driven), a frame, the button down for a frame, up, and the frames the result takes.
static void click(App& app, const ImVec2& at)
{
	ImGuiIO& io = ImGui::GetIO();
	io.AddMousePosEvent(at.x - 1.0f, at.y);
	frame(app);
	io.AddMousePosEvent(at.x, at.y);
	frame(app);
	io.AddMouseButtonEvent(0, true);
	frame(app);
	io.AddMouseButtonEvent(0, false);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
}

// Where the pad's focus is on the screen.
static ImRect focused()
{
	const ImGuiContext& g = *ImGui::GetCurrentContext();
	if(!g.NavWindow || !g.NavId) return ImRect();
	return ImGui::WindowRectRelToAbs(g.NavWindow, g.NavWindow->NavRectRel[ImGuiNavLayer_Main]);
}

static std::string where(const ImRect& r)
{
	return std::to_string((int)r.Min.x) + "," + std::to_string((int)r.Min.y) + " " + std::to_string((int)r.GetWidth()) + "x" + std::to_string((int)r.GetHeight());
}

// The id of a button of the guide's body by its label: the body is the "##tab" child of "##guide".
static ImGuiID bodyButton(const char* label)
{
	const ImGuiContext& g = *ImGui::GetCurrentContext();
	for(ImGuiWindow* w : g.Windows)
		if(std::strncmp(w->Name, "##guide/##tab", 13) == 0) return w->GetID(label);
	return 0;
}

// An icon alone is centred by what is drawn of it, and one beside words has its middle at the capitals' (#371): the X of
// the Settings page was centred by its line's box and sat up in its button.
constexpr float HALF_PIXEL = 0.51f;
constexpr float ICON_SIZES[] = { 15.0f, 17.0f, 21.86f, 34.0f };

static void iconsCentred(ImFont* font)
{
	static const char* const ICONS[] = { ICON_XMARK, ICON_GEAR, ICON_FOLDER_OPEN, ICON_ROTATE, ICON_STAR, ICON_PLAY, ICON_PAUSE, ICON_STOP,
		ICON_EXPAND, ICON_BUG, ICON_LAYER_GROUP, ICON_GAMEPAD, ICON_FLOPPY_DISK, ICON_HOUSE };
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	const ImVec2 centre(300.0f, 200.0f);
	for(const float size : ICON_SIZES)
		for(size_t i = 0; i < sizeof ICONS / sizeof ICONS[0]; i++)
		{
			const int first = dl->VtxBuffer.Size;
			theme::drawIcon(dl, font, size, centre, theme::TEXT, ICONS[i]);
			ImRect r(ImVec2(FLT_MAX, FLT_MAX), ImVec2(-FLT_MAX, -FLT_MAX));
			for(int v = first; v < dl->VtxBuffer.Size; v++) r.Add(dl->VtxBuffer[v].pos);
			const ImVec2 c = r.GetCenter();
			expect(std::fabs(c.x - centre.x) <= HALF_PIXEL && std::fabs(c.y - centre.y) <= HALF_PIXEL,
				"icon " + std::to_string(i) + " at " + std::to_string(size) + " is centred: " + std::to_string(c.x - centre.x) + ", " + std::to_string(c.y - centre.y));
		}
	ImFontBaked* baked = font->GetFontBaked(56.0f);
	const ImFontGlyph h = *baked->FindGlyph('H');
	unsigned int code = 0;
	ImTextCharFromUtf8(&code, ICON_STOP, nullptr);
	const ImFontGlyph stop = *baked->FindGlyph((ImWchar)code);
	const float off = (stop.Y0 + stop.Y1 - h.Y0 - h.Y1) * 0.5f;
	expect(std::fabs(off) <= 1.0f, "an icon beside words has its middle at the capitals', at 56 pixels: " + std::to_string(off));
}

// A virtual pad of a maker's, by its USB ids: SDL knows the names of its buttons by them.
static SDL_Gamepad* padOf(Uint16 vendor, Uint16 product)
{
	SDL_VirtualJoystickDesc desc;
	SDL_INIT_INTERFACE(&desc);
	desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
	desc.vendor_id = vendor;
	desc.product_id = product;
	desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
	desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
	const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
	return id ? SDL_OpenGamepad(id) : nullptr;
}

// The open guide names the buttons of what the player is using: a key with none, each pad's own names with one (#371).
static void hints(App& app)
{
	expect(SDL_InitSubSystem(SDL_INIT_GAMEPAD), "SDL's gamepads start");
	frame(app);
	expect(app.hintsShown == "Esc", "no pad in use: the guide names Esc alone, not \"" + app.hintsShown + "\"");
	const struct { Uint16 vendor, product; const char* what; std::string shown; } PADS[] = {
		{ 0x045E, 0x0B12, "an Xbox pad", std::string("LB RB A B ") + ICON_HOUSE },
		{ 0x054C, 0x0CE6, "a PlayStation pad", "L1 R1 Cross Circle PS" },
		{ 0x057E, 0x2009, "a Switch pad", std::string("L R B A ") + ICON_HOUSE } };
	for(const auto& p : PADS)
	{
		SDL_Gamepad* pad = padOf(p.vendor, p.product);
		expect(pad != nullptr, std::string("a virtual pad is ") + p.what);
		if(!pad) continue;
		app.pads[0] = pad;
		std::string names;
		for(const PadBinding& b : defaultPadMap().bind) names += bindingLabel(pad, b) + ",";
		expect(names.find("dp") == std::string::npos && names.find("trigger") == std::string::npos && names.find("shoulder") == std::string::npos
			&& names.find("D-pad up,") != std::string::npos, std::string(p.what) + "'s bindings are in words: " + names);
		// Plugged in and not touched, or a trigger resting at its end: still the keyboard's (Sebas, 27-12-2026: "seguis
		// dejando los botones como si estuviera un control conectado").
		SDL_Event event{};
		event.type = SDL_EVENT_GAMEPAD_ADDED;
		event.gdevice.which = SDL_GetGamepadID(pad);
		hintDevice(app, event);
		event = SDL_Event{};
		event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
		event.gaxis.which = SDL_GetGamepadID(pad);
		event.gaxis.axis = SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
		event.gaxis.value = 32767;
		hintDevice(app, event);
		frame(app);
		expect(app.hintsShown == "Esc", std::string(p.what) + " plugged in and not used: \"" + app.hintsShown + "\"");
		event = SDL_Event{};
		event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
		event.gbutton.which = SDL_GetGamepadID(pad);
		hintDevice(app, event);
		frame(app);
		expect(app.hintsShown == p.shown, std::string(p.what) + "'s names: \"" + app.hintsShown + "\"");
		event.type = SDL_EVENT_MOUSE_MOTION;
		hintDevice(app, event);
		frame(app);
		expect(app.hintsShown == "Esc", "the mouse moved: the keyboard's again");
		app.pads[0] = nullptr;
		SDL_CloseGamepad(pad);
	}
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "guide";
	fs::remove_all(folder);
	fs::create_directories(folder);
	const std::string bios = (folder / "bios.bin").string();
	const std::string disc = (folder / "game.iso").string();
	testdiscs::write(bios, bootRom());
	testdiscs::write(disc, testdiscs::image(testdiscs::header("T-0001G", "FIRST"), testdiscs::SECTOR_USER, true));

	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
	ImGui_ImplNull_Init();

	App app;
	app.fonts = theme::loadFonts(1.0f);
	theme::apply(1.0f);
	CoreThread core(nullptr);
	app.core = &core;
	std::string error;
	expect(core.start(bios, disc, 0, true, error), "the game starts: " + error);
	expect(waitFor([&core] { return core.frameCount() >= 1; }), "it runs");

	// Home opens the guide over the game, which pauses.
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	toggleGuide(app);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	expect(app.guideOpen && core.paused(), "the guide opens and the game pauses");
	const ImRect tab = focused();
	expect(tab.GetWidth() > 0.0f, "the pad's focus is in the guide (" + where(tab) + ")");
	hints(app);
	ImGui_ImplNull_NewFrame();
	ImGui::NewFrame();
	iconsCentred(app.fonts.ui);
	ImGui::Render();
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);

	// The pointer switches the tab too (Sebas, 30-11-2026: "en el menú de pausa no podés alternar las opciones con
	// el mouse"): RB puts the guide on its second tab, and a click on the first tab's label brings it back.
	press(app, ImGuiKey_GamepadR1);
	expect(app.guideTab == 1, "RB: the second tab");
	click(app, tab.GetCenter());
	expect(app.guideTab == 0, "a click on the first tab's label: the first tab again (" + where(tab) + ")");

	// The pointer's way back, from any tab: a click on the scrim outside the panel closes the guide and the game
	// goes on (Sebas, 30-11-2026: "no tenés forma de volver"). Then Home opens it again for the pad's part.
	press(app, ImGuiKey_GamepadR1);
	click(app, ImVec2(SCRIM_X, SCRIM_Y));
	expect(!app.guideOpen && !core.paused(), "a click on the scrim: the guide closes and the game goes on");
	toggleGuide(app);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	app.guideTab = 0;
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	expect(app.guideOpen && core.paused(), "Home opens the guide again");

	// Down: into the body, under the tabs. Right along the Game tab's row reaches Stop.
	press(app, ImGuiKey_GamepadDpadDown);
	const ImRect body = focused();
	expect(body.Min.y > tab.Max.y, "Down enters the guide's body (from " + where(tab) + " to " + where(body) + ")");
	const ImGuiID stop = bodyButton(ICON_STOP "  Stop");
	expect(stop != 0, "the Game tab has a Stop button");
	int rights = 0;
	while(ImGui::GetCurrentContext()->NavId != stop && rights < RIGHTS) { press(app, ImGuiKey_GamepadDpadRight); rights++; }
	expect(ImGui::GetCurrentContext()->NavId == stop, "Right reaches Stop (" + std::to_string(rights) + " moves, focus " + where(focused()) + ")");
	app.requests.stop = false;
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.requests.stop, "A on Stop asks the main loop to end the run");

	// The States tab (#137): X saves to the selected slot, Quick at first, as its hint says.
	app.settings.load((folder / "data").string());
	app.guideTab = 1;
	app.slotsStale = true;
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	const std::string quick = stateSlotPath(app.settings.folder(), core.discProduct(), STATE_SLOT_QUICK);
	expect(!fs::exists(quick), "no quick state yet");
	press(app, ImGuiKey_GamepadFaceLeft);
	bool saved = false;
	std::string message;
	expect(waitFor([&] { return core.takeStateResult(saved, message); }) && saved && fs::exists(quick), "X on the States tab saves the quick slot: " + message);

	// The head's and the cards' words, as the design writes them. The times are local, so built from a local date.
	expect(pausedLine(41288, 14 * 3600 + 5 * 60) == "Paused \xC2\xB7 frame 41,288 \xC2\xB7 14 h 05 played", "the head: " + pausedLine(41288, 14 * 3600 + 5 * 60));
	expect(pausedLine(999, -1) == "Paused \xC2\xB7 frame 999", "no time played kept: " + pausedLine(999, -1));
	const auto at = [](int day, int hour, int minute)
	{
		std::tm tm{};
		tm.tm_year = 126; tm.tm_mon = 2; tm.tm_mday = day; tm.tm_hour = hour; tm.tm_min = minute; tm.tm_isdst = -1;
		return static_cast<int64_t>(std::mktime(&tm));
	};
	expect(slotDateText(at(1, 21, 40), at(1, 23, 0)) == "Today 21:40", "today: " + slotDateText(at(1, 21, 40), at(1, 23, 0)));
	expect(slotDateText(at(0, 22, 15), at(1, 0, 5)) == "Yesterday 22:15", "yesterday, across a month: " + slotDateText(at(0, 22, 15), at(1, 0, 5)));
	expect(slotDateText(at(1, 10, 0), at(9, 10, 0)) == "2026-03-01 10:00", "older: " + slotDateText(at(1, 10, 0), at(9, 10, 0)));

	// B closes the guide, and the game it paused goes on.
	app.requests.stop = false;
	press(app, ImGuiKey_GamepadFaceRight);
	expect(!app.guideOpen && !core.paused(), "B closes the guide and the game goes on");
	const int64_t before = core.frameCount();
	expect(waitFor([&core, before] { return core.frameCount() > before; }), "frames run again after the guide");

	core.stop();
	app.core = nullptr;
	ImGui_ImplNull_Shutdown();
	ImGui::DestroyContext();
	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "guide: every check passed" << std::endl;
	return failures ? 1 : 0;
}
