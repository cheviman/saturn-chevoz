/**
 *    Name:         ui_user.cpp
 *    Description:  saturn's user layer (#261): the menu bar, the start screen while no disc runs, and the notice.
 *    Version:      0.2.1
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_user.h"
#include "app/ui_theme.h"
#include "app/icons.h"

#include <imgui.h>

#if SATURN_DEV_LAYER
#include "app/ui_dev.h"
#endif

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>
#include <string>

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

	enum GuideTab { GUIDE_GAME, GUIDE_SETTINGS, GUIDE_SYSTEM, GUIDE_TABS };
	// The tabs with something real behind them in #261; States and Controllers come with #264's save states and
	// mapping.
	static const char* const GUIDE_TAB_LABELS[GUIDE_TABS] = {
		ICON_PLAY "  Game", ICON_SLIDERS "  Settings", ICON_POWER_OFF "  System" };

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

	// One setting of the Settings tab: its name and what it does on the left, its checkbox on the right.
	static void guideToggle(const char* id, const char* label, const char* help, bool* value, float width)
	{
		ImGui::PushID(id);
		const float x = ImGui::GetCursorPosX();
		ImGui::BeginGroup();
		ImGui::TextUnformatted(label);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
		ImGui::TextUnformatted(help);
		ImGui::PopStyleColor();
		ImGui::EndGroup();
		ImGui::SameLine(x + width - ImGui::GetFrameHeight());
		ImGui::Checkbox("##on", value);
		ImGui::PopID();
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
		else if(app.guideTab == GUIDE_SETTINGS)
		{
			guideToggle("int", "Integer scaling", "Whole multiples of the console's lines only (leaves a border)", &app.present.integerScale, inner);
			ImGui::Separator();
			guideToggle("str", "Stretch to fill", "The whole screen, 4:3 or not: no bars on a wide screen", &app.present.stretch, inner);
			ImGui::Separator();
			guideToggle("lin", "Smooth filter", "Linear instead of nearest when the picture is scaled", &app.present.linearFilter, inner);
			ImGui::Separator();
			guideToggle("vsync", "Vsync", "The picture waits for the screen; the sound sets the game's speed either way", &app.present.vsync, inner);
		}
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
		if(!inGame && !app.galleryShown && app.menuBarVisible && ImGui::BeginMainMenuBar())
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
				ImGui::MenuItem("Integer scaling", "", &app.present.integerScale);
				ImGui::MenuItem("Stretch to fill", "", &app.present.stretch);
				ImGui::MenuItem("Smooth filter", "", &app.present.linearFilter);
				ImGui::MenuItem("Vsync", "", &app.present.vsync);
				ImGui::EndMenu();
			}

#if SATURN_DEV_LAYER
			drawDevMenu(app);
#endif

			ImGui::EndMainMenuBar();
		}

		// 2. The start screen, when no disc runs and no library folder is chosen (then the gallery has its place).
		if(!(app.core && app.core->started()) && !app.galleryShown)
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
			ImGui::TextUnformatted("A .cue, .chd, .iso, .bin or .img, or a disc folder.");
			ImGui::PopStyleColor();
			ImGui::Spacing();

			// Row 3: the library (#263): once a folder is chosen, the gallery is the first screen.
			ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
			ImGui::TextUnformatted(ICON_FOLDER_OPEN "  Library");
			ImGui::PopStyleColor();
			ImGui::SameLine(buttonX);
			if(ImGui::Button("Folder...", ImVec2(START_BTN_WIDTH * k, 0.0f)))
				app.requests.chooseLibrary = true;
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			ImGui::TextUnformatted("A folder of your discs: saturn shows them as a gallery.");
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
