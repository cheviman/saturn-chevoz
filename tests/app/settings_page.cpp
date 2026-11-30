/**
 *    Name:         settings_page.cpp
 *    Description:  The Settings page driven by the pad alone (#264): ImGui's null backends, the real fonts and
 *                  theme, and only gamepad key events. The pad opens and walks the sections, sets a toggle, a
 *                  picker and a segmented choice, closes the page with B, and what it set reads back from a second
 *                  Settings over the same folder (a restart). Every section is drawn once with ImGui's assertions
 *                  on (imgui_test_config.h). In the Library section the pad removes a folder and turns the covers'
 *                  downloads on, and library.ini, where #263 first kept them, is taken over once (#263).
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/app.h"
#include "app/covers.h"
#include "app/library.h"
#include "app/player_settings.h"
#include "app/ui_settings.h"
#include "app/ui_theme.h"
#include "app/ui_user.h"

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

// library.ini (#263's first settings file) is taken over once: its folders, downloads and BIOS go to settings.ini, a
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

// The Library section by the pad alone (#263): the first of two folders removed, the covers' downloads turned on.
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

	// Down from the folder left: "Add a folder" (its A only asks for the dialog, which the main loop opens), "Look
	// again", then the downloads' switch, a whole row: wider than any button, so it is known before A is pressed.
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
	expect(toggle.GetWidth() >= SWITCH_WIDTH, "two rows down, the downloads' switch (" + where(toggle) + ")");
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

	// What the pad set survives a restart.
	expect(app.requests.saveSettings, "the page asked for the file to be saved");
	expect(app.settings.save(), "settings.ini is written");
	Settings again;
	expect(again.load(folder.string()), "settings.ini reads back");
	expect(again.getBool(KEY_FULLSCREEN, false), "Full screen survives the restart");
	expect(again.getInt(KEY_WINDOW_SCALE, 0) == 1, "Window size survives the restart");
	expect(again.getBool(KEY_INTEGER_SCALE, false), "Integer scaling survives the restart");
	expect(again.get(KEY_ASPECT, "tv") == app.settings.get(KEY_ASPECT, "tv"), "Aspect survives the restart");

	libraryCheck(app, folder);
	importCheck(folder / "import");

	ImGui_ImplNull_Shutdown();
	ImGui::DestroyContext();
	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "settings page: every check passed" << std::endl;
	return failures ? 1 : 0;
}
