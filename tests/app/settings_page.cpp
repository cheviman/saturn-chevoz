/**
 *    Name:         settings_page.cpp
 *    Description:  The Settings page driven by the pad alone (#91): ImGui's null backends, the real fonts and
 *                  theme, and only gamepad key events. The pad opens and walks the sections, sets a toggle, a
 *                  picker and a segmented choice, closes the page with B, and what it set reads back from a second
 *                  Settings over the same folder (a restart). Every section is drawn once with ImGui's assertions
 *                  on (imgui_test_config.h). In the Library section the pad removes a folder and turns the covers'
 *                  downloads on, and library.ini, where #90 first kept them, is taken over once (#90).
 *                  Every other item of the page is set too, over a running game with a virtual pad on port 1, and read
 *                  back after a restart: the sound, the controller's kind and bindings, backup RAM, region and BIOS,
 *                  cartridge, the folder list that stands for the system's file window, and a game's own value,
 *                  which shows for that game only.
 *    Version:      0.3.2
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (the GPU rows and a settings.ini saved before, #382), 27-12-2026 (0.3.2: the marks, #371; the X's place, #373), 27-12-2026 (0.3.1: the X, #369; the frame rate in the title, #370), 26-12-2026 (0.3.0: every item, and the per-game override through the page, #91), 29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/app.h"
#include "app/covers.h"
#include "app/pad_input.h"
#include "app/library.h"
#include "app/player_settings.h"
#include "app/ui_settings.h"
#include "app/ui_theme.h"
#include "app/ui_user.h"
#include "test_discs.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_null.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace saturn::app;

// The design's window, 1280x720 points (local/ui.pen's frames), and a 60 Hz frame.
constexpr float DISPLAY_W = 1280.0f;
constexpr float DISPLAY_H = 720.0f;
constexpr float FRAME_SECONDS = 1.0f / 60.0f;
// Frames between a press and the next: ImGui moves its focus on the frame after the event, and a closed popup
// leaves on the one after.
constexpr int SETTLE_FRAMES = 3;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

static void frame(App& app)
{
	// After the null backend's NewFrame, which sets its own 1920x1080.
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

// A scan looks at the folders on a thread of its own.
static void waitScan(const Library& library)
{
	while(library.scanning()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

// Where the pad's focus is on the screen, so a press is made on the row meant: the section's rows include buttons
// that open the system's file browser, which a test must not press.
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

// library.ini (#90's first settings file) is taken over once: its folders, downloads and BIOS go to settings.ini, a
// BIOS already chosen there stays, and a folder removed later doesn't come back from the old file.
static void importCheck(const fs::path& folder)
{
	fs::create_directories(folder);
	{
		std::ofstream old(folder / "library.ini", std::ios::binary);
		old << "folder=D:/one = two\r\nfolder=/games/saturn\r\ndownloads=1\r\nbios=old.bin\r\n";
	}
	const std::vector<std::string> both = { "D:/one = two", "/games/saturn" };
	Settings first;
	expect(first.load(folder.string()) && libraryFolders(first).empty(), "an empty settings.ini beside library.ini");
	expect(importLibraryIni(first), "library.ini is taken over");
	expect(libraryFolders(first) == both, "its folders, in order");
	expect(first.getBool(KEY_DOWNLOADS, false), "its downloads");
	expect(first.get(KEY_BIOS, "") == "old.bin", "its BIOS");
	expect(first.save(), "settings.ini is written with them");
	expect(fs::exists(folder / "library.ini"), "library.ini stays where it was");

	App app;
	expect(app.settings.load(folder.string()), "settings.ini reads back after the import");
	expect(!importLibraryIni(app.settings) && libraryFolders(app.settings) == both, "library.ini is taken over only once");
	setLibraryFolders(app, {});
	expect(libraryFolders(app.settings).empty() && !importLibraryIni(app.settings), "an emptied library isn't filled from library.ini again");
	setLibraryFolders(app, { "bad\nname", "good" });
	expect(libraryFolders(app.settings) == std::vector<std::string>({ "good" }) && !app.notice.empty(), "a line break in a folder's name is refused, and said");
	std::vector<std::string> many;
	for(int i = 1; i <= 12; i++) many.push_back("folder " + std::to_string(i));
	setLibraryFolders(app, many);
	expect(libraryFolders(app.settings) == many, "twelve folders keep their order");

	const fs::path chosen = folder / "chosen";
	fs::create_directories(chosen);
	{
		std::ofstream old(chosen / "library.ini", std::ios::binary);
		old << "bios=old.bin\n";
	}
	Settings kept;
	expect(kept.load(chosen.string()), "settings.ini for a BIOS of its own");
	kept.set(KEY_BIOS, "mine.bin", false);
	expect(importLibraryIni(kept) && kept.get(KEY_BIOS, "") == "mine.bin", "a BIOS already chosen stays");
}

// The side bar's width in points (ui_settings.cpp's NAV_WIDTH): what is right of it is the section's rows.
constexpr float NAV_WIDTH = 280.0f;
// The Library's rows: a button's height and the row's padding around it (BUTTON_HEIGHT and ROW_PAD_Y twice, 36 and
// 28). A switch's whole row is a button, hundreds of points wide; every other button of the section is far narrower.
constexpr float ROW_STEP = 64.0f;
constexpr float SWITCH_WIDTH = 400.0f;
constexpr int LEFTS = 4;   // more than the controls any row has left of its first one

// Closed and opened again on another section, the page shows that one, though ImGui remembers the name that had the
// focus. There, with Right on its name, or A, the pad enters its rows whatever height they are at, and Left brings it
// back to its name, not to the name level with the row. SAROO has no rows.
static void enterCheck(App& app)
{
	for(ImGuiKey enter : { ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadFaceDown })
		for(int n = 0; n < SECTION_COUNT; n++)
		{
			// Down the sections, then up them: the name focused before is above the new one, then below it.
			const int section = enter == ImGuiKey_GamepadDpadRight ? n : SECTION_COUNT - 1 - n;
			const std::string which = "section " + std::to_string(section) + (enter == ImGuiKey_GamepadDpadRight ? " by Right" : " by A");
			closeSettingsPage(app);
			for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
			openSettingsPage(app, section);
			for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
			const ImRect name = focused();
			expect(app.settingsSection == section && name.Max.x <= NAV_WIDTH, which + ": the page opens on it with its name focused (section "
				+ std::to_string(app.settingsSection) + ", focus " + where(name) + ")");
			if(section == SECTION_SAROO) continue;
			press(app, enter);
			const ImRect row = focused();
			expect(row.Min.x >= NAV_WIDTH && app.settingsSection == section, which + ": its rows are entered (focus " + where(row) + ")");
			// Past the controls left of the first one, where a row has several (Controllers' top row).
			for(int i = 0; i < LEFTS && focused().Min.x >= NAV_WIDTH; i++) press(app, ImGuiKey_GamepadDpadLeft);
			const ImRect back = focused();
			expect(app.settingsSection == section && back.Min.x == name.Min.x && back.Min.y == name.Min.y,
				which + ": Left goes back to its name (section " + std::to_string(app.settingsSection) + ", focus " + where(back) + ", the name " + where(name) + ")");
		}
}

// The Library section by the pad alone (#90): the first of two folders removed, the covers' downloads turned on.
static void libraryCheck(App& app, const fs::path& folder)
{
	const fs::path games = folder / "games", more = folder / "more";
	fs::create_directories(games);
	fs::create_directories(more);
	Library library((folder / "library").string() + "/");
	Covers covers(library);
	app.library = &library;
	app.covers = &covers;
	app.requests.saveSettings = false;
	setLibraryFolders(app, { games.string(), more.string() });
	waitScan(library);
	enterCheck(app);

	// The first row is the first folder's, its one button "Remove"; the rows are ROW_STEP apart.
	closeSettingsPage(app);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	openSettingsPage(app, SECTION_LIBRARY);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	press(app, ImGuiKey_GamepadDpadRight);
	const ImRect first = focused();
	press(app, ImGuiKey_GamepadDpadDown);
	const ImRect second = focused();
	expect(second.Min.y - first.Min.y == ROW_STEP && second.GetWidth() == first.GetWidth(), "the second folder's Remove is under the first's ("
		+ where(first) + ", " + where(second) + ")");
	press(app, ImGuiKey_GamepadDpadUp);
	expect(focused().Min.y == first.Min.y, "up, the first folder's again");
	press(app, ImGuiKey_GamepadFaceDown);
	waitScan(library);
	const std::vector<std::string> left = { more.string() };
	expect(libraryFolders(app.settings) == left && library.folders == left, "A on the first folder's Remove takes that one out ("
		+ std::to_string(library.folders.size()) + " left)");
	expect(fs::exists(games), "its files stay on the disk");

	// Down from the folder left: "Add a folder" (its A only asks for the dialog, which the main loop opens),
	// "Look again", then the downloads' switch, a whole row: wider than any button, so it is known before A is pressed.
	press(app, ImGuiKey_GamepadDpadLeft);
	press(app, ImGuiKey_GamepadDpadRight);
	expect(focused().Min.y == first.Min.y, "Right on Library's name is back on its first row (" + where(focused()) + ")");
	press(app, ImGuiKey_GamepadDpadDown);
	app.requests.chooseLibrary = false;
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.requests.chooseLibrary, "A on the second row asks for a folder to add (" + where(focused()) + ")");
	app.requests.chooseLibrary = false;
	press(app, ImGuiKey_GamepadDpadDown);
	press(app, ImGuiKey_GamepadDpadDown);
	const ImRect toggle = focused();
	expect(app.hintsShown == "Esc", "no pad in use: the page names Esc, not \"" + app.hintsShown + "\"");
	expect(toggle.GetWidth() >= SWITCH_WIDTH, "two rows down, with no row for a gamepad that isn't there, the downloads' switch (" + where(toggle) + ")");
	expect(!library.downloads, "downloads are off until then");
	// The library is one for every game: even with the page writing a game's values, the switch writes the global one.
	app.settings.setGame("T-1234G");
	if(toggle.GetWidth() >= SWITCH_WIDTH) press(app, ImGuiKey_GamepadFaceDown);
	expect(library.downloads && app.settings.getBool(KEY_DOWNLOADS, false), "A turns the covers' downloads on");
	expect(!app.settings.gameOverrides(KEY_DOWNLOADS), "the switch isn't the game's");
	app.settings.setGame("");
	expect(app.requests.saveSettings && app.settings.save(), "the library's settings are written");
	Settings restart;
	expect(restart.load(folder.string()) && libraryFolders(restart) == left && restart.getBool(KEY_DOWNLOADS, false),
		"the folder left and the downloads survive a restart");
	app.library = nullptr;
	app.covers = nullptr;
}

// A boot ROM that only loops (core_thread.cpp's), so a game can run under the page.
static std::vector<uint8_t> loopingRom()
{
	std::vector<uint8_t> rom(0x80000, 0);
	auto word = [&rom](uint32_t at, uint16_t v) { rom[at] = static_cast<uint8_t>(v >> 8); rom[at + 1] = static_cast<uint8_t>(v); };
	word(2, 0x0100);                        // the reset PC, 00000100H
	word(4, 0x0610);                        // the reset SP, 06100000H
	word(0x100, 0xAFFE);                    // BRA itself (SH7604 manual, table 2.16)
	word(0x102, 0x0009);                    // its delay slot
	return rom;
}

// A Saturn BIOS to list: 512 KB with the header's "BTR" at 800H (bios_check.h).
static std::vector<uint8_t> listedBios()
{
	std::vector<uint8_t> rom(0x80000, 0);
	const char* head = "BTR_1.000     U";
	for(size_t i = 0; head[i]; i++) rom[0x800 + i] = static_cast<uint8_t>(head[i]);
	return rom;
}

// The page on `section`, the pad's focus on its first row.
static void enter(App& app, int section)
{
	closeSettingsPage(app);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	openSettingsPage(app, section);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	press(app, ImGuiKey_GamepadDpadRight);
}

static void down(App& app, int rows)
{
	for(int i = 0; i < rows; i++) press(app, ImGuiKey_GamepadDpadDown);
}

// A segmented row that has the focus: the segment to the right chosen, or to the left when the focus is on the last.
static void chooseOther(App& app, const char* key, const char* fallback)
{
	const std::string before = app.settings.get(key, fallback);
	press(app, ImGuiKey_GamepadDpadRight);
	press(app, ImGuiKey_GamepadFaceDown);
	if(app.settings.get(key, fallback) == before)
	{
		press(app, ImGuiKey_GamepadDpadLeft);
		press(app, ImGuiKey_GamepadFaceDown);
	}
	expect(app.settings.get(key, fallback) != before, std::string("the pad changes ") + key + " from " + before
		+ " (focus " + where(focused()) + ")");
}

// A slider that has the focus: A takes it, left moves it, A lets it go.
static void slideDown(App& app, const char* key, int fallback)
{
	const int before = app.settings.getInt(key, fallback);
	press(app, ImGuiKey_GamepadFaceDown);
	for(int i = 0; i < 3; i++) press(app, ImGuiKey_GamepadDpadLeft);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settings.getInt(key, fallback) < before, std::string("A and left move ") + key + " down from "
		+ std::to_string(before) + " (" + std::to_string(app.settings.getInt(key, fallback)) + ")");
	expect(app.settingsPageOpen && app.settingsSection >= 0, "and the page stays open");
}

// A pad event as SDL gives it, to the Controllers section's waiting binding.
static bool pressHost(App& app, SDL_JoystickID id, SDL_GamepadButton button)
{
	SDL_Event event = {};
	event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
	event.gbutton.which = id;
	event.gbutton.button = static_cast<uint8_t>(button);
	return captureBinding(app, event);
}

// The two GPU rows of Video say they only show the picture (#382), and a settings.ini saved before they were
// reworded still loads: the keys and values are those, written here as that file has them.
static void gpuRowsCheck(App& app, const fs::path& folder)
{
	const fs::path old = folder / "gpu-rows";
	fs::create_directories(old);
	std::ofstream(old / "settings.ini") << "video.gpu_backend = vulkan\nvideo.gpu_adapter = warp\n";
	const Settings before = app.settings;
	expect(app.settings.load(old.string()), "a settings.ini saved before loads");
	applySettings(app);
	expect(app.present.gpuBackend == "vulkan" && app.present.gpuAdapter == "warp",
		"its GPU backend and adapter are still taken (" + app.present.gpuBackend + ", " + app.present.gpuAdapter + ")");

	openSettingsPage(app, SECTION_VIDEO);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	// The page's text, as ImGui logs what it renders: the rows' labels and help lines.
	ImGui_ImplNull_NewFrame();
	ImGui::NewFrame();
	ImGui::LogToBuffer();
	drawUserLayer(app);
	const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
	ImGui::LogFinish();
	ImGui::Render();
	// The log breaks a wrapped line where the page does, so the words are compared with every break as one space.
	std::string words;
	for(const char c : text)
		if(c != '\n' && c != '\r' && c != ' ') words += c;
		else if(!words.empty() && words.back() != ' ') words += ' ';
	const auto times = [&words](const std::string& what)
	{
		int n = 0;
		for(size_t at = words.find(what); at != std::string::npos; at = words.find(what, at + 1)) n++;
		return n;
	};
#ifdef _WIN32
	const int rows = 2;
	expect(times("Window's GPU adapter") == 1, "the adapter's row is the window's:\n" + words);
#else
	const int rows = 1;
#endif
	expect(times("Window's GPU backend") == 1, "the backend's row is the window's:\n" + words);
	expect(times("shows the finished picture in the window; the game's speed doesn't depend on it") == rows,
		"each GPU row says the game's speed doesn't depend on it:\n" + words);
	closeSettingsPage(app);
	app.settings = before;
	applySettings(app);
}

// Every item the other checks don't set, from the pad alone, read back by a second Settings (#91).
static void everyItemCheck(App& app, const fs::path& folder)
{
	const fs::path games = folder / "items";
	const std::string bios = (games / "bios.bin").string(), disc = (games / "game.iso").string();
	testdiscs::write(bios, loopingRom());
	testdiscs::write(disc, testdiscs::image(testdiscs::header("T-0001G", "FIRST"), testdiscs::SECTOR_USER, true));
	CoreThread core(nullptr);
	app.core = &core;
	std::string error;
	expect(core.start((bios), disc, 0, true, error), "a game runs under the page: " + error);
	core.setPaused(true);

	SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
	expect(SDL_InitSubSystem(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_GAMEPAD), "SDL's audio and gamepads start");
	SDL_VirtualJoystickDesc desc;
	SDL_INIT_INTERFACE(&desc);
	desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
	desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
	desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
	desc.name = "test pad";
	const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
	app.pads[0] = id ? SDL_OpenGamepad(id) : nullptr;
	expect(app.pads[0] != nullptr, "a virtual pad is port 1's");
	frame(app);
	openSettingsPage(app, SECTION_VIDEO);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	expect(app.hintsShown == "Esc", "a pad plugged in and not used: Esc, not \"" + app.hintsShown + "\"");
	app.hintPad = app.pads[0];
	frame(app);
	expect(app.hintsShown == "B", "the pad in use: B, not \"" + app.hintsShown + "\"");
	app.hintPad = nullptr;
	closeSettingsPage(app);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);

	// Video: the filter, then the vsync group (the four rows above are main()'s).
	enter(app, SECTION_VIDEO);
	down(app, 4);
	chooseOther(app, KEY_FILTER, "nearest");
	down(app, 1);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settings.getBool(KEY_TITLE_RATE, false), "A on the Frames per second row turns it on");
	down(app, 1);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(!app.settings.getBool(KEY_VSYNC, true), "A on the Vsync row turns it off");
	down(app, 1);
	chooseOther(app, KEY_GPU_BACKEND, "auto");
#ifdef _WIN32
	down(app, 1);
	chooseOther(app, KEY_GPU_ADAPTER, "auto");
#endif
	expect(!app.present.gpuDraws, "the processor draws the picture to begin with (#383)");
	down(app, 1);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settings.getBool(KEY_GPU_DRAWS, false) && app.present.gpuDraws, "A on the last Video row gives it to the GPU");
	press(app, ImGuiKey_GamepadFaceDown);
	expect(!app.settings.getBool(KEY_GPU_DRAWS, true) && !app.present.gpuDraws, "and again back to the processor");

	// Audio: the device's picker (A opens it, down, A), volume and latency.
	enter(app, SECTION_AUDIO);
	const std::string device = app.settings.get(KEY_AUDIO_DEVICE, "");
	press(app, ImGuiKey_GamepadFaceDown);
	press(app, ImGuiKey_GamepadDpadDown);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settings.get(KEY_AUDIO_DEVICE, "") != device, "the Device picker chooses one ("
		+ app.settings.get(KEY_AUDIO_DEVICE, "") + ")");
	down(app, 1);
	slideDown(app, KEY_VOLUME, VOLUME_MAX);
	down(app, 1);
	slideDown(app, KEY_LATENCY, 3);

	if(app.pads[0])
	{
		const std::string guid = padGuid(app.pads[0]);
		app.padMaps[0] = loadPadMap(app.settings, guid);
		// Controllers: the port switch is the first thing, the device's kind under it, the bindings under that.
		enter(app, SECTION_CONTROLLERS);
		press(app, ImGuiKey_GamepadDpadRight);
		press(app, ImGuiKey_GamepadFaceDown);
		expect(app.controllersPort == 1, "right and A: port 2 (" + where(focused()) + ")");
		press(app, ImGuiKey_GamepadDpadLeft);
		press(app, ImGuiKey_GamepadFaceDown);
		expect(app.controllersPort == 0, "left and A: port 1 again");
		down(app, 1);
		press(app, ImGuiKey_GamepadDpadRight);
		press(app, ImGuiKey_GamepadFaceDown);
		expect(app.padMaps[0].kind != PAD_KIND_PAD, "the pad chooses the device's kind (" + where(focused()) + ")");
		const PadKind kind = app.padMaps[0].kind;
		down(app, 1);
		for(int i = 0; i < 3; i++) press(app, ImGuiKey_GamepadDpadLeft);
		if(app.settingsInRows == false) press(app, ImGuiKey_GamepadDpadRight);
		press(app, ImGuiKey_GamepadFaceDown);
		expect(app.padCapture >= 0, "A on a binding's row waits for a press (" + where(focused()) + ")");
		const int binding = app.padCapture;
		if(binding >= 0)
		{
			expect(pressHost(app, id, SDL_GAMEPAD_BUTTON_NORTH) && app.padCapture < 0, "the next press is the binding");
			expect(loadPadMap(app.settings, guid).bind[binding].button == SDL_GAMEPAD_BUTTON_NORTH, "and is saved for the device");
		}
		Settings pads;
		expect(app.settings.save() && pads.load(folder.string()) && loadPadMap(pads, guid).kind == kind
			&& (binding < 0 || loadPadMap(pads, guid).bind[binding].button == SDL_GAMEPAD_BUTTON_NORTH),
			"the kind and the binding survive a restart");
	}

	// Backup RAM and Expansion: one choice each. BIOS and region: the region, its third row.
	enter(app, SECTION_BACKUP);
	chooseOther(app, KEY_BACKUP_MODE, "per-game");
	enter(app, SECTION_EXPANSION);
	chooseOther(app, KEY_CART, CART_BY_DISC);
	enter(app, SECTION_BIOS);
	down(app, 2);
	chooseOther(app, KEY_REGION, "bios");
	enter(app, SECTION_LOG);
	app.requests.openLogFolder = false;
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.requests.openLogFolder, "A in Log asks for the log's folder");
	app.requests.openLogFolder = false;

	// The first BIOS without the system's file window: "Browse", up a folder, into the other one, "Use".
	const fs::path bioses = games / "tree" / "bioses", other = games / "tree" / "other";
	fs::create_directories(other);
	testdiscs::write(bioses / "sega.bin", listedBios());
	const std::string chosen = app.biosPath;
	app.biosPath = (other / "gone.bin").string();
	enter(app, SECTION_BIOS);
	down(app, 1);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.browse == App::BROWSE_BIOS && fs::path(app.browseFolder) == other, "Browse lists the BIOS's folder (" + app.browseFolder + ")");
	press(app, ImGuiKey_GamepadFaceDown);
	expect(fs::path(app.browseFolder) == games / "tree", "A on Up goes up (" + app.browseFolder + ")");
	down(app, 1);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(fs::path(app.browseFolder) == bioses, "the first folder's Open goes into it (" + app.browseFolder + ")");
	down(app, 1);
	app.requests.useBios.clear();
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.browse == App::BROWSE_NONE && fs::u8path(app.requests.useBios) == bioses / "sega.bin",
		"Use asks for that BIOS (" + app.requests.useBios + ")");
	app.requests.useBios.clear();
	app.biosPath = chosen;
	// B in the list goes back to the section, not out of the page.
	enter(app, SECTION_BIOS);
	down(app, 1);
	press(app, ImGuiKey_GamepadFaceDown);
	press(app, ImGuiKey_GamepadFaceRight);
	expect(app.settingsPageOpen && app.browse == App::BROWSE_NONE, "B leaves the list and stays on the page");

	// And a library folder, with no library to hand: rows Add a folder (the system's), then Browse.
	Library library((games / "library").string() + "/");
	app.library = &library;
	setLibraryFolders(app, { other.string() });
	waitScan(library);
	enter(app, SECTION_LIBRARY);
	down(app, 2);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.browse == App::BROWSE_LIBRARY, "Browse in Library lists folders (" + where(focused()) + ")");
	press(app, ImGuiKey_GamepadFaceDown);   // Up
	down(app, 1);
	press(app, ImGuiKey_GamepadFaceDown);   // "This folder", Add
	waitScan(library);
	const std::vector<std::string> added = libraryFolders(app.settings);
	expect(added.size() == 2 && fs::u8path(added[1]) == games / "tree", "Add puts the folder shown in the library ("
		+ std::to_string(added.size()) + ")");
	app.library = nullptr;

	// A game's own value: with the scope on the running game, the Vsync row writes that game's section only.
	closeSettingsPage(app);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	app.settings.setGame("T-0001G");
	openSettingsPage(app, SECTION_VIDEO);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	// The scope switch is above the sections' names: up from Video's, right to the game's segment, A.
	press(app, ImGuiKey_GamepadDpadUp);
	press(app, ImGuiKey_GamepadDpadRight);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settingsForGame, "the pad puts the page on the game's own values (" + where(focused()) + ")");
	press(app, ImGuiKey_GamepadDpadDown);
	press(app, ImGuiKey_GamepadDpadRight);
	down(app, 6);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settings.gameOverrides(KEY_VSYNC) && app.settings.getBool(KEY_VSYNC, false),
		"A on Vsync there turns it on for this game (" + where(focused()) + ")");

	expect(app.settings.save(), "settings.ini is written");
	Settings again;
	expect(again.load(folder.string()), "and read back");
	expect(!again.getBool(KEY_VSYNC, true), "another game, and none, keep vsync off");
	again.setGame("T-0002G");
	expect(!again.getBool(KEY_VSYNC, true) && !again.gameOverrides(KEY_VSYNC), "another game sees the global value");
	again.setGame("T-0001G");
	expect(again.getBool(KEY_VSYNC, false) && again.gameOverrides(KEY_VSYNC), "the game has its own");
	again.setGame("");
	for(const char* key : { KEY_FILTER, KEY_GPU_BACKEND, KEY_AUDIO_DEVICE, KEY_VOLUME, KEY_LATENCY, KEY_BACKUP_MODE, KEY_CART, KEY_REGION })
		expect(!again.get(key, "").empty() && again.get(key, "") == app.settings.get(key, "unset"), std::string(key) + " survives a restart");

	app.settingsForGame = false;
	app.settings.setGame("");
	closeSettingsPage(app);
	if(app.pads[0]) SDL_CloseGamepad(app.pads[0]);
	app.pads[0] = nullptr;
	SDL_DetachVirtualJoystick(id);
	SDL_Quit();
	core.stop();
	app.core = nullptr;
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "settings_page";
	fs::remove_all(folder);
	fs::create_directories(folder);

	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
	ImGui_ImplNull_Init();

	App app;
	app.fonts = theme::loadFonts(1.0f);
	theme::apply(1.0f);
	expect(app.settings.load(folder.string()), "settings.ini loads (or starts empty) in " + folder.string());
	applySettings(app);

	// Every section draws without an ImGui assertion.
	for(int section = 0; section < SECTION_COUNT; section++)
	{
		openSettingsPage(app, section);
		for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	}

	// The side bar: opened on Video, the pad's down walks to the last section.
	openSettingsPage(app, SECTION_VIDEO);
	for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
	for(int i = 0; i < SECTION_COUNT - 1; i++) press(app, ImGuiKey_GamepadDpadDown);
	expect(app.settingsSection == SECTION_LOG, "down from Video reaches Log (section " + std::to_string(app.settingsSection) + ")");
	for(int i = 0; i < SECTION_COUNT - 1; i++) press(app, ImGuiKey_GamepadDpadUp);
	expect(app.settingsSection == SECTION_VIDEO, "up from Log reaches Video (section " + std::to_string(app.settingsSection) + ")");

	// Into the rows: right reaches Full screen, A turns it on.
	press(app, ImGuiKey_GamepadDpadRight);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settings.getBool(KEY_FULLSCREEN, false), "A on the Full screen row turns it on");

	// Down to Window size: A opens the picker, down one, A chooses 1x.
	press(app, ImGuiKey_GamepadDpadDown);
	press(app, ImGuiKey_GamepadFaceDown);
	press(app, ImGuiKey_GamepadDpadDown);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settings.getInt(KEY_WINDOW_SCALE, 0) == 1, "the Window size picker chooses 1x (" + app.settings.get(KEY_WINDOW_SCALE, "") + ")");

	// Down to Integer scaling: A turns it on.
	press(app, ImGuiKey_GamepadDpadDown);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settings.getBool(KEY_INTEGER_SCALE, false), "A on the Integer scaling row turns it on");

	// Down to Aspect: the focus lands on a segment; right then A chooses one that isn't 4:3.
	press(app, ImGuiKey_GamepadDpadDown);
	press(app, ImGuiKey_GamepadDpadRight);
	press(app, ImGuiKey_GamepadFaceDown);
	expect(app.settings.get(KEY_ASPECT, "tv") != "tv", "right and A on Aspect leave 4:3 (" + app.settings.get(KEY_ASPECT, "tv") + ")");

	// B closes the page.
	press(app, ImGuiKey_GamepadFaceRight);
	expect(!app.settingsPageOpen, "B closes the page");

	// The X at the top right closes it too, from every section (#369): 38 across, level with the title, 40 from the window's right.
	for(int section = 0; section < SECTION_COUNT; section++)
	{
		openSettingsPage(app, section);
		for(int i = 0; i < SETTLE_FRAMES; i++) frame(app);
		ImGuiIO& mouse = ImGui::GetIO();
		mouse.AddMousePosEvent(DISPLAY_W - 40.0f - 19.0f, 28.0f + 11.0f);
		frame(app);
		expect(app.settingsPageOpen, "the pointer on the X alone leaves the page open");
		mouse.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		frame(app);
		mouse.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		frame(app);
		expect(!app.settingsPageOpen, "the X closes section " + std::to_string(section));
		mouse.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
		frame(app);
	}

	// What the pad set survives a restart.
	expect(app.requests.saveSettings, "the page asked for the file to be saved");
	expect(app.settings.save(), "settings.ini is written");
	Settings again;
	expect(again.load(folder.string()), "settings.ini reads back");
	expect(again.getBool(KEY_FULLSCREEN, false), "Full screen survives the restart");
	expect(again.getInt(KEY_WINDOW_SCALE, 0) == 1, "Window size survives the restart");
	expect(again.getBool(KEY_INTEGER_SCALE, false), "Integer scaling survives the restart");
	expect(again.get(KEY_ASPECT, "tv") == app.settings.get(KEY_ASPECT, "tv"), "Aspect survives the restart");

	gpuRowsCheck(app, folder);
	libraryCheck(app, folder);
	everyItemCheck(app, folder);
	importCheck(folder / "import");

	ImGui_ImplNull_Shutdown();
	ImGui::DestroyContext();
	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "settings page: every check passed" << std::endl;
	return failures ? 1 : 0;
}
