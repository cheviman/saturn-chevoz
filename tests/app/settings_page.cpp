/**
 *    Name:         settings_page.cpp
 *    Description:  The Settings page driven by the pad alone (#264): ImGui's null backends, the real fonts and
 *                  theme, and only gamepad key events. The pad opens and walks the sections, sets a toggle, a
 *                  picker and a segmented choice, closes the page with B, and what it set reads back from a second
 *                  Settings over the same folder (a restart). Every section is drawn once with ImGui's assertions
 *                  on (imgui_test_config.h).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/app.h"
#include "app/player_settings.h"
#include "app/ui_settings.h"
#include "app/ui_theme.h"
#include "app/ui_user.h"

#include <imgui.h>
#include <imgui_impl_null.h>

#include <filesystem>
#include <iostream>
#include <string>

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

	ImGui_ImplNull_Shutdown();
	ImGui::DestroyContext();
	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "settings page: every check passed" << std::endl;
	return failures ? 1 : 0;
}
