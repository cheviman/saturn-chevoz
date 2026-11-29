/**
 *    Name:         ui_user.cpp
 *    Description:  saturn's user layer (#261): the menu bar, the start screen while no disc runs, and the notice.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_user.h"
#include "app/ui_theme.h"
#include "app/icons.h"
#include "app/player_settings.h"
#include "app/state_slots.h"
#include "app/texture_cache.h"

#include <imgui.h>

#if SATURN_DEV_LAYER
#include "app/ui_dev.h"
#endif

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace saturn
{
namespace app
{
	// The brand dot's radius in points (local/ui.pen, the start screen's accent mark).
	constexpr float BRAND_DOT_RADIUS = 5.0f;
	// The start screen's card width in points (local/ui.pen, the centred card on the start screen).
	constexpr float START_CARD_WIDTH = 420.0f;
	// The "Choose..." and "Open..." buttons' width in points (local/ui.pen, the start screen's action buttons).
	constexpr float START_BTN_WIDTH = 110.0f;
	// The notice's text wrap width in points (local/ui.pen, the bottom-centre notice).
	constexpr float NOTICE_WRAP_WIDTH = 520.0f;
	// The notice's distance above the viewport's bottom edge in points (local/ui.pen).
	constexpr float NOTICE_BOTTOM_GAP = 24.0f;
	// The primary button's hover alpha: 85% of full, so the accent recedes slightly under the cursor.
	constexpr float BTN_HOVER_ALPHA = 0.85f;
	// The vertical fraction of the work area where the start card begins (local/ui.pen).
	constexpr float START_CARD_Y = 0.35f;

	// The pause guide (local/ui.pen, "Pause guide (full screen)"): its width, corners and paddings in points, the
	// scrim over the game, the title's size and the port ring's.
	constexpr float GUIDE_WIDTH = 880.0f;
	constexpr float GUIDE_ROUNDING = 18.0f;
	constexpr float GUIDE_PAD_X = 24.0f;
	constexpr float GUIDE_PAD_Y = 18.0f;
	constexpr float GUIDE_BODY_HEIGHT = 230.0f;     // the tallest tab's rows (Settings: four toggles), so switching tabs doesn't jump
	constexpr ImU32 GUIDE_SCRIM = IM_COL32(0x14, 0x14, 0x13, 0xB3);   // the design's scrim: 70% of the dark BG
	constexpr float GUIDE_TITLE_SIZE = 18.0f;
	constexpr float RING_RADIUS = 15.0f;
	constexpr float RING_THICKNESS = 3.0f;
	constexpr float RING_ARC_FIRST = 3.40f;         // port 1's lit quarter, upper left as on the 360's ring (radians)
	constexpr float RING_ARC_LAST = 4.71f;
	constexpr int RING_SEGMENTS = 32;
	constexpr float TAB_UNDERLINE = 3.0f;
	constexpr float GUIDE_BUTTON_HEIGHT = 40.0f;
	constexpr float HINT_GAP = 1.5f;                // between one hint and the next, in font heights
	constexpr int CLOCK_TEXT_SIZE = 8;              // "HH:MM" and its terminator
	constexpr int GUIDE_TEXT_SIZE = 128;

	enum GuideTab { GUIDE_GAME, GUIDE_STATES, GUIDE_SETTINGS, GUIDE_CONTROLLERS, GUIDE_SYSTEM, GUIDE_TABS };
	// The design's five tabs (local/ui.pen): States and Controllers came with #264's save states and mapping.
	static const char* const GUIDE_TAB_LABELS[GUIDE_TABS] = {
		ICON_PLAY "  Game", ICON_FLOPPY_DISK "  States", ICON_SLIDERS "  Settings", ICON_GAMEPAD "  Controllers",
		ICON_POWER_OFF "  System" };

	void toggleGuide(App& app)
	{
		if(!app.guideOpen)
		{
			app.guideOpen = true;
			app.guideResumes = app.core && app.core->started() && !app.core->paused();
			if(app.guideResumes) app.core->setPaused(true);
			return;
		}
		app.guideOpen = false;
		if(app.guideResumes && app.core) app.core->setPaused(false);
		app.guideResumes = false;
	}

	// A button of the guide's body: the primary one in the accent, the others raised with a border.
	static bool guideButton(const char* label, bool primary, float k)
	{
		if(primary)
		{
			ImGui::PushStyleColor(ImGuiCol_Button, theme::ACCENT);
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::ACCENT);
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::ACCENT);
			ImGui::PushStyleColor(ImGuiCol_Text, theme::ON_ACCENT);
		}
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, primary ? 0.0f : 1.0f);
		const bool pressed = ImGui::Button(label, ImVec2(0.0f, GUIDE_BUTTON_HEIGHT * k));
		ImGui::PopStyleVar();
		if(primary) ImGui::PopStyleColor(4);
		return pressed;
	}

	// A View menu item's change, written as the guide's Settings tab writes it: global, saved, applied.
	static void viewSetting(App& app, const char* key, const char* value)
	{
		app.settings.set(key, value, false);
		applySettings(app);
		app.requests.saveSettings = true;
	}

	// A gamepad glyph and what it does, for the guide's hint strip.
	static void guideHint(const char* glyph, ImU32 colour, const char* what)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, colour);
		ImGui::TextUnformatted(glyph);
		ImGui::PopStyleColor();
		ImGui::SameLine();
		ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
		ImGui::TextUnformatted(what);
		ImGui::PopStyleColor();
		ImGui::SameLine(0.0f, ImGui::GetFontSize() * HINT_GAP);
	}

	// The States tab's slot card (local/ui.pen, "Pause guide (full screen)"): its size, corners and inset, and how
	// much of its height the thumbnail takes; the selected card's border is drawn thicker.
	constexpr float STATE_CARD_WIDTH = 160.0f;
	constexpr float STATE_CARD_HEIGHT = 150.0f;
	constexpr float STATE_CARD_ROUNDING = 6.0f;
	constexpr float STATE_CARD_BORDER_SELECTED = 2.0f;
	constexpr float STATE_CARD_PAD = 8.0f;
	constexpr float STATE_THUMB_SHARE = 0.66f;

	static void refreshSlots(App& app)
	{
		if(!app.slotsStale) return;
		if(!app.core || !app.core->started() || app.settings.folder().empty())
		{
			app.slots.clear();
			if(app.thumbs) app.thumbs->clear();
			app.slotsStale = false;
			return;
		}
		std::vector<StateSlot> slots;
		for(int slot = 0; slot < STATE_SLOTS; slot++)
		{
			const std::string path = stateSlotPath(app.settings.folder(), app.core->discProduct(), slot);
			StateSlot info = readStateSlotInfo(path, slot);
			if(app.thumbs)
			{
				if(info.exists)
					app.thumbs->set(slot, info.thumbRgba, info.thumbWidth, info.thumbHeight);
				else
					app.thumbs->erase(slot);
			}
			info.thumbRgba.clear();
			slots.push_back(std::move(info));
		}
		app.slots = std::move(slots);
		app.slotsStale = false;
		if(app.slotSelected < 0) app.slotSelected = 0;
		if(app.slotSelected >= STATE_SLOTS) app.slotSelected = STATE_SLOTS - 1;
	}

	static void drawStatesTab(App& app, float k, float inner)
	{
		const bool running = app.core && app.core->started();
		if(!running)
		{
			ImGui::TextDisabled("Save states need a game running.");
			return;
		}
		refreshSlots(app);

		ImGui::BeginChild("##slots", ImVec2(inner, STATE_CARD_HEIGHT * k + ImGui::GetStyle().ScrollbarSize),
			0, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoBackground);
		for(int slot = 0; slot < STATE_SLOTS; slot++)
		{
			ImGui::PushID(slot);
			if(slot) ImGui::SameLine();
			const float w = STATE_CARD_WIDTH * k;
			const float h = STATE_CARD_HEIGHT * k;
			const ImVec2 at = ImGui::GetCursorScreenPos();
			const bool selected = app.slotSelected == slot;
			const bool clicked = ImGui::Selectable("##card", selected, 0, ImVec2(w, h));
			if(clicked || ImGui::IsItemFocused()) app.slotSelected = slot;
			ImDrawList* draw = ImGui::GetWindowDrawList();
			draw->AddRectFilled(at, ImVec2(at.x + w, at.y + h), theme::RAISED, STATE_CARD_ROUNDING * k);
			if(selected)
				draw->AddRect(at, ImVec2(at.x + w, at.y + h), theme::ACCENT, STATE_CARD_ROUNDING * k,
					ImDrawFlags_None, STATE_CARD_BORDER_SELECTED * k);
			else
				draw->AddRect(at, ImVec2(at.x + w, at.y + h), theme::LINE, STATE_CARD_ROUNDING * k, ImDrawFlags_None, 1.0f);
			const float pad = STATE_CARD_PAD * k;
			const float picW = w - 2.0f * pad;
			const float picH = (h - 2.0f * pad) * STATE_THUMB_SHARE;
			const ImVec2 picMin(at.x + pad, at.y + pad);
			const ImVec2 picMax(at.x + pad + picW, at.y + pad + picH);
			if(app.thumbs)
			{
				SDL_GPUTexture* tex = app.thumbs->get(slot);
				if(tex)
					draw->AddImage((ImTextureID)(intptr_t)tex, picMin, picMax);
				else
				{
					draw->AddRectFilled(picMin, picMax, theme::ZEBRA, STATE_CARD_ROUNDING * k);
					const float iconSize = theme::FONT_SIZE_SMALL * k;
					const ImVec2 iconCenter(at.x + w * 0.5f, at.y + pad + picH * 0.5f);
					draw->AddText(ImGui::GetFont(), theme::FONT_SIZE_SMALL * k, ImVec2(iconCenter.x - iconSize * 0.5f, iconCenter.y - iconSize * 0.5f), theme::DIM, ICON_FLOPPY_DISK);
				}
			}
			else
			{
				draw->AddRectFilled(picMin, picMax, theme::ZEBRA, STATE_CARD_ROUNDING * k);
			}
			const StateSlot& info = (slot < (int)app.slots.size()) ? app.slots[slot] : StateSlot();
			const float textY = at.y + pad + picH + pad * 0.5f;
			char nameBuf[16];
			const char* name;
			if(slot == STATE_SLOT_QUICK)
				name = "Quick";
			else
			{
				snprintf(nameBuf, sizeof(nameBuf), "Slot %d", slot);
				name = nameBuf;
			}
			draw->AddText(ImGui::GetFont(), theme::FONT_SIZE * k, ImVec2(at.x + pad, textY), theme::TEXT, name);
			char dateBuf[32];
			if(info.exists)
			{
				std::time_t t = (std::time_t)info.savedAt;
				std::tm tm{};
#ifdef _WIN32
				localtime_s(&tm, &t);
#else
				localtime_r(&t, &tm);
#endif
				strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d %H:%M", &tm);
			}
			else
				snprintf(dateBuf, sizeof(dateBuf), "Empty");
			draw->AddText(ImGui::GetFont(), theme::FONT_SIZE_SMALL * k, ImVec2(at.x + pad, textY + theme::FONT_SIZE * k), theme::DIM, dateBuf);
			ImGui::PopID();
		}
		ImGui::EndChild();

		const bool busy = app.core->stateBusy();
		const int sel = app.slotSelected;
		const bool selExists = (sel < (int)app.slots.size()) && app.slots[sel].exists;
		const std::string path = stateSlotPath(app.settings.folder(), app.core->discProduct(), sel);

		ImGui::BeginDisabled(busy || !selExists);
		if(guideButton(ICON_ARROW_ROTATE_LEFT "  Load", true, k)) app.core->loadState(path);
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(busy);
		if(guideButton(ICON_FLOPPY_DISK "  Save here", false, k)) app.core->saveState(path, sel);
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(busy || !selExists);
		if(guideButton(ICON_XMARK "  Delete", false, k))
		{
			deleteStateSlot(path);
			app.slotsStale = true;
		}
		ImGui::EndDisabled();
		if(!app.stateNotice.empty())
		{
			ImGui::SameLine();
			ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
			ImGui::TextUnformatted(app.stateNotice.c_str());
			ImGui::PopStyleColor();
		}
	}

	constexpr float SETTINGS_SIDE_SHARE = 0.28f;     // the sections' share of the tab's width

	static void drawSettingsTab(App& app, float k, float inner)
	{
		const bool running = app.core && app.core->started();
		if(!running) app.settingsForGame = false;

		// Global / This game.
		{
			const bool selectedGlobal = !app.settingsForGame;
			if(selectedGlobal)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_Text, theme::ON_ACCENT);
			}
			if(ImGui::Button("Global"))
				app.settingsForGame = false;
			if(selectedGlobal) ImGui::PopStyleColor(4);

			ImGui::SameLine();
			ImGui::BeginDisabled(!running);
			const bool selectedGame = app.settingsForGame;
			if(selectedGame)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_Text, theme::ON_ACCENT);
			}
			if(ImGui::Button("This game"))
				app.settingsForGame = true;
			if(selectedGame) ImGui::PopStyleColor(4);
			ImGui::EndDisabled();

			if(running)
			{
				ImGui::SameLine();
				ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
				ImGui::TextUnformatted(app.core->discProduct().c_str());
				ImGui::PopStyleColor();
			}
		}
		ImGui::Spacing();

		const float side = inner * SETTINGS_SIDE_SHARE;
		ImGui::BeginChild("##sections", ImVec2(side, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
		static const char* const SECTION_LABELS[] = {
			ICON_DISPLAY "  Video", ICON_VOLUME_HIGH "  Audio", ICON_SD_CARD "  Backup RAM",
			ICON_MICROCHIP "  BIOS and region", ICON_FILE_LINES "  Log" };
		const int SECTION_COUNT = 5;
		for(int i = 0; i < SECTION_COUNT; ++i)
		{
			ImGui::PushID(i);
			if(ImGui::Selectable(SECTION_LABELS[i], app.settingsSection == i))
				app.settingsSection = i;
			if(ImGui::IsItemFocused())
				app.settingsSection = i;
			ImGui::PopID();
		}
		ImGui::EndChild();
		ImGui::SameLine();

		const float w = inner - side - ImGui::GetStyle().ItemSpacing.x;
		ImGui::BeginChild("##rows", ImVec2(w, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
		const float rw = w - ImGui::GetStyle().ScrollbarSize;
		const int section = app.settingsSection;

		if(section == 0)
		{
			static const char* const ASPECT_VALUES[] = { "tv", "square", "stretch" };
			static const char* const ASPECT_NAMES[] = { "4:3", "Square pixels", "Stretch" };
			static const char* const FILTER_VALUES[] = { "nearest", "linear" };
			static const char* const FILTER_NAMES[] = { "Nearest", "Smooth" };
			static const char* const GPU_VALUES[] = { "auto", "direct3d12", "vulkan", "metal" };
			static const char* const GPU_NAMES[] = { "Auto", "Direct3D 12", "Vulkan", "Metal" };
			settingBool(app, KEY_FULLSCREEN, false, "Full screen", "The whole screen; the bar hides", rw);
			ImGui::Separator();
			settingInt(app, KEY_WINDOW_SCALE, 0, 0, WINDOW_SCALE_MAX, 1, "Window size",
				"Times 320x240; 0 keeps the size you gave it", rw);
			ImGui::Separator();
			settingBool(app, KEY_INTEGER_SCALE, false, "Integer scaling",
				"Whole multiples of the console's lines only", rw);
			ImGui::Separator();
			settingChoice(app, KEY_ASPECT, "tv", ASPECT_VALUES, ASPECT_NAMES, 3, "Aspect",
				"The picture's shape", rw);
			ImGui::Separator();
			settingChoice(app, KEY_FILTER, "nearest", FILTER_VALUES, FILTER_NAMES, 2, "Filter",
				"How the picture is scaled", rw);
			ImGui::Separator();
			settingBool(app, KEY_VSYNC, true, "Vsync",
				"The picture waits for the screen; the sound sets the speed either way", rw);
			ImGui::Separator();
			settingChoice(app, KEY_GPU_BACKEND, "auto", GPU_VALUES, GPU_NAMES, 4, "GPU backend",
				"At the next start of saturn", rw);
		}
		else if(section == 1)
		{
			int count = 0;
			SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
			std::vector<std::string> values { "" };
			std::vector<std::string> names { "System default" };
			if(ids)
			{
				for(int i = 0; i < count; ++i)
				{
					const char* name = SDL_GetAudioDeviceName(ids[i]);
					if(name && name[0])
					{
						values.emplace_back(name);
						names.emplace_back(name);
					}
				}
				SDL_free(ids);
			}
			std::vector<const char*> valuePtrs, namePtrs;
			valuePtrs.reserve(values.size());
			namePtrs.reserve(names.size());
			for(const auto& v : values) valuePtrs.push_back(v.c_str());
			for(const auto& n : names) namePtrs.push_back(n.c_str());
			settingChoice(app, KEY_AUDIO_DEVICE, "", valuePtrs.data(), namePtrs.data(),
				(int)valuePtrs.size(), "Device", "Where the sound goes", rw);
			ImGui::Separator();
			settingInt(app, KEY_VOLUME, VOLUME_MAX, 0, VOLUME_MAX, 5, "Volume",
				"Percent; the machine's sound is not touched, only the speakers'", rw);
			ImGui::Separator();
			settingInt(app, KEY_LATENCY, 3, LATENCY_MIN, LATENCY_MAX, 1, "Latency",
				"Frames of sound queued ahead: fewer answer sooner, more never crackle", rw);
		}
		else if(section == 2)
		{
			static const char* const BACKUP_VALUES[] = { "per-game", "shared" };
			static const char* const BACKUP_NAMES[] = { "Per game", "Shared" };
			settingChoice(app, KEY_BACKUP_MODE, "per-game", BACKUP_VALUES, BACKUP_NAMES, 2,
				"Backup memory", "One memory per game, or one for all as a console has; at the next start", rw);
			if(running)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
				ImGui::TextWrapped("Internal: %s", app.core->internalBackupFile().c_str());
				ImGui::TextWrapped("Cartridge: %s", app.core->cartBackupFile().c_str());
				ImGui::TextWrapped("%s", app.core->backupStatus().c_str());
				ImGui::PopStyleColor();
			}
			if(guideButton(ICON_FOLDER_OPEN "  Open the folder", false, k))
			{
				std::string url = "file:///" + app.settings.folder() + "/" + BACKUP_FOLDER;
				for(auto& c : url) if(c == '\\') c = '/';
				SDL_OpenURL(url.c_str());
			}
		}
		else if(section == 3)
		{
			ImGui::TextWrapped("BIOS: %s", app.biosPath.empty() ? "none chosen" : app.biosPath.c_str());
			if(!app.biosName.empty())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
				ImGui::TextWrapped("%s", app.biosName.c_str());
				ImGui::PopStyleColor();
			}
			if(guideButton(ICON_MICROCHIP "  Choose the BIOS...", false, k))
				app.requests.openBios = true;
			ImGui::Separator();
			static const char* const REGION_VALUES[] = { "bios", "disc", "japan", "north-america", "europe" };
			static const char* const REGION_NAMES[] = { "BIOS", "Disc", "Japan", "N. America", "Europe" };
			settingChoice(app, KEY_REGION, "bios", REGION_VALUES, REGION_NAMES, 5, "Region",
				"The console's area code; at the next start of a disc", rw);
			if(running)
				ImGui::TextDisabled("Now: %s", app.core->regionName().c_str());
		}
		else if(section == 4)
		{
			ImGui::TextWrapped("%s", app.log.isOpen() ? app.log.path().c_str() :
				"No log file: the data folder can't be written");
			if(guideButton(ICON_FOLDER_OPEN "  Open the log folder", true, k))
				app.requests.openLogFolder = true;
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			ImGui::TextWrapped("A bug report needs this folder's saturn.log, and saturn.previous.log after a crash.");
			ImGui::PopStyleColor();
		}
		ImGui::EndChild();
	}

	// 32 hex digits and the terminator.
	constexpr int PAD_GUID_TEXT = 33;

	static std::string padGuid(SDL_Gamepad* pad)
	{
		if(!pad) return "";
		char buffer[PAD_GUID_TEXT];
		SDL_GUIDToString(SDL_GetGamepadGUIDForID(SDL_GetGamepadID(pad)), buffer, sizeof buffer);
		return buffer;
	}

	// The width of the binding's button as a share of the cell's content width.
	constexpr float BIND_BUTTON_SHARE = 0.55f;

	static void drawControllersTab(App& app, float k, float inner)
	{
		// The port switch: two buttons, the selected one in the accent.
		for(int i = 0; i < 2; i++)
		{
			ImGui::PushID("port");
			ImGui::PushID(i);
			const bool selected = app.controllersPort == i;
			if(selected)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_Text, theme::ON_ACCENT);
			}
			const char* label = i == 0 ? "Port 1" : "Port 2";
			if(ImGui::Button(label, ImVec2(0.0f, GUIDE_BUTTON_HEIGHT * k)))
			{
				app.controllersPort = i;
				app.padCapture = -1;
			}
			if(selected) ImGui::PopStyleColor(4);
			ImGui::PopID();
			ImGui::PopID();
			if(i == 0) ImGui::SameLine();
		}
		ImGui::Spacing();

		SDL_Gamepad* pad = app.pads[app.controllersPort];
		if(!pad)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			ImGui::TextUnformatted("No gamepad on this port: it reads the keyboard (arrows, Enter, Z X C, A S D, Q W)");
			ImGui::PopStyleColor();
			return;
		}

		// The device line: its name and GUID.
		ImGui::PushStyleColor(ImGuiCol_Text, theme::TEXT);
		ImGui::TextUnformatted(ICON_GAMEPAD);
		ImGui::SameLine();
		const char* name = SDL_GetGamepadName(pad);
		ImGui::TextUnformatted(name ? name : "Gamepad");
		ImGui::PopStyleColor();
		ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
		ImGui::Text("GUID %s", padGuid(pad).c_str());
		ImGui::PopStyleColor();
		ImGui::Spacing();

		// The bindings in three columns as the design groups them.
		static const int DIRS[] = {SB_UP, SB_DOWN, SB_LEFT, SB_RIGHT, SB_START};
		static const int FACES[] = {SB_A, SB_B, SB_C, SB_X, SB_Y, SB_Z};
		static const int SHOULDERS[] = {SB_L, SB_R};
		static const int COL_COUNTS[] = {5, 6, 2};

		if(ImGui::BeginTable("##map", 3, ImGuiTableFlags_SizingStretchSame, ImVec2(inner, 0)))
		{
			ImGui::TableSetupColumn("Directions and Start");
			ImGui::TableSetupColumn("Face buttons");
			ImGui::TableSetupColumn("Shoulders");
			ImGui::TableHeadersRow();

			for(int r = 0; r < 6; r++)
			{
				ImGui::TableNextRow();
				for(int c = 0; c < 3; c++)
				{
					ImGui::TableSetColumnIndex(c);
					if(r >= COL_COUNTS[c]) continue;

					int button;
					if(c == 0) button = DIRS[r];
					else if(c == 1) button = FACES[r];
					else button = SHOULDERS[r];

					ImGui::PushID(button);
					const float cellWidth = ImGui::GetContentRegionAvail().x;
					ImGui::TextUnformatted(SATURN_BUTTON_LABELS[button]);
					ImGui::SameLine(cellWidth * (1.0f - BIND_BUTTON_SHARE));
					const float bindWidth = cellWidth * BIND_BUTTON_SHARE;
					const char* btnText = app.padCapture == button ? "Press a button..." : bindingName(app.padMaps[app.controllersPort].bind[button]).c_str();
					if(ImGui::Button(btnText, ImVec2(bindWidth, 0.0f)))
					{
						app.padCapture = button;
					}
					ImGui::PopID();
				}
			}
			ImGui::EndTable();
		}

		ImGui::Spacing();

		if(app.padCapture >= 0)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, theme::ACCENT);
			ImGui::TextWrapped("Press the pad's button or move the stick or trigger for %s; Back cancels.",
				SATURN_BUTTON_LABELS[app.padCapture]);
			ImGui::PopStyleColor();
		}
		else
		{
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			ImGui::TextWrapped("Choose a button with A, then press the pad's button for it. The left stick always moves the directions too.");
			ImGui::PopStyleColor();
		}

		ImGui::Spacing();

		if(guideButton(ICON_ARROW_ROTATE_LEFT "  Default mapping", false, k))
		{
			const std::string guid = padGuid(pad);
			resetPadMap(app.settings, guid);
			app.padMaps[app.controllersPort] = loadPadMap(app.settings, guid);
			app.padCapture = -1;
			app.requests.saveSettings = true;
		}
	}

	// The pause guide: a panel over the paused game with its tabs, driven by the pad (A selects, B closes, the
	// shoulders change tab) or by the mouse, as the design's "Pause guide (full screen)".
	static void drawPauseGuide(App& app, float k)
	{
		if(!app.guideOpen) return;
		const ImGuiViewport* view = ImGui::GetMainViewport();

		if(ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) app.guideTab = (app.guideTab + GUIDE_TABS - 1) % GUIDE_TABS;
		if(ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) app.guideTab = (app.guideTab + 1) % GUIDE_TABS;
		if(ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) { toggleGuide(app); return; }

		ImGui::GetBackgroundDrawList()->AddRectFilled(view->Pos, ImVec2(view->Pos.x + view->Size.x, view->Pos.y + view->Size.y), GUIDE_SCRIM);

		const float width = GUIDE_WIDTH * k;
		const float padX = GUIDE_PAD_X * k, padY = GUIDE_PAD_Y * k;
		const float inner = width - 2.0f * padX;
		ImGui::SetNextWindowPos(ImVec2(view->Pos.x + view->Size.x * 0.5f, view->Pos.y + view->Size.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
		ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, theme::SURFACE);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, GUIDE_ROUNDING * k);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::Begin("##guide", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
			| ImGuiWindowFlags_AlwaysAutoResize);
		ImDrawList* draw = ImGui::GetWindowDrawList();
		const ImVec2 origin = ImGui::GetWindowPos();
		const bool running = app.core && app.core->started();

		// The head: port 1's ring, the game, the clock.
		ImGui::SetCursorPos(ImVec2(padX, padY));
		const float ring = RING_RADIUS * k;
		const ImVec2 ringAt = ImGui::GetCursorScreenPos();
		const ImVec2 centre(ringAt.x + ring, ringAt.y + ring);
		draw->AddCircle(centre, ring, theme::LINE, RING_SEGMENTS, RING_THICKNESS * k);
		draw->PathArcTo(centre, ring, RING_ARC_FIRST, RING_ARC_LAST, RING_SEGMENTS);
		draw->PathStroke(theme::ACCENT, 0, RING_THICKNESS * k);
		const ImVec2 one = ImGui::CalcTextSize("1");
		draw->AddText(ImVec2(centre.x - one.x * 0.5f, centre.y - one.y * 0.5f), theme::ACCENT, "1");
		ImGui::Dummy(ImVec2(ring * 2.0f, ring * 2.0f));
		ImGui::SameLine(0.0f, ImGui::GetFontSize());
		ImGui::BeginGroup();
		ImGui::PushFont(app.fonts.uiBold, GUIDE_TITLE_SIZE * k);
		ImGui::TextUnformatted(running && !app.core->discTitle().empty() ? app.core->discTitle().c_str() : "saturn");
		ImGui::PopFont();
		char line[GUIDE_TEXT_SIZE];
		if(running) snprintf(line, sizeof line, "Paused  -  frame %lld", (long long)app.core->frameCount());
		else snprintf(line, sizeof line, "No disc running");
		ImGui::PushFont(app.fonts.mono, 0.0f);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
		ImGui::TextUnformatted(line);
		ImGui::PopStyleColor();
		ImGui::PopFont();
		ImGui::EndGroup();
		char clock[CLOCK_TEXT_SIZE] = "";
		SDL_Time now = 0;
		SDL_DateTime local;
		if(SDL_GetCurrentTime(&now) && SDL_TimeToDateTime(now, &local, true)) snprintf(clock, sizeof clock, "%02d:%02d", local.hour, local.minute);
		ImGui::PushFont(app.fonts.mono, 0.0f);
		ImGui::SameLine(padX + inner - ImGui::CalcTextSize(clock).x);
		ImGui::TextUnformatted(clock);
		ImGui::PopFont();

		// The tabs between the shoulders' glyphs, the selected one underlined in the accent.
		ImGui::Dummy(ImVec2(0.0f, padY * 0.5f));
		ImGui::SetCursorPosX(padX);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
		ImGui::TextUnformatted("LB");
		ImGui::PopStyleColor();
		for(int tab = 0; tab < GUIDE_TABS; tab++)
		{
			ImGui::SameLine(0.0f, ImGui::GetFontSize());
			const bool on = app.guideTab == tab;
			ImGui::PushStyleColor(ImGuiCol_Text, on ? theme::TEXT : theme::MUTED);
			ImGui::PushFont(on ? app.fonts.uiBold : app.fonts.ui, 0.0f);
			if(ImGui::Selectable(GUIDE_TAB_LABELS[tab], false, 0, ImGui::CalcTextSize(GUIDE_TAB_LABELS[tab]))) app.guideTab = tab;
			ImGui::PopFont();
			ImGui::PopStyleColor();
			if(on)
			{
				const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
				draw->AddRectFilled(ImVec2(lo.x, hi.y + TAB_UNDERLINE * k), ImVec2(hi.x, hi.y + 2.0f * TAB_UNDERLINE * k), theme::ACCENT, TAB_UNDERLINE * k);
			}
		}
		ImGui::SameLine(0.0f, ImGui::GetFontSize());
		ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
		ImGui::TextUnformatted("RB");
		ImGui::PopStyleColor();
		ImGui::Dummy(ImVec2(0.0f, 3.0f * TAB_UNDERLINE * k));
		const float ruleY = ImGui::GetCursorScreenPos().y;
		draw->AddLine(ImVec2(origin.x, ruleY), ImVec2(origin.x + width, ruleY), theme::LINE);

		// The selected tab's body, at a fixed height.
		ImGui::SetCursorPos(ImVec2(padX, ImGui::GetCursorPosY() + padY));
		ImGui::BeginChild("##tab", ImVec2(inner, GUIDE_BODY_HEIGHT * k), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
		if(app.guideTab == GUIDE_GAME)
		{
			if(running)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
				ImGui::Text("%s  -  %s", app.core->discProduct().c_str(), app.core->discTitle().c_str());
				ImGui::PopStyleColor();
				ImGui::Spacing();
			}
			if(guideButton(ICON_PLAY "  Resume", true, k)) toggleGuide(app);
			ImGui::SameLine();
			ImGui::BeginDisabled(!running);
			if(guideButton(ICON_FORWARD_STEP "  Step one frame", false, k)) app.core->stepFrame();
			ImGui::EndDisabled();
			ImGui::SameLine();
			if(guideButton(app.present.fullscreen ? ICON_EXPAND "  Leave full screen" : ICON_EXPAND "  Full screen", false, k))
				app.requests.toggleFullscreen = true;
		}
		else if(app.guideTab == GUIDE_STATES) drawStatesTab(app, k, inner);
		else if(app.guideTab == GUIDE_SETTINGS) drawSettingsTab(app, k, inner);
		else if(app.guideTab == GUIDE_CONTROLLERS) drawControllersTab(app, k, inner);
		else
		{
			const int sdl = SDL_GetVersion();
			ImGui::PushFont(app.fonts.mono, 0.0f);
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			ImGui::Text("SDL %d.%d.%d  -  Dear ImGui %s", SDL_VERSIONNUM_MAJOR(sdl), SDL_VERSIONNUM_MINOR(sdl), SDL_VERSIONNUM_MICRO(sdl), IMGUI_VERSION);
			ImGui::PopStyleColor();
			ImGui::PopFont();
			ImGui::Spacing();
			if(guideButton(ICON_POWER_OFF "  Quit saturn", false, k)) app.requests.quit = true;
		}
		ImGui::EndChild();

		// The hint strip at the foot, on the header colour, with the panel's lower corners.
		const float footY = ImGui::GetCursorScreenPos().y;
		const float footHeight = ImGui::GetFrameHeight() + padY;
		draw->AddRectFilled(ImVec2(origin.x, footY), ImVec2(origin.x + width, footY + footHeight), theme::HEADER, GUIDE_ROUNDING * k, ImDrawFlags_RoundCornersBottom);
		draw->AddLine(ImVec2(origin.x, footY), ImVec2(origin.x + width, footY), theme::LINE);
		ImGui::SetCursorPos(ImVec2(padX, ImGui::GetCursorPosY() + padY * 0.5f));
		guideHint("A", theme::OK, "Select");
		guideHint("B", theme::BAD, "Back");
		guideHint("LB RB", theme::DIM, "Tabs");
		guideHint("Home / Esc", theme::MUTED, "Resume");
		ImGui::NewLine();
		ImGui::Dummy(ImVec2(0.0f, padY * 0.5f));
		ImGui::End();
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor();
	}

	// One icon button of the in-game bar: no frame until the pointer is on it, its name as a tooltip.
	static bool barButton(const char* icon, const char* tip, bool on = false)
	{
		ImGui::PushStyleColor(ImGuiCol_Button, on ? theme::ACCENT_SOFT : theme::HEADER);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::RAISED);
		ImGui::PushStyleColor(ImGuiCol_Text, on ? theme::ACCENT : theme::MUTED);
		const bool pressed = ImGui::Button(icon);
		ImGui::PopStyleColor(3);
		ImGui::SetItemTooltip("%s", tip);
		return pressed;
	}

	// How long the in-game bar stays after the pointer last moved: long enough to reach it, short enough that the
	// picture is whole again while playing.
	constexpr double GAME_BAR_IDLE_SECONDS = 2.0;

	// The bar while a game runs: only play or pause and stop on the left, the development layer and full screen
	// on the right, as icons (Sebas, 29-11-2026: "cuando esta en juego, minimo, solo full screen, stop, play, dev").
	// It floats over the picture and shows while the pointer moves, rests on it or the game is paused, in a window
	// and in full screen alike. Everything else is in the pause guide (Home or Esc).
	static void drawGameBar(App& app)
	{
		static double lastMoved = 0.0;
		const ImGuiIO& io = ImGui::GetIO();
		const double now = ImGui::GetTime();
		const bool pointerMoved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
		const bool pointerOnBar = io.MousePos.y >= 0.0f && io.MousePos.y < ImGui::GetFrameHeight() * 2.0f;
		if(pointerMoved || pointerOnBar || app.core->paused()) lastMoved = now;
		if(now - lastMoved > GAME_BAR_IDLE_SECONDS) return;
		if(!ImGui::BeginMainMenuBar()) return;
		const bool paused = app.core->paused();
		if(barButton(paused ? ICON_PLAY : ICON_PAUSE, paused ? "Play (Space)" : "Pause (Space)")) app.core->setPaused(!paused);
		if(barButton(ICON_STOP, "Stop: end the run")) app.requests.stop = true;
		const ImGuiStyle& style = ImGui::GetStyle();
		const float button = ImGui::CalcTextSize(ICON_EXPAND).x + 2.0f * style.FramePadding.x;
#if SATURN_DEV_LAYER
		const int rightButtons = 2;
#else
		const int rightButtons = 1;
#endif
		ImGui::SameLine(ImGui::GetWindowWidth() - rightButtons * (button + style.ItemSpacing.x) - style.WindowPadding.x);
#if SATURN_DEV_LAYER
		if(barButton(ICON_BUG, "Development panels (F12)", app.devVisible)) app.devVisible = !app.devVisible;
#endif
		if(barButton(ICON_EXPAND, "Full screen (Alt+Enter)")) app.requests.toggleFullscreen = true;
		ImGui::EndMainMenuBar();
	}

	// `text` cut to `width` with an ellipsis, so a long file name never runs under the button beside it.
	static std::string fitted(const std::string& text, float width)
	{
		if(ImGui::CalcTextSize(text.c_str()).x <= width) return text;
		static const char* const ELLIPSIS = "...";
		std::string cut = text;
		while(!cut.empty() && ImGui::CalcTextSize((cut + ELLIPSIS).c_str()).x > width) cut.pop_back();
		return cut + ELLIPSIS;
	}

	void drawUserLayer(App& app)
	{
		float k = ImGui::GetFontSize() / theme::FONT_SIZE;
		const bool inGame = app.core && app.core->started();
		if(inGame) drawGameBar(app);

		// 1. The menu bar, on the start screen; in a game, drawGameBar's.
		if(!inGame && app.menuBarVisible && ImGui::BeginMainMenuBar())
		{
			// The brand: an accent dot, then "saturn" in the bold font.
			ImDrawList* dl = ImGui::GetWindowDrawList();
			ImVec2 dotPos = ImGui::GetCursorScreenPos();
			dotPos.x += BRAND_DOT_RADIUS * k;
			dotPos.y += ImGui::GetTextLineHeight() * 0.5f;
			dl->AddCircleFilled(dotPos, BRAND_DOT_RADIUS * k, theme::ACCENT);
			ImGui::Dummy(ImVec2(BRAND_DOT_RADIUS * 2.0f * k, 0.0f));
			ImGui::SameLine();
			ImGui::PushFont(app.fonts.uiBold, 0.0f);
			ImGui::TextUnformatted("saturn");
			ImGui::PopFont();
			ImGui::Spacing();

			// File menu.
			if(ImGui::BeginMenu("File"))
			{
				if(ImGui::MenuItem(ICON_COMPACT_DISC "  Open disc...", "Ctrl+O"))
					app.requests.openDisc = true;
				if(ImGui::MenuItem(ICON_MICROCHIP "  Choose BIOS..."))
					app.requests.openBios = true;
				ImGui::Separator();
				if(ImGui::MenuItem(ICON_POWER_OFF "  Quit", "Alt+F4"))
					app.requests.quit = true;
				ImGui::EndMenu();
			}

			// Emulation menu, enabled only when the core is running.
			{
				if(ImGui::BeginMenu("Emulation", app.core && app.core->started()))
				{
					bool paused = app.core->paused();
					const char* pauseLabel = paused ? ICON_PLAY "  Resume" : ICON_PAUSE "  Pause";
					if(ImGui::MenuItem(pauseLabel, "Space"))
						app.core->setPaused(!paused);
					if(ImGui::MenuItem(ICON_FORWARD_STEP "  Step one frame", "F10", false, paused))
						app.core->stepFrame();
					ImGui::EndMenu();
				}
			}

			// View menu.
			if(ImGui::BeginMenu("View"))
			{
				if(ImGui::MenuItem(ICON_DISPLAY "  Full screen", "Alt+Enter", app.present.fullscreen))
					app.requests.toggleFullscreen = true;
				// The same settings as the guide's Video section, so the file keeps them (#264).
				bool integer = app.present.integerScale, stretch = app.present.aspect == ASPECT_STRETCH;
				bool smooth = app.present.linearFilter, vsync = app.present.vsync;
				if(ImGui::MenuItem("Integer scaling", "", &integer)) viewSetting(app, KEY_INTEGER_SCALE, integer ? "true" : "false");
				if(ImGui::MenuItem("Stretch to fill", "", &stretch)) viewSetting(app, KEY_ASPECT, stretch ? "stretch" : "tv");
				if(ImGui::MenuItem("Smooth filter", "", &smooth)) viewSetting(app, KEY_FILTER, smooth ? "linear" : "nearest");
				if(ImGui::MenuItem("Vsync", "", &vsync)) viewSetting(app, KEY_VSYNC, vsync ? "true" : "false");
				ImGui::EndMenu();
			}

#if SATURN_DEV_LAYER
			drawDevMenu(app);
#endif

			ImGui::EndMainMenuBar();
		}

		// 2. The start screen, when no disc runs.
		if(!(app.core && app.core->started()))
		{
			ImVec2 workPos = ImGui::GetMainViewport()->WorkPos;
			ImVec2 workSize = ImGui::GetMainViewport()->WorkSize;
			ImGui::SetNextWindowPos(workPos);
			ImGui::SetNextWindowSize(workSize);
			ImGui::Begin("start_screen", nullptr,
				ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
				ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoBringToFrontOnFocus);

			// Centre the card.
			float cardW = START_CARD_WIDTH * k;
			ImGui::SetCursorPosX((workSize.x - cardW) * 0.5f);
			ImGui::SetCursorPosY(workSize.y * START_CARD_Y);

			ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::SURFACE);
			ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::ROUNDING);
			ImGui::BeginChild("start_card", ImVec2(cardW, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);

			ImGui::PushFont(app.fonts.uiBold, 0.0f);
			ImGui::TextUnformatted("Play a disc");
			ImGui::PopFont();
			ImGui::Spacing();
			ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
			ImGui::TextWrapped("saturn runs your own discs and your own BIOS: it carries neither.");
			ImGui::PopStyleColor();
			ImGui::Spacing();
			ImGui::Spacing();

			// Extract the file name (the part after the last '/' or '\\').
			auto fileName = [](const std::string& path) -> std::string
			{
				size_t pos = path.find_last_of("/\\");
				if(pos == std::string::npos)
					return path;
				return path.substr(pos + 1);
			};

			// The buttons sit at the card's right edge: the row's start and width, taken before the row's text.
			const float rowX = ImGui::GetCursorPosX();
			const float buttonX = rowX + ImGui::GetContentRegionAvail().x - START_BTN_WIDTH * k;

			// Row 1: BIOS.
			ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
			ImGui::TextUnformatted(ICON_MICROCHIP "  BIOS");
			ImGui::PopStyleColor();
			ImGui::SameLine();
			ImGui::PushFont(app.fonts.mono, 0.0f);
			if(app.biosPath.empty())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, theme::BAD);
				ImGui::TextUnformatted("not chosen");
				ImGui::PopStyleColor();
			}
			else
			{
				ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
				ImGui::TextUnformatted(fitted(fileName(app.biosPath), buttonX - ImGui::GetCursorPosX() - ImGui::GetStyle().ItemSpacing.x).c_str());
				ImGui::PopStyleColor();
			}
			ImGui::PopFont();
			ImGui::SameLine(buttonX);
			if(ImGui::Button("Choose...", ImVec2(START_BTN_WIDTH * k, 0.0f)))
				app.requests.openBios = true;
			ImGui::Spacing();

			// Row 2: Disc (primary button).
			ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
			ImGui::TextUnformatted(ICON_COMPACT_DISC "  Disc");
			ImGui::PopStyleColor();
			ImGui::SameLine();
			ImGui::PushFont(app.fonts.mono, 0.0f);
			if(app.discPath.empty())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, theme::BAD);
				ImGui::TextUnformatted("not chosen");
				ImGui::PopStyleColor();
			}
			else
			{
				ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
				ImGui::TextUnformatted(fitted(fileName(app.discPath), buttonX - ImGui::GetCursorPosX() - ImGui::GetStyle().ItemSpacing.x).c_str());
				ImGui::PopStyleColor();
			}
			ImGui::PopFont();
			ImGui::SameLine(buttonX);
			// The primary button: accent background, dark text, slightly transparent on hover.
			ImVec4 accentF = ImGui::ColorConvertU32ToFloat4(theme::ACCENT);
			accentF.w = BTN_HOVER_ALPHA;
			ImGui::PushStyleColor(ImGuiCol_Button, theme::ACCENT);
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::ColorConvertFloat4ToU32(accentF));
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::ACCENT);
			ImGui::PushStyleColor(ImGuiCol_Text, theme::ON_ACCENT);
			if(ImGui::Button("Open...", ImVec2(START_BTN_WIDTH * k, 0.0f)))
				app.requests.openDisc = true;
			ImGui::PopStyleColor(4);
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			ImGui::TextUnformatted("A .cue, .iso, .bin or .img, or a disc folder.");
			ImGui::PopStyleColor();

			ImGui::EndChild();
			ImGui::PopStyleVar();
			ImGui::PopStyleColor();
			ImGui::End();
		}

		// 3. The notice.
		if(!app.notice.empty())
		{
			ImVec2 workPos = ImGui::GetMainViewport()->WorkPos;
			ImVec2 workSize = ImGui::GetMainViewport()->WorkSize;
			ImVec2 noticePos(workPos.x + workSize.x * 0.5f, workPos.y + workSize.y - NOTICE_BOTTOM_GAP * k);
			ImGui::SetNextWindowPos(noticePos, ImGuiCond_Appearing, ImVec2(0.5f, 1.0f));
			ImGui::PushStyleColor(ImGuiCol_WindowBg, theme::RAISED);
			ImGui::Begin("notice", nullptr,
				ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
				ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
			ImGui::PushStyleColor(ImGuiCol_Text, theme::ACCENT);
			ImGui::TextUnformatted(ICON_TRIANGLE_EXCLAMATION);
			ImGui::PopStyleColor();
			ImGui::SameLine();
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + NOTICE_WRAP_WIDTH * k);
			ImGui::TextUnformatted(app.notice.c_str());
			ImGui::PopTextWrapPos();
			ImGui::SameLine();
			if(ImGui::SmallButton(ICON_XMARK))
				app.notice.clear();
			ImGui::End();
			ImGui::PopStyleColor();
		}

		// 4. The pause guide, over everything else.
		drawPauseGuide(app, k);
	}
}
}
