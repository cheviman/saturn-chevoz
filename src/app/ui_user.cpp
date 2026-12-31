/**
 *    Name:         ui_user.cpp
 *    Description:  chevoz's user layer (#88): the in-game bar, the starting state, the notice, the
 *                  pause guide and the notice.
 *    Version:      0.4.0
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (the guide's buttons, underline and cards as the design's, #137), 27-12-2026 (0.4.0: the marks of the device in use, #371; the guide and the bar as the design's, #373), 27-12-2026 (0.3.1: the in-game bar keeps its strip in a window, #366), 22-12-2026 (#137: the set up screen), 14-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_user.h"
#include "app/ui_hints.h"
#include "app/ui_theme.h"
#include "app/icons.h"
#include "app/player_settings.h"
#include "app/ui_settings.h"
#include "app/state_slots.h"
#include "app/texture_cache.h"
#include "app/library.h"

#include <imgui.h>

#if CHEVOZ_DEV_LAYER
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
	// The notice's text wrap width in points (local/ui.pen, the bottom-centre notice).
	constexpr float NOTICE_WRAP_WIDTH = 520.0f;
	// The notice's distance above the viewport's bottom edge in points (local/ui.pen).
	constexpr float NOTICE_BOTTOM_GAP = 24.0f;
	constexpr float NOTICE_BUTTON = 28.0f;
	// The pause guide (local/ui.pen, "Pause guide (full screen)"): its width, corners and paddings in points, the
	// scrim over the game, the title's size and the port ring's.
	constexpr float GUIDE_WIDTH = 880.0f;
	constexpr float GUIDE_ROUNDING = 18.0f;
	constexpr float GUIDE_PAD_X = 24.0f;
	constexpr float GUIDE_PAD_Y = 18.0f;
	constexpr float GUIDE_BODY_HEIGHT = 230.0f;     // the tallest tab's rows (Settings: four toggles), so switching tabs doesn't jump
	constexpr ImU32 GUIDE_SCRIM = IM_COL32(0x14, 0x14, 0x13, 0xB3);   // the design's scrim: 70% of the dark BG
	constexpr float GUIDE_TITLE_SIZE = 18.0f;
	// The pad's name at 12 points and the clock at 15, 14 apart (local/ui.pen, "Pause guide (full screen)"). The marks and
	// what they do are ui_hints.h's: the pen's 10 to 12 points couldn't be read (#371).
	constexpr float STATUS_SIZE = 12.0f;
	constexpr float CLOCK_SIZE = 15.0f;
	constexpr float STATUS_GAP = 14.0f;
	// The starting state over the BIOS's black, in the dark tokens: a ring as the guide's, one arc of it turning.
	constexpr float START_RING_RADIUS = 18.0f;
	constexpr float START_RING_SPEED = 4.0f;        // radians a second
	constexpr float START_RING_ARC = 1.31f;         // the lit quarter's length, as the guide's ring
	constexpr float START_LINE_GAP = 6.0f;
	constexpr ImU32 START_RING_REST = IM_COL32(0x36, 0x35, 0x31, 0xFF);   // the dark LINE
	constexpr float RING_RADIUS = 15.0f;
	constexpr float RING_THICKNESS = 3.0f;
	constexpr float RING_ARC_FIRST = 3.40f;         // port 1's lit quarter, upper left as on the 360's ring (radians)
	constexpr float RING_ARC_LAST = 4.71f;
	constexpr int RING_SEGMENTS = 32;
	constexpr float TAB_UNDERLINE = 3.0f;
	constexpr float TAB_HEIGHT = 38.0f;
	constexpr float TAB_PAD_X = 16.0f;
	constexpr float TAB_ICON_GAP = 8.0f;
	constexpr float TAB_GAP = 4.0f;
	constexpr float GUIDE_BUTTON_HEIGHT = 40.0f;
	constexpr float GUIDE_BUTTON_PAD_X = 16.0f;
	constexpr float GUIDE_BUTTON_ROUNDING = 10.0f;
	constexpr int CLOCK_TEXT_SIZE = 8;              // "HH:MM" and its terminator
	constexpr int GUIDE_TEXT_SIZE = 128;

	enum GuideTab { GUIDE_GAME, GUIDE_STATES, GUIDE_SETTINGS, GUIDE_CONTROLLERS, GUIDE_SYSTEM, GUIDE_TABS };
	// The design's five tabs (local/ui.pen): States and Controllers came with #91's save states and mapping.
	static const char* const GUIDE_TAB_LABELS[] = { "Game", "States", "Settings", "Controllers", "System" };
	static const char* const GUIDE_TAB_ICONS[] = { ICON_PLAY, ICON_FLOPPY_DISK, ICON_SLIDERS, ICON_GAMEPAD, ICON_POWER_OFF };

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
	static bool guideButton(App& app, const char* label, bool primary, float k)
	{
		ImGui::PushFont(app.fonts.uiBold, theme::FONT_SIZE * k);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(GUIDE_BUTTON_PAD_X * k, ImGui::GetStyle().FramePadding.y));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, GUIDE_BUTTON_ROUNDING * k);
		if(primary)
		{
			ImGui::PushStyleColor(ImGuiCol_Button, theme::ACCENT);
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::ACCENT);
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::ACCENT);
			ImGui::PushStyleColor(ImGuiCol_Text, theme::ON_ACCENT);
		}
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, primary ? 0.0f : 1.0f);
		const bool pressed = ImGui::Button(label, ImVec2(0.0f, GUIDE_BUTTON_HEIGHT * k));
		ImGui::PopStyleVar(3);
		if(primary) ImGui::PopStyleColor(4);
		ImGui::PopFont();
		return pressed;
	}

	// A button and what it does, for the guide's hint strip. True when the pointer clicked it: a player with a mouse does
	// what a hint says by clicking it (Sebas, 30-11-2026: "lo hiciste pensado en control nada más", "no tenés forma de
	// volver"). The pad's focus never stops on a hint.
	static bool guideHint(App& app, float k, const HintMark& mark, const char* what)
	{
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const float d = HINT_MARK * k, markW = markWidth(app, mark, k);
		const ImVec2 ws = app.fonts.ui->CalcTextSizeA(HINT_TEXT * k, FLT_MAX, 0.0f, what);
		ImGui::Dummy(ImVec2(markW + HINT_MARK_GAP * k + ws.x, d));
		const bool hovered = ImGui::IsItemHovered();
		drawMark(app, dl, ImVec2(at.x, at.y + d * 0.5f), mark, k);
		dl->AddText(app.fonts.ui, HINT_TEXT * k, ImVec2(at.x + markW + HINT_MARK_GAP * k, at.y + (d - ws.y) * 0.5f), hovered ? theme::ACCENT : theme::TEXT, what);
		if(hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		const bool clicked = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
		ImGui::SameLine(0.0f, HINT_SPACING * k);
		return clicked;
	}

	// The States tab's slot card (local/ui.pen, "Pause guide (full screen)"): its size, corners and inset, and how
	// much of its height the thumbnail takes; the selected card's border is drawn thicker.
	constexpr int STATE_CARDS_SHOWN = 5;             // whole cards in the panel's width; the rest scroll
	constexpr float STATE_CARD_GAP = 14.0f;
	constexpr float STATE_CARD_HEIGHT = 158.0f;
	constexpr float STATE_CARD_ROUNDING = 12.0f;
	constexpr float STATE_THUMB_ROUNDING = 8.0f;
	constexpr float STATE_EMPTY_ICON = 22.0f;
	constexpr float STATE_CARD_BORDER_SELECTED = 2.5f;
	constexpr float STATE_NAME_SIZE = 13.0f;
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

	std::string pausedLine(int64_t frame, int64_t playedSeconds)
	{
		std::string number = std::to_string(frame);
		for(int at = static_cast<int>(number.size()) - 3; at > 0; at -= 3) number.insert(static_cast<size_t>(at), 1, ',');
		std::string line = "Paused \xC2\xB7 frame " + number;
		if(playedSeconds >= 0) line += " \xC2\xB7 " + playedText(playedSeconds) + " played";
		return line;
	}

	static std::tm localTime(std::time_t t)
	{
		std::tm tm{};
#ifdef _WIN32
		localtime_s(&tm, &t);
#else
		localtime_r(&t, &tm);
#endif
		return tm;
	}

	std::string slotDateText(int64_t when, int64_t now)
	{
		const std::tm then = localTime(static_cast<std::time_t>(when));
		std::tm day = localTime(static_cast<std::time_t>(now));
		const auto same = [&then](const std::tm& d) { return then.tm_year == d.tm_year && then.tm_yday == d.tm_yday; };
		char clock[8], text[32];
		std::strftime(clock, sizeof clock, "%H:%M", &then);
		if(same(day)) return std::string("Today ") + clock;
		// The day before, from noon: a day of 23 or 25 hours doesn't move it.
		day.tm_hour = 12;
		day.tm_mday -= 1;
		day.tm_isdst = -1;
		std::mktime(&day);
		if(same(day)) return std::string("Yesterday ") + clock;
		std::strftime(text, sizeof text, "%Y-%m-%d %H:%M", &then);
		return text;
	}

	constexpr float EDGE_LINE = 2.0f;            // the guide's body past its last button, whose right border it cut
	constexpr float STATE_BAR_GAP = 6.0f;        // the cards and their scroll bar

	static void drawStatesTab(App& app, float k, float inner)
	{
		const bool running = app.core && app.core->started();
		if(!running)
		{
			ImGui::TextDisabled("Save states need a game running.");
			return;
		}
		refreshSlots(app);

		// NavFlattened, as the body: down from the tabs stopped on the strip, a ring around the five cards.
		ImGui::BeginChild("##slots", ImVec2(inner + EDGE_LINE * k, (STATE_CARD_HEIGHT + STATE_BAR_GAP) * k + ImGui::GetStyle().ScrollbarSize),
			ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoBackground);
		for(int slot = 0; slot < STATE_SLOTS; slot++)
		{
			ImGui::PushID(slot);
			if(slot) ImGui::SameLine(0.0f, STATE_CARD_GAP * k);
			const float w = (inner - (STATE_CARDS_SHOWN - 1) * STATE_CARD_GAP * k) / STATE_CARDS_SHOWN;
			const float h = STATE_CARD_HEIGHT * k;
			const ImVec2 at = ImGui::GetCursorScreenPos();
			const bool selected = app.slotSelected == slot;
			const bool clicked = theme::navButton("##card", ImVec2(w, h));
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
					draw->AddRectFilled(picMin, picMax, theme::BG, STATE_THUMB_ROUNDING * k);
					theme::drawIcon(draw, app.fonts.ui, STATE_EMPTY_ICON * k, ImVec2(at.x + w * 0.5f, picMin.y + picH * 0.5f), theme::DIM, ICON_FLOPPY_DISK);
				}
			}
			else
			{
				draw->AddRectFilled(picMin, picMax, theme::BG, STATE_THUMB_ROUNDING * k);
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
			draw->AddText(app.fonts.uiBold, STATE_NAME_SIZE * k, ImVec2(at.x + pad, textY), theme::TEXT, name);
			const std::string date = info.exists ? slotDateText(info.savedAt, static_cast<int64_t>(std::time(nullptr))) : "Empty";
			draw->AddText(ImGui::GetFont(), theme::FONT_SIZE_SMALL * k, ImVec2(at.x + pad, textY + (STATE_NAME_SIZE + 2.0f) * k), theme::DIM, date.c_str());
			ImGui::PopID();
		}
		ImGui::EndChild();

		const bool busy = app.core->stateBusy();
		const int sel = app.slotSelected;
		const bool selExists = (sel < (int)app.slots.size()) && app.slots[sel].exists;
		const std::string path = stateSlotPath(app.settings.folder(), app.core->discProduct(), sel);

		// The buttons name the slot they act on; X saves to it (the design's hint).
		const std::string slotName = sel == STATE_SLOT_QUICK ? std::string("Quick") : "Slot " + std::to_string(sel);
		const std::string loadLabel = ICON_ARROW_ROTATE_LEFT "  Load " + slotName + "###load";
		const std::string saveLabel = ICON_FLOPPY_DISK "  " + (selExists ? "Save over " + slotName : std::string("Save here")) + "###save";
		if(!busy && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false)) app.core->saveState(path, sel);
		ImGui::BeginDisabled(busy || !selExists);
		if(guideButton(app, loadLabel.c_str(), true, k)) app.core->loadState(path);
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(busy);
		if(guideButton(app, saveLabel.c_str(), false, k)) app.core->saveState(path, sel);
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(busy || !selExists);
		if(guideButton(app, ICON_XMARK "  Delete", false, k))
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

	// The guide's Settings tab: the Settings page's sections as buttons, five to a row; each opens the page on it.
	constexpr int GUIDE_SECTIONS_PER_ROW = 5;

	static void drawSettingsTab(App& app, float k, float inner)
	{
		static const int SECTIONS[] = { SECTION_VIDEO, SECTION_AUDIO, SECTION_CONTROLLERS, SECTION_STATES, SECTION_BACKUP,
			SECTION_BIOS, SECTION_EXPANSION, SECTION_SAROO, SECTION_LIBRARY, SECTION_LOG };
		static const char* const LABELS[] = { ICON_DISPLAY "  Video", ICON_VOLUME_HIGH "  Audio", ICON_GAMEPAD "  Controllers",
			ICON_FLOPPY_DISK "  Save states", ICON_HARD_DRIVE "  Backup RAM", ICON_MICROCHIP "  BIOS and region",
			ICON_PLUG "  Expansion", ICON_SD_CARD "  SAROO", ICON_FOLDER_OPEN "  Library", ICON_FILE_LINES "  Log" };
		const int count = static_cast<int>(sizeof SECTIONS / sizeof SECTIONS[0]);
		const float spacing = ImGui::GetStyle().ItemSpacing.x;
		const float w = (inner - (GUIDE_SECTIONS_PER_ROW - 1) * spacing) / GUIDE_SECTIONS_PER_ROW;
		for(int i = 0; i < count; i++)
		{
			if(i % GUIDE_SECTIONS_PER_ROW) ImGui::SameLine();
			ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
			if(ImGui::Button(LABELS[i], ImVec2(w, GUIDE_BUTTON_HEIGHT * k))) openSettingsPage(app, SECTIONS[i]);
			ImGui::PopStyleVar();
		}
		ImGui::Spacing();
		ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
		ImGui::TextWrapped("Global values, or this game's own: the page's switch at the top of its side bar.");
		ImGui::PopStyleColor();
	}

	// The guide's Controllers tab: what each port reads, and the way to the Settings page's mapping.
	static void drawControllersTab(App& app, float k, float inner)
	{
		(void)inner;
		for(int port = 0; port < 2; port++)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, theme::TEXT);
			ImGui::Text(ICON_GAMEPAD "  Port %d", port + 1);
			ImGui::PopStyleColor();
			ImGui::SameLine();
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			const char* name = app.pads[port] ? SDL_GetGamepadName(app.pads[port]) : nullptr;
			if(app.pads[port]) ImGui::TextUnformatted(name ? name : "Gamepad");
			else ImGui::TextUnformatted(port == 0 ? "the keyboard" : "nothing");
			ImGui::PopStyleColor();
		}
		ImGui::Spacing();
		if(guideButton(app, ICON_SLIDERS "  Map the buttons", true, k)) openSettingsPage(app, SECTION_CONTROLLERS);
	}

	// The pause guide: a panel over the paused game with its tabs, driven by the pad (A selects, B closes, the
	// shoulders change tab) or by the mouse, as the design's "Pause guide (full screen)".
	static void drawPauseGuide(App& app, float k)
	{
		// The Settings page covers the guide and takes the pad while it is open.
		if(!app.guideOpen || app.settingsPageOpen) return;
		const ImGuiViewport* view = ImGui::GetMainViewport();

		// The pad's focus follows the tab the shoulders choose: left on the tab before, its ring said "Game" over
		// another tab's body (seen 30-11-2026, #137).
		const int tabBefore = app.guideTab;
		if(ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) app.guideTab = (app.guideTab + GUIDE_TABS - 1) % GUIDE_TABS;
		if(ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) app.guideTab = (app.guideTab + 1) % GUIDE_TABS;
		if(ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) { toggleGuide(app); return; }

		ImGui::GetBackgroundDrawList()->AddRectFilled(view->Pos, ImVec2(view->Pos.x + view->Size.x, view->Pos.y + view->Size.y), GUIDE_SCRIM);
		// A click on the scrim, outside the panel, closes the guide as B does: the pointer's way back from any tab.
		bool closeAsked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !ImGui::IsAnyItemActive();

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
		ImGui::TextUnformatted(running && !app.core->discTitle().empty() ? app.core->discTitle().c_str() : "chevoz");
		ImGui::PopFont();
		const std::string line = running ? pausedLine(app.core->frameCount(), app.playedSeconds) : std::string("No disc running");
		ImGui::PushFont(app.fonts.mono, 0.0f);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
		ImGui::TextUnformatted(line.c_str());
		ImGui::PopStyleColor();
		ImGui::PopFont();
		ImGui::EndGroup();
		char clock[CLOCK_TEXT_SIZE] = "";
		SDL_Time now = 0;
		SDL_DateTime local;
		if(SDL_GetCurrentTime(&now) && SDL_TimeToDateTime(now, &local, true)) snprintf(clock, sizeof clock, "%02d:%02d", local.hour, local.minute);
		// The status at the head's right: port 1's pad by its name, then the clock.
		const char* padName = app.pads[0] ? SDL_GetGamepadName(app.pads[0]) : nullptr;
		const std::string status = app.pads[0] ? std::string(padName ? padName : "Gamepad") : std::string();
		const ImVec2 cs = app.fonts.mono->CalcTextSizeA(CLOCK_SIZE * k, FLT_MAX, 0.0f, clock);
		const ImVec2 ss = app.fonts.ui->CalcTextSizeA(STATUS_SIZE * k, FLT_MAX, 0.0f, status.c_str());
		draw->AddText(app.fonts.mono, CLOCK_SIZE * k, ImVec2(origin.x + padX + inner - cs.x, centre.y - cs.y * 0.5f), theme::TEXT, clock);
		if(!status.empty())
		{
			const float nameX = origin.x + padX + inner - cs.x - STATUS_GAP * k - ss.x;
			draw->AddText(app.fonts.ui, STATUS_SIZE * k, ImVec2(nameX, centre.y - ss.y * 0.5f), theme::MUTED, status.c_str());
			theme::drawIcon(draw, app.fonts.ui, CLOCK_SIZE * k, ImVec2(nameX - (6.0f + CLOCK_SIZE * 0.5f) * k, centre.y), theme::OK, ICON_GAMEPAD);
		}

		// The tabs, the selected one underlined in the accent on the rule, then the shoulders that go through them. The pen
		// has a shoulder at each side: with no pad in use there is none, and the tabs would move under the pointer.
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() + padY * 0.5f);
		app.hintsShown.clear();
		const ImVec2 tabs(origin.x + padX, ImGui::GetCursorScreenPos().y);
		const float tabH = TAB_HEIGHT * k, ruleY = tabs.y + tabH;
		draw->AddLine(ImVec2(origin.x, ruleY), ImVec2(origin.x + width, ruleY), theme::LINE);
		float tabX = tabs.x;
		for(int tab = 0; tab < GUIDE_TABS; tab++)
		{
			const bool on = app.guideTab == tab;
			ImFont* const font = on ? app.fonts.uiBold : app.fonts.ui;
			const ImVec2 ts = font->CalcTextSizeA(theme::FONT_SIZE * k, FLT_MAX, 0.0f, GUIDE_TAB_LABELS[tab]);
			const ImVec2 lo(tabX, tabs.y), hi(tabX + (2.0f * TAB_PAD_X + theme::FONT_SIZE + TAB_ICON_GAP) * k + ts.x, ruleY);
			ImGui::SetCursorScreenPos(lo);
			if(on && tabBefore != app.guideTab) ImGui::SetKeyboardFocusHere();
			ImGui::PushID(tab);
			if(theme::navButton("##tab", ImVec2(hi.x - lo.x, hi.y - lo.y))) app.guideTab = tab;
			ImGui::PopID();
			const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
			if(hot) draw->AddRectFilled(ImVec2(lo.x, lo.y + 2.0f * k), ImVec2(hi.x, hi.y - 4.0f * k), theme::RAISED, theme::ROUNDING_ROW * k);
			if(ImGui::IsItemFocused() && app.hintPad)
				draw->AddRect(ImVec2(lo.x, lo.y + 2.0f * k), ImVec2(hi.x, hi.y - 4.0f * k), theme::ACCENT, theme::ROUNDING_ROW * k, 0, theme::FOCUS_RING * k);
			const float cy = (lo.y + hi.y) * 0.5f - k;
			theme::drawIcon(draw, app.fonts.ui, theme::FONT_SIZE * k, ImVec2(lo.x + (TAB_PAD_X + theme::FONT_SIZE * 0.5f) * k, cy), on ? theme::ACCENT : theme::DIM, GUIDE_TAB_ICONS[tab]);
			draw->AddText(font, theme::FONT_SIZE * k, ImVec2(lo.x + (TAB_PAD_X + theme::FONT_SIZE + TAB_ICON_GAP) * k, cy - ts.y * 0.5f), on ? theme::TEXT : theme::MUTED, GUIDE_TAB_LABELS[tab]);
			if(on) draw->AddRectFilled(ImVec2(lo.x, hi.y - TAB_UNDERLINE * k), hi, theme::ACCENT);
			tabX = hi.x + TAB_GAP * k;
		}
		if(app.hintPad)
		{
			const float cy = tabs.y + tabH * 0.5f - k;
			tabX += HINT_MARK_GAP * k;
			tabX += drawMark(app, draw, ImVec2(tabX, cy), padMark(app.hintPad, PadButton::LEFT_SHOULDER), k) + HINT_MARK_GAP * 0.5f * k;
			drawMark(app, draw, ImVec2(tabX, cy), padMark(app.hintPad, PadButton::RIGHT_SHOULDER), k);
		}
		ImGui::SetCursorScreenPos(ImVec2(origin.x, ruleY));

		// The selected tab's body, at a fixed height.
		ImGui::SetCursorPos(ImVec2(padX, ImGui::GetCursorPosY() + padY));
		// NavFlattened: the dpad goes from the tabs down into the body. ImGui scores a child's items for a move only
		// when the child is flattened (imgui.cpp, ItemAdd), so the pad stayed on the tabs and reached no button
		// (app_guide fails without it).
		ImGui::BeginChild("##tab", ImVec2(inner + EDGE_LINE * k, GUIDE_BODY_HEIGHT * k), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoBackground);
		if(app.guideTab == GUIDE_GAME)
		{
			if(running)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
				ImGui::Text("%s  -  %s", app.core->discProduct().c_str(), app.core->discTitle().c_str());
				ImGui::PopStyleColor();
				ImGui::Spacing();
			}
			if(guideButton(app, ICON_PLAY "  Resume", true, k)) toggleGuide(app);
			ImGui::SameLine();
			ImGui::BeginDisabled(!running);
			if(guideButton(app, ICON_FORWARD_STEP "  Step one frame", false, k)) app.core->stepFrame();
			ImGui::EndDisabled();
			ImGui::SameLine();
			if(guideButton(app, app.present.fullscreen ? ICON_EXPAND "  Leave full screen" : ICON_EXPAND "  Full screen", false, k))
				app.requests.toggleFullscreen = true;
			// The pad's way out of a game (#90, #130): the in-game bar's Stop is the pointer's, and the guide had
			// none, so a player with a pad alone couldn't go back to the gallery or change the game.
			ImGui::SameLine();
			ImGui::BeginDisabled(!running);
			if(guideButton(app, ICON_STOP "  Stop", false, k)) app.requests.stop = true;
			ImGui::EndDisabled();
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
			if(guideButton(app, ICON_POWER_OFF "  Quit chevoz", false, k)) app.requests.quit = true;
		}
		ImGui::EndChild();

		// The hint strip at the foot, on the header colour, with the panel's lower corners.
		const float footY = ImGui::GetCursorScreenPos().y;
		const float footHeight = HINT_MARK * k + padY;
		draw->AddRectFilled(ImVec2(origin.x, footY), ImVec2(origin.x + width, footY + footHeight), theme::HEADER, GUIDE_ROUNDING * k, ImDrawFlags_RoundCornersBottom);
		draw->AddLine(ImVec2(origin.x, footY), ImVec2(origin.x + width, footY), theme::LINE);
		ImGui::SetCursorPos(ImVec2(padX, ImGui::GetCursorPosY() + padY * 0.5f));
		// What the player is using, not a pad always (Sebas, 27-12-2026, #371). With the mouse the tabs and buttons say what
		// they do, and only the key that leaves is worth naming.
		if(app.hintPad)
		{
			guideHint(app, k, padMark(app.hintPad, PadButton::SOUTH), "Select");
			if(guideHint(app, k, padMark(app.hintPad, PadButton::EAST), "Back")) closeAsked = true;
			// A click on it does nothing: the States tab's button beside says the same.
			if(app.guideTab == GUIDE_STATES && running) guideHint(app, k, padMark(app.hintPad, PadButton::WEST), "Save here");
			if(guideHint(app, k, padMark(app.hintPad, PadButton::GUIDE), "Opens and closes this guide")) closeAsked = true;
		}
		else if(guideHint(app, k, keyMark("Esc"), "Opens and closes this guide")) closeAsked = true;
		// The panel ends where the strip does: the item spacing left a band of the panel's colour under it (seen 27-12-2026).
		ImGui::SetCursorScreenPos(ImVec2(origin.x, footY + footHeight));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		ImGui::Dummy(ImVec2(0.0f, 0.0f));
		ImGui::PopStyleVar();
		ImGui::End();
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor();
		if(closeAsked && app.guideOpen) toggleGuide(app);
	}

	// The in-game bar's measures in points (local/ui.pen, "In game (window)").
	constexpr float GAME_BAR_HEIGHT = 40.0f;
	constexpr float GAME_BAR_PAD = 8.0f;
	constexpr float GAME_BAR_GAP = 4.0f;
	constexpr float BAR_BUTTON_WIDTH = 32.0f;
	constexpr float BAR_BUTTON_HEIGHT = 30.0f;
	constexpr float BAR_BUTTON_ROUNDING = 6.0f;
	constexpr float BAR_BUTTON_ICON = 15.0f;

	// One icon button of the in-game bar, `x` points from its left: no box until the pointer is on it, its name as a tooltip.
	static bool barButton(App& app, float k, float x, const char* icon, const char* tip, bool on = false)
	{
		ImGui::SetCursorPos(ImVec2(x * k, (GAME_BAR_HEIGHT - BAR_BUTTON_HEIGHT) * 0.5f * k));
		const bool pressed = theme::iconButton(tip, icon, app.fonts.ui, ImVec2(BAR_BUTTON_WIDTH * k, BAR_BUTTON_HEIGHT * k), BAR_BUTTON_ICON * k,
			BAR_BUTTON_ROUNDING * k, on ? theme::ACCENT_SOFT : theme::HEADER, on ? theme::ACCENT : theme::MUTED, k);
		theme::tooltip(app.fonts.ui, tip, k);
		return pressed;
	}

	// Full screen: how long the in-game bar stays after the pointer last moved, long enough to reach it, short enough
	// that the picture is whole again while playing.
	constexpr double GAME_BAR_IDLE_SECONDS = 2.0;

	// The bar while a game runs: only play or pause and stop on the left, the development layer and full screen
	// on the right, as icons (Sebas, 29-11-2026: "cuando esta en juego, minimo, solo full screen, stop, play, dev").
	// In a window it is always there, in the strip gameBarHeight() keeps for it above the picture. In full screen it
	// floats over the picture and shows while the pointer moves, rests on it or the game is paused. Everything else is
	// in the pause guide (Home or Esc).
	static void drawGameBar(App& app)
	{
		const float k = ImGui::GetFontSize() / theme::FONT_SIZE;
		static double lastMoved = 0.0;
		const ImGuiIO& io = ImGui::GetIO();
		const double now = ImGui::GetTime();
		const bool pointerMoved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
		const bool pointerOnBar = io.MousePos.y >= 0.0f && io.MousePos.y < GAME_BAR_HEIGHT * k;
		if(pointerMoved || pointerOnBar || app.core->paused()) lastMoved = now;
		if(app.present.fullscreen && now - lastMoved > GAME_BAR_IDLE_SECONDS) return;
		// ImGui's bar is a frame high: the design's height is given as its padding.
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, (GAME_BAR_HEIGHT * k - ImGui::GetFontSize()) * 0.5f));
		const bool open = ImGui::BeginMainMenuBar();
		ImGui::PopStyleVar();
		if(!open) return;
		constexpr float STEP = BAR_BUTTON_WIDTH + GAME_BAR_GAP;
		const bool paused = app.core->paused();
		if(barButton(app, k, GAME_BAR_PAD, paused ? ICON_PLAY : ICON_PAUSE, paused ? "Play (Space)" : "Pause (Space)")) app.core->setPaused(!paused);
		if(barButton(app, k, GAME_BAR_PAD + STEP, ICON_STOP, "Stop: end the run")) app.requests.stop = true;
		const float right = ImGui::GetWindowWidth() / k - GAME_BAR_PAD - BAR_BUTTON_WIDTH;
#if CHEVOZ_DEV_LAYER
		if(barButton(app, k, right - 3.0f * STEP, ICON_BUG, "Development panels (F12)", app.devVisible)) app.devVisible = !app.devVisible;
		if(barButton(app, k, right - 2.0f * STEP, ICON_LAYER_GROUP, "Video viewers", videoViewersShown())) videoViewersShown() = !videoViewersShown();
#endif
		if(barButton(app, k, right - STEP, ICON_GEAR, "Settings")) openSettingsPage(app, SECTION_VIDEO);
		if(barButton(app, k, right, ICON_EXPAND, app.present.fullscreen ? "Leave full screen (Alt+Enter)" : "Full screen (Alt+Enter)")) app.requests.toggleFullscreen = true;
		ImGui::EndMainMenuBar();
	}

	float gameBarHeight(const App& app)
	{
		const bool strip = app.core && app.core->started() && !app.present.fullscreen;
		return strip ? GAME_BAR_HEIGHT * ImGui::GetFontSize() / theme::FONT_SIZE : 0.0f;
	}

	void drawUserLayer(App& app)
	{
		float k = ImGui::GetFontSize() / theme::FONT_SIZE;
		const bool inGame = app.core && app.core->started();
		if(inGame) drawGameBar(app);

		// The starting state, over the BIOS's black: a turning arc, the game's name and the frames run so far, which
		// keep counting while the machine runs, so a hang shows as a number that stopped.
		if(app.starting && !app.guideOpen && !app.settingsPageOpen)
		{
			const ImGuiViewport* view = ImGui::GetMainViewport();
			ImDrawList* dl = ImGui::GetForegroundDrawList();
			const ImVec2 centre(view->Pos.x + view->Size.x * 0.5f, view->Pos.y + view->Size.y * 0.5f);
			const float radius = START_RING_RADIUS * k;
			const float turn = (float)ImGui::GetTime() * START_RING_SPEED;
			dl->AddCircle(ImVec2(centre.x, centre.y - radius), radius, START_RING_REST, RING_SEGMENTS, RING_THICKNESS * k);
			dl->PathArcTo(ImVec2(centre.x, centre.y - radius), radius, turn, turn + START_RING_ARC, RING_SEGMENTS);
			dl->PathStroke(theme::dark::ACCENT, 0, RING_THICKNESS * k);
			const std::string title = app.core && !app.core->discTitle().empty() ? "Starting " + app.core->discTitle() : std::string("Starting");
			const ImVec2 ts = app.fonts.uiBold->CalcTextSizeA(GUIDE_TITLE_SIZE * k, FLT_MAX, 0.0f, title.c_str());
			dl->AddText(app.fonts.uiBold, GUIDE_TITLE_SIZE * k, ImVec2(centre.x - ts.x * 0.5f, centre.y + radius), theme::dark::TEXT, title.c_str());
			char line[GUIDE_TEXT_SIZE];
			snprintf(line, sizeof line, "The BIOS is booting the disc  -  frame %lld", app.startingFrames);
			const ImVec2 ls = app.fonts.mono->CalcTextSizeA(STATUS_SIZE * k, FLT_MAX, 0.0f, line);
			dl->AddText(app.fonts.mono, STATUS_SIZE * k, ImVec2(centre.x - ls.x * 0.5f, centre.y + radius + ts.y + START_LINE_GAP * k), theme::dark::DIM, line);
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
			if(theme::iconButton("##dismiss", ICON_XMARK, app.fonts.ui, ImVec2(NOTICE_BUTTON * k, NOTICE_BUTTON * k), theme::FONT_SIZE * k,
				theme::ROUNDING_ROW * k, theme::SURFACE, theme::TEXT, k))
				app.notice.clear();
			ImGui::End();
			ImGui::PopStyleColor();
		}

		// 4. The pause guide, over everything else but the Settings page.
		drawPauseGuide(app, k);
		// 5. The Settings page: the whole window while it is open.
		drawSettingsPage(app);
	}
}
}
