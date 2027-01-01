/**
 *    Name:         ui_settings.cpp
 *    Description:  chevoz's Settings page (#91): the whole window, a side bar of sections with the Global / game
 *                  switch, and each section's groups of rows (toggles, segmented choices, pickers, sliders), as
 *                  the design's "Settings · Video" and "Settings · Controllers" (local/ui.pen) draw them. Every row
 *                  reads and writes settings.ini through player_settings.h's keys; the pad alone reaches all of it.
 *    Version:      0.2.6
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (the Video page's line, now that the GPU may draw, #383), 31-12-2026 (outlines, chevron, line heights as the design's, #137), 31-12-2026 (the GPU rows say they are the window's, #382), 27-12-2026 (0.2.6: the marks of the device in use, #371; the design's head, rows and switches, #373), 27-12-2026 (0.2.5: the X that closes the page, #369; the frame rate in the title, #370), 26-12-2026 (0.2.4: a folder list a gamepad walks, for the first BIOS or library folder, and the
 *                  binding capture, taken from main.cpp so a test drives it, #91), 21-12-2026 (0.2.3: the Action Replay in Expansion, #295), 18-12-2026 (0.2.2: the GPU adapter row and the one in use, #293), 16-12-2026 (0.2.1: the port's kind, SATURN pad, 3D Control Pad or Arcade Racer, #260)
 *    Author:       Sebastian Toyos
 */
#include "app/ui_settings.h"
#include "app/ui_hints.h"
#include "machine/host_text.h"
#include "app/ui_theme.h"
#include "app/ui_user.h"
#include "app/bios_check.h"
#include "app/covers.h"
#include "app/region_check.h"
#include "app/icons.h"
#include "app/library.h"
#include "app/player_settings.h"
#include "app/state_slots.h"
#include "machine/machine.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace saturn
{
namespace app
{
	// The page's measures in points at a scale of 1 (local/ui.pen, "Settings · Video", a 1280x720 frame).
	constexpr float NAV_WIDTH = 280.0f;            // the side bar
	constexpr float NAV_PAD_X = 16.0f;
	constexpr float NAV_PAD_Y = 28.0f;
	constexpr float NAV_HEAD_PAD_X = 12.0f;        // "Settings" and the scope switch, inside the side bar's padding
	constexpr float NAV_HEAD_BOTTOM = 18.0f;
	constexpr float NAV_ITEM_HEIGHT = 40.0f;
	constexpr float NAV_ITEM_GAP = 4.0f;
	constexpr float NAV_ITEM_PAD_X = 12.0f;
	constexpr float NAV_ICON_GAP = 12.0f;          // the icon's slot and the label
	constexpr float NAV_ICON_SLOT = 15.0f;         // the design's icons are 15 points wide
	constexpr float NAV_BAR_WIDTH = 3.0f;          // the selected section's accent bar
	constexpr float NAV_BAR_HEIGHT = 20.0f;
	constexpr float CONTENT_PAD_X = 40.0f;
	constexpr float CONTENT_PAD_TOP = 28.0f;       // to the title
	constexpr float CONTENT_GAP = 22.0f;           // between the head and each group
	constexpr float CONTENT_MAX_WIDTH = 920.0f;    // the groups' width in the design; a wider window centres them
	constexpr float SUBTITLE_SIZE = 13.0f;
	constexpr float HEAD_GAP = 4.0f;               // the title and its line
	// The design's line of text is 1.21 of its size (Inter's), ImGui's is the size itself: under the title and its line
	// the groups sat 7 points higher than the frame's.
	constexpr float LINE_SPARE = 0.21f;
	constexpr float GROUP_ROUNDING = 12.0f;
	constexpr float ROW_PAD_X = 18.0f;
	constexpr float ROW_PAD_Y = 14.0f;
	constexpr float ROW_LABEL_GAP = 3.0f;          // the label and its help line
	constexpr float ROW_CONTROL_GAP = 16.0f;       // the label's block and the control
	constexpr float ROW_FOCUS_BAR = 3.0f;          // the focused row's accent bar on its left edge
	constexpr float TOGGLE_WIDTH = 44.0f;
	constexpr float TOGGLE_HEIGHT = 24.0f;
	constexpr float TOGGLE_PAD = 3.0f;             // the knob's inset: 18 points across
	constexpr float SEG_PAD = 3.0f;                // the segmented control's track around its segments
	constexpr float SEG_GAP = 2.0f;
	constexpr float SEG_HEIGHT = 27.0f;
	constexpr float SEG_PAD_X = 12.0f;
	constexpr float SEG_ROUNDING = 6.0f;
	constexpr float TRACK_ROUNDING = 8.0f;
	constexpr float PICKER_HEIGHT = 31.0f;
	constexpr float PICKER_PAD_X = 12.0f;
	constexpr float PICKER_CHEVRON_GAP = 10.0f;
	constexpr float PICKER_CHEVRON_SIZE = 11.0f;
	constexpr float PICKER_MIN_WIDTH = 140.0f;
	constexpr float SLIDER_WIDTH = 220.0f;
	constexpr float BUTTON_HEIGHT = 36.0f;
	constexpr float BUTTON_PAD_X = 14.0f;
	// Every hit area of the page is a button the pad reaches: ImGui 1.92 leaves an InvisibleButton out of the
	// pad's and the keyboard's navigation unless it asks (measured: tests/app/settings_page.cpp found no item to move to).
	constexpr ImGuiButtonFlags NAV_BUTTON = ImGuiButtonFlags_EnableNav;
	// Sebas, 29-11-2026 (#90's notes): controls never touch, at least 8 points apart.
	constexpr float CONTROL_SPACING = 8.0f;

	// Everything a section draws with: the application, the scale (the font size over the design's 14 points) and
	// the groups' width.
	struct Page
	{
		App& app;
		float k;
		float width;
	};

	// How far a stick or trigger must move to be taken as a binding: half its throw.
	constexpr int CAPTURE_AXIS_THRESHOLD = 16384;

	bool captureBinding(App& app, const SDL_Event& event)
	{
		SDL_Gamepad* capturing = app.padCapture >= 0 ? app.pads[app.controllersPort] : nullptr;
		if(!capturing || (event.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.type != SDL_EVENT_GAMEPAD_AXIS_MOTION)
			|| event.gdevice.which != SDL_GetGamepadID(capturing))
			return false;
		PadBinding bound;
		if(event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.button != SDL_GAMEPAD_BUTTON_GUIDE)
			bound.button = event.gbutton.button;
		else if(event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (event.gaxis.value > CAPTURE_AXIS_THRESHOLD || event.gaxis.value < -CAPTURE_AXIS_THRESHOLD))
		{
			bound.axis = event.gaxis.axis;
			bound.sign = event.gaxis.value > 0 ? 1 : -1;
		}
		// The wheel takes only an axis: a button other than Back leaves it waiting (#260).
		if(app.padCapture == PB_WHEEL && bound.button >= 0 && bound.button != SDL_GAMEPAD_BUTTON_BACK) bound.button = -1;
		if(bound.button == SDL_GAMEPAD_BUTTON_BACK) app.padCapture = -1;
		else if(bound.button >= 0 || bound.axis >= 0)
		{
			savePadBinding(app.settings, padGuid(capturing), app.padCapture, bound);
			app.padMaps[app.controllersPort] = loadPadMap(app.settings, padGuid(capturing));
			app.requests.saveSettings = true;
			app.padCapture = -1;
		}
		return true;   // the press was the binding's, not the interface's
	}

	void openSettingsPage(App& app, int section)
	{
		app.browse = App::BROWSE_NONE;
		// A running game pauses under the guide while the page is open, and the page closes back onto the guide.
		if(app.core && app.core->started() && !app.guideOpen) toggleGuide(app);
		app.settingsPageOpen = true;
		app.settingsRowsFocus = app.settingsInRows = false;
		if(section >= 0 && section < SECTION_COUNT) app.settingsSection = section;
		app.settingsPageFocus = true;
	}

	void closeSettingsPage(App& app)
	{
		app.settingsPageOpen = false;
		app.padCapture = -1;
		app.browse = App::BROWSE_NONE;
	}

	// ImGui's text at `size` design points in `font`, in `colour`.
	static void textAt(ImFont* font, float size, ImU32 colour, const char* text, float k)
	{
		ImGui::PushFont(font, size * k);
		ImGui::PushStyleColor(ImGuiCol_Text, colour);
		ImGui::TextUnformatted(text);
		ImGui::PopStyleColor();
		ImGui::PopFont();
	}

	// A group: rows inside one rounded border, a line between each two. The rows draw on the second channel; the one with
	// the pad's focus or the pointer is painted under them at groupEnd, which knows the first and the last: theirs has
	// the border's corners.
	struct Group
	{
		ImVec2 top;
		ImVec2 hotMin, hotMax;
		bool hot = false;
		bool empty = true;
	};
	static Group group;

	static void groupBegin(const Page& p)
	{
		group = Group{};
		group.top = ImGui::GetCursorScreenPos();
		ImGui::GetWindowDrawList()->ChannelsSplit(2);
		ImGui::GetWindowDrawList()->ChannelsSetCurrent(1);
		(void)p;
	}

	static void groupEnd(const Page& p)
	{
		const ImVec2 bottom = ImGui::GetCursorScreenPos();
		ImDrawList* draw = ImGui::GetWindowDrawList();
		draw->ChannelsSetCurrent(0);
		const float rounding = GROUP_ROUNDING * p.k;
		const bool first = group.hotMin.y <= group.top.y, last = group.hotMax.y >= bottom.y;
		const ImDrawFlags corners = first && last ? ImDrawFlags_RoundCornersAll : first ? ImDrawFlags_RoundCornersTop
			: last ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersNone;
		if(group.hot) draw->AddRectFilled(group.hotMin, group.hotMax, theme::ZEBRA, rounding, corners);
		draw->ChannelsMerge();
		draw->AddRect(group.top, ImVec2(group.top.x + p.width, bottom.y), theme::LINE, rounding);
		// The bar over the border, which hid a third of it.
		if(group.hot)
		{
			ImGui::PushClipRect(group.hotMin, ImVec2(group.hotMin.x + ROW_FOCUS_BAR * p.k, group.hotMax.y), true);
			draw->AddRectFilled(group.hotMin, group.hotMax, theme::ACCENT, rounding, corners);
			ImGui::PopClipRect();
		}
		ImGui::Dummy(ImVec2(0.0f, CONTENT_GAP * p.k - ImGui::GetStyle().ItemSpacing.y));
	}

	// One row of a group: its label and help on the left, a control `controlW` by `controlH` points on the right.
	// rowBegin draws the left side and leaves the cursor where the control goes; rowEnd moves under the row and tells
	// the group when the pad's focus or the mouse is on it, for the zebra and the accent bar, as the design's focused
	// "Integer scaling" row.
	struct Row
	{
		ImVec2 min, max;
		bool hot = false;
	};

	static Row rowBegin(Page& p, const char* key, const char* label, const char* help, float controlW, float controlH,
		bool monoHelp = false, const char* note = nullptr)
	{
		Row r;
		const float k = p.k;
		r.min = ImGui::GetCursorScreenPos();
		if(!group.empty) ImGui::GetWindowDrawList()->AddLine(r.min, ImVec2(r.min.x + p.width, r.min.y), theme::LINE);
		group.empty = false;
		ImFont* helpFont = monoHelp ? p.app.fonts.mono : p.app.fonts.ui;
		// The help wraps in what the control leaves; a long path takes several lines and the row grows.
		const float labelW = p.width - 2.0f * ROW_PAD_X * k - (controlW > 0.0f ? ROW_CONTROL_GAP * k + controlW * k : 0.0f);
		float helpH = 0.0f;
		if(help && help[0])
		{
			ImGui::PushFont(helpFont, theme::FONT_SIZE_SMALL * k);
			helpH = ROW_LABEL_GAP * k + ImGui::CalcTextSize(help, nullptr, false, labelW).y;
			ImGui::PopFont();
		}
		if(note && note[0])
		{
			ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE_SMALL * k);
			helpH += ROW_LABEL_GAP * k + ImGui::CalcTextSize(note, nullptr, false, labelW).y;
			ImGui::PopFont();
		}
		const float labelH = theme::FONT_SIZE * k + helpH;
		const float inner = std::max(labelH, controlH * k);
		r.max = ImVec2(r.min.x + p.width, r.min.y + inner + 2.0f * ROW_PAD_Y * k);

		// The left side, centred on the row's height.
		ImGui::SetCursorScreenPos(ImVec2(r.min.x + ROW_PAD_X * k, r.min.y + ROW_PAD_Y * k + (inner - labelH) * 0.5f));
		ImGui::BeginGroup();
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(CONTROL_SPACING * k, ROW_LABEL_GAP * k));
		textAt(p.app.fonts.ui, theme::FONT_SIZE, theme::TEXT, label, k);
		// A key the running game overrides says so beside its label.
		if(key && p.app.settings.gameOverrides(key))
		{
			ImGui::SameLine();
			textAt(p.app.fonts.uiBold, theme::FONT_SIZE_SMALL, theme::ACCENT, "This game", k);
		}
		const auto line = [&](ImFont* font, const char* text)
		{
			if(!text || !text[0]) return;
			ImGui::PushFont(font, theme::FONT_SIZE_SMALL * k);
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + labelW);
			ImGui::TextUnformatted(text);
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			ImGui::PopFont();
		};
		line(helpFont, help);
		line(p.app.fonts.ui, note);
		ImGui::PopStyleVar();
		ImGui::EndGroup();

		ImGui::SetCursorScreenPos(ImVec2(r.max.x - ROW_PAD_X * k - controlW * k, r.min.y + ROW_PAD_Y * k + (inner - controlH * k) * 0.5f));
		return r;
	}

	static void rowEnd(Page& p, Row& r)
	{
		if(r.hot || (!p.app.hintPad && ImGui::IsMouseHoveringRect(r.min, r.max)))
		{
			group.hot = true;
			group.hotMin = r.min;
			group.hotMax = r.max;
		}
		ImGui::SetCursorScreenPos(ImVec2(r.min.x, r.max.y));
		ImGui::Dummy(ImVec2(p.width, 0.0f));
		ImGui::SetCursorScreenPos(ImVec2(r.min.x, r.max.y));
	}

	// The last item drawn has the pad's focus (or is held): its row lights up.
	static void rowNoteItem(Row& r)
	{
		if(ImGui::IsItemFocused() || ImGui::IsItemActive()) r.hot = true;
	}

	// "Use global" for a key the game overrides, while the page writes the game's values: the game's own value
	// goes and the global one shows through. It takes CONTROL_SPACING plus its width left of the control.
	static float useGlobalWidth(const Page& p, const char* key)
	{
		if(!p.app.settingsForGame || !key || !p.app.settings.gameOverrides(key)) return 0.0f;
		ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE_SMALL * p.k);
		const float w = ImGui::CalcTextSize("Use global").x + 2.0f * SEG_PAD_X * p.k + CONTROL_SPACING * p.k;
		ImGui::PopFont();
		return w / p.k;
	}

	static void useGlobalButton(Page& p, Row& r, const char* key, float controlH)
	{
		if(useGlobalWidth(p, key) <= 0.0f) return;
		const float k = p.k;
		ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE_SMALL * k);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(SEG_PAD_X * k, (controlH * k - ImGui::GetFontSize()) * 0.5f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, TRACK_ROUNDING * k);
		if(ImGui::Button("Use global"))
		{
			p.app.settings.clearForGame(key);
			applySettings(p.app);
			p.app.requests.saveSettings = true;
		}
		rowNoteItem(r);
		ImGui::PopStyleVar(2);
		ImGui::PopFont();
		ImGui::SameLine(0.0f, CONTROL_SPACING * k);
	}

	// Writes a row's new value to the game's section (the page's scope is the game) or the global one.
	static void changed(App& app, const char* key, const std::string& value)
	{
		app.settings.set(key, value, app.settingsForGame);
		applySettings(app);
		app.requests.saveSettings = true;
	}

	// A segmented control: `count` segments in a track, `selected` in the accent. Returns the segment pressed, or
	// -1. Its width for layout: segmentedWidth. `quiet`: the selected one raised, as the pen's scope switch.
	static float segmentedWidth(const Page& p, const char* const* names, int count)
	{
		ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE_SMALL * p.k);
		float w = 2.0f * SEG_PAD * p.k + (count - 1) * SEG_GAP * p.k;
		for(int i = 0; i < count; i++) w += ImGui::CalcTextSize(names[i]).x + 2.0f * SEG_PAD_X * p.k;
		ImGui::PopFont();
		return w / p.k;
	}

	static int segmented(Page& p, const char* id, const char* const* names, int count, int selected, Row* row = nullptr, bool quiet = false)
	{
		const float k = p.k;
		int pressed = -1;
		ImGui::PushID(id);
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const float trackW = segmentedWidth(p, names, count) * k;
		const float trackH = SEG_HEIGHT * k + 2.0f * SEG_PAD * k;
		ImDrawList* draw = ImGui::GetWindowDrawList();
		draw->AddRectFilled(at, ImVec2(at.x + trackW, at.y + trackH), theme::BG, TRACK_ROUNDING * k);
		draw->AddRect(at, ImVec2(at.x + trackW, at.y + trackH), theme::LINE, TRACK_ROUNDING * k);
		ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE_SMALL * k);
		float x = at.x + SEG_PAD * k;
		for(int i = 0; i < count; i++)
		{
			const float w = ImGui::CalcTextSize(names[i]).x + 2.0f * SEG_PAD_X * k;
			const ImVec2 lo(x, at.y + SEG_PAD * k), hi(x + w, at.y + SEG_PAD * k + SEG_HEIGHT * k);
			ImGui::SetCursorScreenPos(lo);
			ImGui::PushID(i);
			if(ImGui::InvisibleButton("##seg", ImVec2(w, SEG_HEIGHT * k), NAV_BUTTON) && i != selected) pressed = i;
			if(row) rowNoteItem(*row);
			const bool hover = ImGui::IsItemHovered() || ImGui::IsItemFocused();
			ImGui::PopID();
			if(i == selected) draw->AddRectFilled(lo, hi, quiet ? theme::RAISED : theme::ACCENT, SEG_ROUNDING * k);
			else if(hover) draw->AddRectFilled(lo, hi, theme::RAISED, SEG_ROUNDING * k);
			const ImVec2 ts = ImGui::CalcTextSize(names[i]);
			draw->AddText(ImVec2(lo.x + (w - ts.x) * 0.5f, lo.y + (SEG_HEIGHT * k - ts.y) * 0.5f),
				i != selected ? theme::MUTED : quiet ? theme::TEXT : theme::ON_ACCENT, names[i]);
			x += w + SEG_GAP * k;
		}
		ImGui::PopFont();
		ImGui::SetCursorScreenPos(at);
		ImGui::Dummy(ImVec2(trackW, trackH));
		ImGui::PopID();
		return pressed;
	}

	// A toggle row: the whole row is the button (the pad's A or a click anywhere on it), the switch on its right.
	static void rowBool(Page& p, const char* key, bool fallback, const char* label, const char* help)
	{
		const float k = p.k;
		ImGui::PushID(key);
		const float extra = useGlobalWidth(p, key);
		Row r = rowBegin(p, key, label, help, TOGGLE_WIDTH + extra, TOGGLE_HEIGHT);
		const bool on = p.app.settings.getBool(key, fallback);

		// The row's hit area, an item over the whole row, before "Use global" so that button keeps its clicks.
		const ImVec2 cursor = ImGui::GetCursorScreenPos();
		ImGui::SetCursorScreenPos(r.min);
		ImGui::SetNextItemAllowOverlap();
		if(theme::navButton("##row", ImVec2(r.max.x - r.min.x, r.max.y - r.min.y)))
			changed(p.app, key, on ? "false" : "true");
		rowNoteItem(r);
		ImGui::SetCursorScreenPos(cursor);
		useGlobalButton(p, r, key, TOGGLE_HEIGHT);
		const ImVec2 at = ImGui::GetCursorScreenPos();

		ImDrawList* draw = ImGui::GetWindowDrawList();
		const ImVec2 hi(at.x + TOGGLE_WIDTH * k, at.y + TOGGLE_HEIGHT * k);
		draw->AddRectFilled(at, hi, on ? theme::ACCENT : theme::LINE, TOGGLE_HEIGHT * k * 0.5f);
		const float knob = (TOGGLE_HEIGHT - 2.0f * TOGGLE_PAD) * k * 0.5f;
		const float cx = on ? hi.x - TOGGLE_PAD * k - knob : at.x + TOGGLE_PAD * k + knob;
		draw->AddCircleFilled(ImVec2(cx, at.y + TOGGLE_HEIGHT * k * 0.5f), knob, theme::ON_ACCENT);
		rowEnd(p, r);
		ImGui::PopID();
	}

	// A choice among `count` values, stored as values[i] and shown as names[i], as a segmented control.
	static void rowChoice(Page& p, const char* key, const char* fallback, const char* const* values, const char* const* names,
		int count, const char* label, const char* help)
	{
		ImGui::PushID(key);
		const std::string current = p.app.settings.get(key, fallback);
		int selected = -1;
		for(int i = 0; i < count; i++) if(current == values[i]) selected = i;
		const float extra = useGlobalWidth(p, key);
		const float controlH = SEG_HEIGHT + 2.0f * SEG_PAD;
		Row r = rowBegin(p, key, label, help, segmentedWidth(p, names, count) + extra, controlH);
		useGlobalButton(p, r, key, controlH);
		const int pressed = segmented(p, "##choice", names, count, selected, &r);
		if(pressed >= 0) changed(p.app, key, values[pressed]);
		rowEnd(p, r);
		ImGui::PopID();
	}

	// A choice among many (a device, a size), as a picker that opens a list: the pad's A opens it, up and down
	// move, A chooses.
	static void rowPicker(Page& p, const char* key, const char* fallback, const std::vector<std::string>& values,
		const std::vector<std::string>& names, const char* label, const char* help)
	{
		const float k = p.k;
		ImGui::PushID(key);
		const std::string current = p.app.settings.get(key, fallback);
		size_t selected = values.size();
		for(size_t i = 0; i < values.size(); i++) if(current == values[i]) selected = i;
		const std::string shown = selected < names.size() ? names[selected] : current;

		ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE * k);
		float widest = ImGui::CalcTextSize(shown.c_str()).x;
		for(const std::string& n : names) widest = std::max(widest, ImGui::CalcTextSize(n.c_str()).x);
		const float pickerW = std::max(PICKER_MIN_WIDTH * k, widest + 2.0f * PICKER_PAD_X * k + PICKER_CHEVRON_GAP * k + ImGui::GetFontSize());
		const float pickerMax = p.width * 0.5f;
		const float w = std::min(pickerW, pickerMax);
		ImGui::PopFont();

		const float extra = useGlobalWidth(p, key);
		Row r = rowBegin(p, key, label, help, w / k + extra, PICKER_HEIGHT);
		useGlobalButton(p, r, key, PICKER_HEIGHT);
		ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE * k);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(PICKER_PAD_X * k, (PICKER_HEIGHT * k - ImGui::GetFontSize()) * 0.5f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, TRACK_ROUNDING * k);
		ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::RAISED);
		ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, theme::RAISED);
		ImGui::PushStyleColor(ImGuiCol_Button, theme::RAISED);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::RAISED);
		ImGui::SetNextItemWidth(w);
		// The row's list, not the popup's that BeginCombo leaves current while it is open.
		ImDrawList* const rowList = ImGui::GetWindowDrawList();
		const ImVec2 pickAt = ImGui::GetCursorScreenPos();
		const bool open = ImGui::BeginCombo("##pick", shown.c_str(), ImGuiComboFlags_NoArrowButton);
		theme::drawIcon(rowList, p.app.fonts.ui, PICKER_CHEVRON_SIZE * k,
			ImVec2(pickAt.x + w - (PICKER_PAD_X + PICKER_CHEVRON_SIZE * 0.5f) * k, pickAt.y + PICKER_HEIGHT * k * 0.5f), theme::DIM, ICON_CHEVRON_DOWN);
		if(open)
		{
			for(size_t i = 0; i < values.size(); i++)
			{
				ImGui::PushID(static_cast<int>(i));
				const bool isSelected = i == selected;
				if(ImGui::Selectable(names[i].c_str(), isSelected) && !isSelected) changed(p.app, key, values[i]);
				if(isSelected) ImGui::SetItemDefaultFocus();
				ImGui::PopID();
			}
			ImGui::EndCombo();
		}
		rowNoteItem(r);
		ImGui::PopStyleColor(4);
		ImGui::PopStyleVar(2);
		ImGui::PopFont();
		rowEnd(p, r);
		ImGui::PopID();
	}

	// A whole number from `low` to `high` by `step`, as a slider the pad's left and right move; `format` shows it
	// ("%d%%").
	static void rowSlider(Page& p, const char* key, int fallback, int low, int high, int step, const char* format,
		const char* label, const char* help)
	{
		const float k = p.k;
		ImGui::PushID(key);
		const float extra = useGlobalWidth(p, key);
		Row r = rowBegin(p, key, label, help, SLIDER_WIDTH + extra, PICKER_HEIGHT);
		useGlobalButton(p, r, key, PICKER_HEIGHT);
		int v = std::clamp(p.app.settings.getInt(key, fallback), low, high);
		const int before = v;
		ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE * k);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(PICKER_PAD_X * k, (PICKER_HEIGHT * k - ImGui::GetFontSize()) * 0.5f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, TRACK_ROUNDING * k);
		ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, SEG_ROUNDING * k);
		ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::RAISED);
		ImGui::PushStyleColor(ImGuiCol_SliderGrab, theme::ACCENT);
		ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, theme::ACCENT);
		ImGui::SetNextItemWidth(SLIDER_WIDTH * k);
		ImGui::SliderInt("##v", &v, low, high, format);
		rowNoteItem(r);
		// The slider moves by one and the setting by `step`: a move short of a step is a whole one, or the pad's left and
		// right, which move by one, would round back. Written as it moves: `v` is read from the settings every frame,
		// so a value kept for the release was gone by then, and neither the pad nor a drag changed a slider (measured:
		// tests/app/settings_page.cpp).
		if(v != before)
		{
			int steps = static_cast<int>(std::lround(static_cast<double>(v - before) / step));
			if(steps == 0) steps = v > before ? 1 : -1;
			changed(p.app, key, std::to_string(std::clamp(before + steps * step, low, high)));
		}
		ImGui::PopStyleColor(3);
		ImGui::PopStyleVar(3);
		ImGui::PopFont();
		rowEnd(p, r);
		ImGui::PopID();
	}

	// A button of the page: raised with a border, or the accent for the one primary action of a section.
	static float buttonWidth(const Page& p, const char* label)
	{
		ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE * p.k);
		const float w = ImGui::CalcTextSize(label, nullptr, true).x + 2.0f * BUTTON_PAD_X * p.k;
		ImGui::PopFont();
		return w / p.k;
	}

	static bool pageButton(Page& p, const char* label, bool primary)
	{
		const float k = p.k;
		ImGui::PushFont(p.app.fonts.ui, theme::FONT_SIZE * k);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(BUTTON_PAD_X * k, (BUTTON_HEIGHT * k - ImGui::GetFontSize()) * 0.5f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, TRACK_ROUNDING * k);
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, primary ? 0.0f : 1.0f);
		ImGui::PushStyleColor(ImGuiCol_Button, primary ? theme::ACCENT : theme::RAISED);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, primary ? theme::ACCENT : theme::SURFACE);
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, primary ? theme::ACCENT : theme::ZEBRA);
		ImGui::PushStyleColor(ImGuiCol_Border, theme::LINE);
		ImGui::PushStyleColor(ImGuiCol_Text, primary ? theme::ON_ACCENT : theme::TEXT);
		const bool pressed = ImGui::Button(label);
		ImGui::PopStyleColor(5);
		ImGui::PopStyleVar(3);
		ImGui::PopFont();
		return pressed;
	}

	// A row that shows a value (a path, a file's name, a state) and may have one button: returns whether it was
	// pressed. The value is dimmed and wrapped under the label: a path in the mono font, words in the interface's, as
	// those of a second line are.
	static bool rowInfo(Page& p, const char* label, const std::string& value, const char* button)
	{
		ImGui::PushID(label);
		const size_t cut = value.find('\n');
		const std::string first = value.substr(0, cut), note = cut == std::string::npos ? std::string() : value.substr(cut + 1);
		Row r = rowBegin(p, nullptr, label, first.c_str(), button ? buttonWidth(p, button) : 0.0f,
			button ? BUTTON_HEIGHT : 0.0f, first.find_first_of("/\\") != std::string::npos, note.c_str());
		bool pressed = false;
		if(button)
		{
			pressed = pageButton(p, button, false);
			rowNoteItem(r);
		}
		rowEnd(p, r);
		ImGui::PopID();
		return pressed;
	}

	// A muted paragraph between groups: what a section can't do yet, or how it works.
	static void note(Page& p, const char* text)
	{
		ImGui::PushFont(p.app.fonts.ui, SUBTITLE_SIZE * p.k);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + p.width);
		ImGui::TextUnformatted(text);
		ImGui::PopTextWrapPos();
		ImGui::PopStyleColor();
		ImGui::PopFont();
		ImGui::Dummy(ImVec2(0.0f, CONTENT_GAP * p.k - ImGui::GetStyle().ItemSpacing.y));
	}

	// Opens `folder` in the system's file browser.
	static void openFolder(const std::string& folder)
	{
		std::string url = "file:///" + folder;
		for(char& c : url) if(c == '\\') c = '/';
		SDL_OpenURL(url.c_str());
	}

	// Each section draws its head and its groups (defined below, one function each).
	static void sectionVideo(Page& p);
	static void sectionAudio(Page& p);
	static void sectionControllers(Page& p);
	static void sectionStates(Page& p);
	static void sectionBackup(Page& p);
	static void sectionBios(Page& p);
	static void sectionExpansion(Page& p);
	static void sectionSaroo(Page& p);
	static void sectionLibrary(Page& p);
	static void sectionLog(Page& p);


	static void sectionBrowse(Page& p);
	static void openBrowse(App& app, int what, const std::string& folder);

	static void drawSection(Page& p)
	{
		if(p.app.browse != App::BROWSE_NONE) { sectionBrowse(p); return; }
		switch(p.app.settingsSection)
		{
			case SECTION_VIDEO: sectionVideo(p); break;
			case SECTION_AUDIO: sectionAudio(p); break;
			case SECTION_CONTROLLERS: sectionControllers(p); break;
			case SECTION_STATES: sectionStates(p); break;
			case SECTION_BACKUP: sectionBackup(p); break;
			case SECTION_BIOS: sectionBios(p); break;
			case SECTION_EXPANSION: sectionExpansion(p); break;
			case SECTION_SAROO: sectionSaroo(p); break;
			case SECTION_LIBRARY: sectionLibrary(p); break;
			default: sectionLog(p); break;
		}
	}

	// The side bar's sections: their icons and names, in SettingsSection's order.
	static const char* const SECTION_ICONS[SECTION_COUNT] = {
		ICON_DISPLAY, ICON_VOLUME_HIGH, ICON_GAMEPAD, ICON_FLOPPY_DISK, ICON_HARD_DRIVE, ICON_MICROCHIP, ICON_PLUG,
		ICON_SD_CARD, ICON_FOLDER_OPEN, ICON_FILE_LINES };
	static const char* const SECTION_NAMES[SECTION_COUNT] = {
		"Video", "Audio", "Controllers", "Save states", "Backup RAM", "BIOS and region", "Expansion", "SAROO",
		"Library", "Log" };

	static void drawNav(Page& p)
	{
		App& app = p.app;
		const float k = p.k;
		ImDrawList* draw = ImGui::GetWindowDrawList();

		// "Settings" and the scope: Global, or the running game's own values.
		ImGui::SetCursorPos(ImVec2(NAV_PAD_X * k + NAV_HEAD_PAD_X * k, NAV_PAD_Y * k));
		ImGui::BeginGroup();
		textAt(app.fonts.uiBold, theme::FONT_SIZE_TITLE, theme::TEXT, "Settings", k);
		const bool running = app.core && app.core->started();
		if(!running) app.settingsForGame = false;
		std::string game = running ? app.core->discTitle() : std::string();
		if(game.empty() && running) game = app.core->discProduct();
		const char* scope[2] = { "Global", running ? game.c_str() : "No game" };
		ImGui::BeginDisabled(!running);
		const int pick = segmented(p, "##scope", scope, 2, app.settingsForGame ? 1 : 0, nullptr, true);
		ImGui::EndDisabled();
		if(pick >= 0) app.settingsForGame = pick == 1;
		ImGui::EndGroup();
		ImGui::Dummy(ImVec2(0.0f, (NAV_HEAD_BOTTOM + NAV_ITEM_GAP) * k - 2.0f * ImGui::GetStyle().ItemSpacing.y));

		// The sections: the selected one raised with the accent bar; the pad's focus on one shows it. While the focus is
		// on its way to the selected one's name, the name that had it before doesn't select its own section: without
		// this, the page opened on a section went back to the one it was last left on (measured).
		const bool asked = app.settingsPageFocus;
		const float itemW = (NAV_WIDTH - 2.0f * NAV_PAD_X) * k;
		for(int i = 0; i < SECTION_COUNT; i++)
		{
			ImGui::PushID(i);
			ImGui::SetCursorPosX(NAV_PAD_X * k);
			const ImVec2 lo = ImGui::GetCursorScreenPos();
			const ImVec2 hi(lo.x + itemW, lo.y + NAV_ITEM_HEIGHT * k);
			const bool selected = app.settingsSection == i;
			const bool pressed = ImGui::InvisibleButton("##section", ImVec2(itemW, NAV_ITEM_HEIGHT * k), NAV_BUTTON);
			const bool here = ImGui::IsItemFocused() && !asked;
			// Focused at once: what SetKeyboardFocusHere asks for moves at the frame's end, and a row that still has the
			// focus drops it when it is drawn after this (ImGui's NavProcessItem takes its window back, which cancels
			// the request), so Left from a row with nothing at its left never got here. And asked for until a frame
			// starts with it: as the page appears ImGui gives its window a first focus of its own, the side bar's first
			// name, on the next frame (both measured).
			if(selected && asked)
			{
				if(ImGui::IsItemFocused()) app.settingsPageFocus = false;
				else ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
				// As the gallery's: ImGui drops the pad's A while the nav cursor is hidden, which a click leaves it, so
				// once the mouse had been used A on a section's name did nothing (app_settings_page, after the X's clicks).
				if(app.pads[0] || app.pads[1] || ImGui::GetCurrentContext()->NavInputSource == ImGuiInputSource_Gamepad)
					ImGui::SetNavCursorVisible(true);
			}
			// From a row, ImGui's own move lands on the name level with it, which may be another section's: it goes back
			// to the name of the section the row is of.
			if(here && app.settingsInRows && !selected) app.settingsPageFocus = true;
			else if((here || pressed) && !selected)
			{
				app.settingsSection = i;
				app.padCapture = -1;
				app.browse = App::BROWSE_NONE;
			}
			// Right or A goes into the section's rows. ImGui's own move only crosses to a row level with the name, so the
			// pad entered two of the nine sections with rows (measured: tests/app/settings_page.cpp). SAROO has none.
			const bool right = ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight)
				|| ImGui::IsKeyPressed(ImGuiKey_RightArrow);
			const bool activated = pressed && !ImGui::IsMouseReleased(ImGuiMouseButton_Left);
			if(here && i == app.settingsSection && i != SECTION_SAROO && (right || activated)) app.settingsRowsFocus = true;
			const bool hover = ImGui::IsItemHovered();
			if(selected || hover) draw->AddRectFilled(lo, hi, theme::RAISED, theme::ROUNDING_ROW * k);
			if(selected)
			{
				const float barY = lo.y + (NAV_ITEM_HEIGHT - NAV_BAR_HEIGHT) * 0.5f * k;
				draw->AddRectFilled(ImVec2(lo.x, barY), ImVec2(lo.x + NAV_BAR_WIDTH * k, barY + NAV_BAR_HEIGHT * k),
					theme::ACCENT, NAV_BAR_WIDTH * k);
			}
			ImGui::PushFont(selected ? app.fonts.uiBold : app.fonts.ui, theme::FONT_SIZE * k);
			const float textY = lo.y + (NAV_ITEM_HEIGHT * k - ImGui::GetFontSize()) * 0.5f;
			theme::drawIcon(draw, app.fonts.ui, NAV_ICON_SLOT * k, ImVec2(lo.x + (NAV_ITEM_PAD_X + NAV_ICON_SLOT * 0.5f) * k, lo.y + NAV_ITEM_HEIGHT * 0.5f * k),
				selected ? theme::ACCENT : theme::DIM, SECTION_ICONS[i]);
			draw->AddText(ImVec2(lo.x + (NAV_ITEM_PAD_X + NAV_ICON_SLOT + NAV_ICON_GAP) * k, textY),
				selected ? theme::TEXT : theme::MUTED, SECTION_NAMES[i]);
			ImGui::PopFont();
			ImGui::PopID();
			// The design's gap and no more: a Dummy added the theme's item spacing twice, and ten names ran past a
			// 720-point window, the closing hint below them (#137, seen in a capture of the page).
			ImGui::SetCursorScreenPos(ImVec2(lo.x, hi.y + NAV_ITEM_GAP * k));
		}

		// How to leave, at the bottom of the side bar.
		const float hintY = ImGui::GetWindowHeight() - NAV_PAD_Y * k - HINT_MARK * k;
		ImGui::SetCursorPos(ImVec2(NAV_PAD_X * k + NAV_HEAD_PAD_X * k, std::max(ImGui::GetCursorPosY(), hintY)));
		const HintMark mark = app.hintPad ? padMark(app.hintPad, PadButton::EAST) : keyMark("Esc");
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const float cy = at.y + HINT_MARK * k * 0.5f;
		app.hintsShown.clear();
		const float x = at.x + drawMark(app, draw, ImVec2(at.x, cy), mark, k) + HINT_MARK_GAP * k;
		const ImVec2 ts = app.fonts.ui->CalcTextSizeA(HINT_TEXT * k, FLT_MAX, 0.0f, "Close");
		draw->AddText(app.fonts.ui, HINT_TEXT * k, ImVec2(x, cy - ts.y * 0.5f), theme::TEXT, "Close");
		ImGui::Dummy(ImVec2(x + ts.x - at.x, HINT_MARK * k));
	}

	// The sections' lines under their titles, in SettingsSection's order.
	static const char* const SECTION_LINES[SECTION_COUNT] = {
		"How the picture is shown and, with the last row, what draws it. What the game does and the frame hashes stay the same.",
		"The machine's sound is never touched: the volume is the speakers', after the SCSP, so the sound hash stays the machine's.",
		"Mapped per device from SDL3's gamepad database, saved by its name.",
		"The whole machine, every chip, written between two frames. F2 saves the quick slot and F4 loads it; the pause guide's States tab has every slot.",
		"The console's internal memory and a backup cartridge's, kept as files: written a second after the game writes them, and when the run ends.",
		"The BIOS file the console starts with, and the area code the SMPC reports.",
		"The cartridge slot. By disc puts in the cartridge the disc's product number asks for; the others put that one in for every disc, or for this game. At the next start of a disc.",
		"The SAROO board in the cartridge slot, running the firmware chosen.",
		"The folders of your discs, their covers, and where chevoz keeps its own files.",
		"What chevoz prints, kept in a file: the last run's and the one before it." };

	// The section's title and its line, and the X at their right (#369: Sebas, 27-12-2026, didn't find how to leave). They
	// stay while the rows scroll under them. True when the X was pressed.
	static bool pageHead(Page& p, float left)
	{
		App& app = p.app;
		const float k = p.k, close = theme::ICON_BUTTON * k;
		const float right = ImGui::GetWindowWidth() - CONTENT_PAD_X * k;
		std::string title = SECTION_NAMES[app.settingsSection], line = SECTION_LINES[app.settingsSection];
		if(app.browse != App::BROWSE_NONE)
		{
			title = app.browse == App::BROWSE_BIOS ? "Choose the BIOS" : "Add a folder";
			line = app.hintPad ? padMark(app.hintPad, PadButton::SOUTH).name + " chooses, " + padMark(app.hintPad, PadButton::EAST).name + " goes back."
				: std::string("Enter or a click chooses, Esc closes the settings.");
		}
		ImGui::SetCursorPos(ImVec2(right - close, CONTENT_PAD_TOP * k + (theme::FONT_SIZE_TITLE * k - close) * 0.5f));
		const bool pressed = theme::iconButton("##close", ICON_XMARK, app.fonts.ui, ImVec2(close, close), theme::ICON_BUTTON_ICON * k,
			theme::ROUNDING * k, theme::RAISED, theme::TEXT, k);
		theme::tooltip(app.fonts.ui, app.hintPad ? "Close" : "Close (Esc)", k);
		ImGui::SetCursorPos(ImVec2(left, CONTENT_PAD_TOP * k));
		textAt(app.fonts.uiBold, theme::FONT_SIZE_TITLE, theme::TEXT, title.c_str(), k);
		ImGui::SetCursorPos(ImVec2(left, (CONTENT_PAD_TOP + theme::FONT_SIZE_TITLE * (1.0f + LINE_SPARE) + HEAD_GAP) * k));
		ImGui::PushFont(app.fonts.ui, SUBTITLE_SIZE * k);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
		ImGui::PushTextWrapPos(std::min(left + p.width, right - close - ROW_CONTROL_GAP * k));
		ImGui::TextUnformatted(line.c_str());
		ImGui::PopTextWrapPos();
		ImGui::PopStyleColor();
		ImGui::PopFont();
		ImGui::Dummy(ImVec2(0.0f, SUBTITLE_SIZE * LINE_SPARE * k - ImGui::GetStyle().ItemSpacing.y));
		return pressed;
	}

	void drawSettingsPage(App& app)
	{
		if(!app.settingsPageOpen) return;
		const float k = ImGui::GetFontSize() / theme::FONT_SIZE;
		const ImGuiViewport* view = ImGui::GetMainViewport();

		// B leaves the page, unless a binding waits for its press (main.cpp takes the pad then) or a picker's list
		// was open: ImGui closes the list on that B before the page sees it, so the last frame's state decides.
		static bool listWasOpen = false;
		if(app.padCapture < 0 && !listWasOpen && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
		{
			// From the folder list, B goes back to the section that opened it.
			if(app.browse == App::BROWSE_NONE)
			{
				closeSettingsPage(app);
				return;
			}
			app.browse = App::BROWSE_NONE;
			app.settingsRowsFocus = true;
		}

		ImGui::SetNextWindowPos(view->WorkPos);
		ImGui::SetNextWindowSize(view->WorkSize);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(CONTROL_SPACING * k, CONTROL_SPACING * k));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, theme::BG);
		ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::SURFACE);
		const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
			| ImGuiWindowFlags_NoBringToFrontOnFocus;
		if(ImGui::Begin("##settings", nullptr, flags))
		{
			Page p { app, k, 0.0f };
			// Both halves flatten into the page's navigation: the pad's left and right cross between them.
			ImGui::BeginChild("##nav", ImVec2(NAV_WIDTH * k, 0.0f), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_None);
			drawNav(p);
			ImGui::EndChild();
			ImGui::GetWindowDrawList()->AddLine(ImVec2(view->WorkPos.x + NAV_WIDTH * k, view->WorkPos.y), ImVec2(view->WorkPos.x + NAV_WIDTH * k, view->WorkPos.y + view->WorkSize.y), theme::LINE);
			// The rows' width: the scroll bar, when there is one, is in the right padding and moves nothing.
			const float avail = view->WorkSize.x - (NAV_WIDTH + 2.0f * CONTENT_PAD_X) * k;
			p.width = std::min(avail, CONTENT_MAX_WIDTH * k);
			const float left = (NAV_WIDTH + CONTENT_PAD_X) * k + (avail - p.width) * 0.5f;
			const bool closed = pageHead(p, left);
			ImGui::SetCursorPos(ImVec2(NAV_WIDTH * k + 1.0f, ImGui::GetCursorPosY() + CONTENT_GAP * k - ImGui::GetStyle().ItemSpacing.y));
			ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::BG);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(CONTENT_PAD_X * k, 1.0f));
			ImGui::BeginChild("##content", ImVec2(0.0f, 0.0f), ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AlwaysUseWindowPadding,
				ImGuiWindowFlags_None);
			ImGui::SetCursorPosX(left - NAV_WIDTH * k - 1.0f);
			ImGui::BeginGroup();
			if(app.settingsRowsFocus)
			{
				ImGui::SetKeyboardFocusHere();
				app.settingsRowsFocus = false;
			}
			drawSection(p);
			ImGui::EndGroup();
			// Left with nothing left of the row, which ImGui answers by staying where it is, goes back to the section's
			// name: a row above the side bar's names, level with none, had no way out but closing the page. ImGui moves
			// the focus at the end of the frame the key goes down in, so what it did is seen in the next one.
			static ImGuiID leftFrom = 0;
			app.settingsInRows = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
			if(leftFrom && app.settingsInRows && ImGui::GetFocusID() == leftFrom) app.settingsPageFocus = true;
			const bool toLeft = ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft)
				|| ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
			leftFrom = toLeft && app.settingsInRows && !ImGui::IsAnyItemActive() ? ImGui::GetFocusID() : 0;
			ImGui::EndChild();
			ImGui::PopStyleVar();
			ImGui::PopStyleColor();
			if(closed) closeSettingsPage(app);
		}
		listWasOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup);
		ImGui::End();
		ImGui::PopStyleColor(2);
		ImGui::PopStyleVar(5);
	}

	// The Saturn's 320x240 mode: the window's size is a multiple of it, in points.
	constexpr int SATURN_BASE_W = 320;
	constexpr int SATURN_BASE_H = 240;

	static void sectionVideo(Page& p)
	{

		// "As you left it", then 1x to WINDOW_SCALE_MAX; the names say the size in points.
		static std::vector<std::string> scaleValues, scaleNames;
		if(scaleValues.empty())
		{
			scaleValues.push_back("0");
			scaleNames.push_back("As you left it");
			for(int n = 1; n <= WINDOW_SCALE_MAX; n++)
			{
				char name[64];
				std::snprintf(name, sizeof name, "%d\xC3\x97 \xC2\xB7 %d\xC3\x97%d", n, n * SATURN_BASE_W, n * SATURN_BASE_H);
				scaleValues.push_back(std::to_string(n));
				scaleNames.push_back(name);
			}
		}
		static const char* const ASPECT_VALUES[] = { "tv", "square", "stretch" };
		static const char* const ASPECT_NAMES[] = { "4:3", "Square pixels", "Stretch" };
		static const char* const FILTER_VALUES[] = { "nearest", "linear" };
		static const char* const FILTER_NAMES[] = { "Nearest", "Linear" };

		groupBegin(p);
		rowBool(p, KEY_FULLSCREEN, false, "Full screen", "Alt+Enter");
		rowPicker(p, KEY_WINDOW_SCALE, "0", scaleValues, scaleNames, "Window size", "In points, times the console's 320x240");
		rowBool(p, KEY_INTEGER_SCALE, false, "Integer scaling", "Whole multiples of the console's lines only");
		rowChoice(p, KEY_ASPECT, "tv", ASPECT_VALUES, ASPECT_NAMES, 3, "Aspect", "The picture's shape");
		rowChoice(p, KEY_FILTER, "nearest", FILTER_VALUES, FILTER_NAMES, 2, "Filter", "How the picture is scaled");
		rowBool(p, KEY_TITLE_RATE, false, "Frames per second", "In the window's title bar while a game runs");
		groupEnd(p);

		// The two GPU rows only choose what puts the finished picture in the window (present.cpp blits it), and read as
		// if they chose what draws the game: a player of a slow one picked "GPU only" for speed (#382). With the last row
		// on (#383) the same GPU draws the picture too, and they say so.
		const char* const WINDOW_GPU_HELP = p.app.settings.getBool(KEY_GPU_DRAWS, false)
			? "Shows the picture in the window, and draws it while the row below is on. Applies on restart"
			: "Only shows the finished picture in the window; the game's speed doesn't depend on it. Applies on restart";
		// The GPU backends SDL_GPU has on each platform.
#if defined(_WIN32)
		static const char* const GPU_VALUES[] = { "auto", "direct3d12", "vulkan" };
		static const char* const GPU_NAMES[] = { "Auto", "Direct3D 12", "Vulkan" };
#elif defined(__APPLE__)
		static const char* const GPU_VALUES[] = { "auto", "metal" };
		static const char* const GPU_NAMES[] = { "Auto", "Metal" };
#else
		static const char* const GPU_VALUES[] = { "auto", "vulkan" };
		static const char* const GPU_NAMES[] = { "Auto", "Vulkan" };
#endif
		groupBegin(p);
		rowBool(p, KEY_VSYNC, true, "Vsync", "The picture waits for the screen; the sound sets the speed either way");
		rowChoice(p, KEY_GPU_BACKEND, "auto", GPU_VALUES, GPU_NAMES, static_cast<int>(sizeof GPU_VALUES / sizeof GPU_VALUES[0]),
			"Window's GPU backend", WINDOW_GPU_HELP);
#if defined(_WIN32)
		// Direct3D 12's adapter (#293): Windows' software one (WARP) runs where a GPU's device is lost, as Windows
		// Sandbox's paravirtualized GPU is; Auto falls back to it only when the GPU fails before the first frame.
		static const char* const ADAPTER_VALUES[] = { "auto", "hardware", "warp" };
		static const char* const ADAPTER_NAMES[] = { "Auto", "GPU only", "Software" };
		const std::string adapterHelp = std::string(WINDOW_GPU_HELP) + ". Now: " + (p.app.gpuInUse.empty() ? std::string("?") : p.app.gpuInUse);
		rowChoice(p, KEY_GPU_ADAPTER, "auto", ADAPTER_VALUES, ADAPTER_NAMES, static_cast<int>(sizeof ADAPTER_VALUES / sizeof ADAPTER_VALUES[0]),
			"Window's GPU adapter", adapterHelp.c_str());
#endif
		rowBool(p, KEY_GPU_DRAWS, false, "The GPU draws the picture",
			"The window's GPU puts the screens and the sprites together, the same dots. One that can't leaves it to the processor");
		groupEnd(p);
	}

	constexpr int VOLUME_STEP = 5;
	// core_thread.cpp's CORE_AUDIO_FRAMES_AHEAD: the latency the sound starts with.
	constexpr int LATENCY_DEFAULT = 3;

	static void sectionAudio(Page& p)
	{

		std::vector<std::string> values { "" }, names { "System default" };
		int count = 0;
		SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
		if(ids)
		{
			for(int i = 0; i < count; i++)
			{
				const char* name = SDL_GetAudioDeviceName(ids[i]);
				if(!name || !name[0]) continue;
				values.emplace_back(name);
				names.emplace_back(name);
			}
			SDL_free(ids);
		}

		groupBegin(p);
		rowPicker(p, KEY_AUDIO_DEVICE, "", values, names, "Device", "Where the sound goes");
		rowSlider(p, KEY_VOLUME, VOLUME_MAX, 0, VOLUME_MAX, VOLUME_STEP, "%d%%", "Volume", "Percent of the machine's level");
		rowSlider(p, KEY_LATENCY, LATENCY_DEFAULT, LATENCY_MIN, LATENCY_MAX, 1, "%d frames", "Latency",
			"Frames of sound queued ahead: fewer answer sooner, more never crackle");
		groupEnd(p);
	}

	// local/ui.pen, "Settings · Controllers": the device card, the mapping's columns and rows, the chips.
	constexpr float CTRL_DEVICE_HEIGHT = 68.0f;
	constexpr float CTRL_DEVICE_PAD_X = 18.0f;
	constexpr float CTRL_ICON_BOX = 40.0f;
	constexpr float CTRL_ICON_ROUNDING = 10.0f;
	constexpr float CTRL_ICON_SIZE = 18.0f;
	constexpr float CTRL_ICON_GAP = 14.0f;          // the icon box and the device's name
	constexpr float CTRL_NAME_GAP = 2.0f;           // the name and its line
	constexpr float CTRL_COLUMN_GAP = 20.0f;
	constexpr float CTRL_HEAD_HEIGHT = 33.0f;
	constexpr float CTRL_HEAD_SIZE = 12.0f;
	constexpr float CTRL_ROW_HEIGHT = 44.0f;
	constexpr float CTRL_ROW_PAD_X = 16.0f;
	constexpr float CTRL_CHIP_HEIGHT = 24.0f;
	constexpr float CTRL_CHIP_PAD_X = 10.0f;
	constexpr float CTRL_CHIP_ROUNDING = 6.0f;
	constexpr float CTRL_FOOTER_SIZE = 13.0f;

	// A line of text at `size` points in `font`, drawn at `at`; returns its width.
	static float drawText(const Page& p, ImFont* font, float size, ImVec2 at, ImU32 colour, const char* text)
	{
		ImGui::PushFont(font, size * p.k);
		ImGui::GetWindowDrawList()->AddText(at, colour, text);
		const float w = ImGui::CalcTextSize(text).x;
		ImGui::PopFont();
		return w;
	}

	static void sectionControllers(Page& p)
	{
		App& app = p.app;
		const float k = p.k;
		ImDrawList* draw = ImGui::GetWindowDrawList();
		const int port = app.controllersPort;
		SDL_Gamepad* pad = app.pads[port];

		// The port switch, over the device it is of: the pen has it at the head's right, where the X is.
		static const char* const PORTS[] = { "Port 1", "Port 2" };
		const int picked = segmented(p, "##ports", PORTS, 2, port);
		if(picked >= 0)
		{
			app.controllersPort = picked;
			app.padCapture = -1;
		}

		// The device card.
		const ImVec2 card = ImGui::GetCursorScreenPos();
		const ImVec2 cardEnd(card.x + p.width, card.y + CTRL_DEVICE_HEIGHT * k);
		draw->AddRectFilled(card, cardEnd, theme::SURFACE, GROUP_ROUNDING * k);
		draw->AddRect(card, cardEnd, theme::LINE, GROUP_ROUNDING * k);
		const ImVec2 box(card.x + CTRL_DEVICE_PAD_X * k, card.y + (CTRL_DEVICE_HEIGHT - CTRL_ICON_BOX) * 0.5f * k);
		draw->AddRectFilled(box, ImVec2(box.x + CTRL_ICON_BOX * k, box.y + CTRL_ICON_BOX * k), theme::ACCENT_SOFT, CTRL_ICON_ROUNDING * k);
		theme::drawIcon(draw, app.fonts.ui, CTRL_ICON_SIZE * k, ImVec2(box.x + CTRL_ICON_BOX * 0.5f * k, box.y + CTRL_ICON_BOX * 0.5f * k), theme::ACCENT, ICON_GAMEPAD);

		std::string name, line;
		if(pad)
		{
			const char* padName = SDL_GetGamepadName(pad);
			name = padName ? padName : "Gamepad";
			const PadKind kind = app.padMaps[port].kind;
			int shown = 0;
			for(int i = 0; i < PAD_KINDS; i++) if(PAD_KIND_LIST[i] == kind) shown = i;
			line = "Connected \xC2\xB7 plugged into port " + std::to_string(port + 1) + " as a " + PAD_KIND_LABELS[shown];
			if(kind == PAD_KIND_PAD3D) line += app.padStates[port].analog ? ", analog" : ", digital";
		}
		else
		{
			name = "No gamepad";
			line = port == 0 ? "Port 1 reads the keyboard: arrows, Enter, Z X C, A S D, Q W" : "Port 2 reads only a gamepad";
		}
		const float textX = box.x + (CTRL_ICON_BOX + CTRL_ICON_GAP) * k;
		const float textH = (theme::FONT_SIZE + CTRL_NAME_GAP + theme::FONT_SIZE_SMALL) * k;
		const float textY = card.y + (CTRL_DEVICE_HEIGHT * k - textH) * 0.5f;
		drawText(p, app.fonts.uiBold, theme::FONT_SIZE, ImVec2(textX, textY), theme::TEXT, name.c_str());
		drawText(p, app.fonts.ui, theme::FONT_SIZE_SMALL, ImVec2(textX, textY + (theme::FONT_SIZE + CTRL_NAME_GAP) * k),
			theme::DIM, line.c_str());
		if(pad)
		{
			// The kind the device plugs in as (#260), saved with its mapping. The mouse, the keyboard and the other
			// peripherals the bus models aren't offered: no host device stands for them yet.
			int selected = 0;
			for(int i = 0; i < PAD_KINDS; i++) if(PAD_KIND_LIST[i] == app.padMaps[port].kind) selected = i;
			const float kindW = segmentedWidth(p, PAD_KIND_LABELS, PAD_KINDS) * k;
			const float kindH = (SEG_HEIGHT + 2.0f * SEG_PAD) * k;
			ImGui::SetCursorScreenPos(ImVec2(cardEnd.x - CTRL_DEVICE_PAD_X * k - kindW, card.y + (CTRL_DEVICE_HEIGHT * k - kindH) * 0.5f));
			const int kindPicked = segmented(p, "##kind", PAD_KIND_LABELS, PAD_KINDS, selected);
			if(kindPicked >= 0)
			{
				app.padMaps[port].kind = PAD_KIND_LIST[kindPicked];
				app.padStates[port] = PadPortState{};
				savePadKind(app.settings, padGuid(pad), PAD_KIND_LIST[kindPicked]);
				app.requests.saveSettings = true;
				app.padCapture = -1;
			}
		}
		ImGui::SetCursorScreenPos(ImVec2(card.x, cardEnd.y));
		ImGui::Dummy(ImVec2(p.width, CONTENT_GAP * k - ImGui::GetStyle().ItemSpacing.y));
		if(!pad) return;

		// The mapping, in the design's three columns.
		static const int DIRS[] = { SB_UP, SB_DOWN, SB_LEFT, SB_RIGHT, SB_START };
		static const int FACES[] = { SB_A, SB_B, SB_C, SB_X, SB_Y, SB_Z };
		static const int SHOULDERS[] = { SB_L, SB_R };
		static const int MODE[] = { PB_MODE };
		static const int WHEEL[] = { PB_WHEEL };
		struct Column { const char* title; const int* buttons; int count; };
		// A 3D pad adds its switch's column, an Arcade Racer its wheel's.
		Column COLUMNS[] = {
			{ "DIRECTIONS AND START", DIRS, 5 }, { "FACE BUTTONS", FACES, 6 }, { "SHOULDERS", SHOULDERS, 2 }, { "", nullptr, 0 } };
		int columnCount = 3;
		if(app.padMaps[port].kind == PAD_KIND_PAD3D) COLUMNS[columnCount++] = { "3D CONTROL PAD", MODE, 1 };
		if(app.padMaps[port].kind == PAD_KIND_WHEEL) COLUMNS[columnCount++] = { "ARCADE RACER", WHEEL, 1 };
		const float colW = (p.width - (columnCount - 1) * CTRL_COLUMN_GAP * k) / columnCount;
		const ImVec2 mapTop = ImGui::GetCursorScreenPos();
		float bottom = mapTop.y;
		for(int c = 0; c < columnCount; c++)
		{
			const Column& col = COLUMNS[c];
			const ImVec2 lo(mapTop.x + c * (colW + CTRL_COLUMN_GAP * k), mapTop.y);
			const float h = (CTRL_HEAD_HEIGHT + col.count * CTRL_ROW_HEIGHT) * k;
			draw->AddRectFilled(lo, ImVec2(lo.x + colW, lo.y + h), theme::SURFACE, GROUP_ROUNDING * k);
			draw->AddRectFilled(lo, ImVec2(lo.x + colW, lo.y + CTRL_HEAD_HEIGHT * k), theme::HEADER, GROUP_ROUNDING * k,
				ImDrawFlags_RoundCornersTop);
			drawText(p, app.fonts.uiBold, CTRL_HEAD_SIZE, ImVec2(lo.x + CTRL_ROW_PAD_X * k, lo.y + (CTRL_HEAD_HEIGHT - CTRL_HEAD_SIZE) * 0.5f * k),
				theme::DIM, col.title);
			for(int r = 0; r < col.count; r++)
			{
				const int button = col.buttons[r];
				const ImVec2 rLo(lo.x, lo.y + (CTRL_HEAD_HEIGHT + r * CTRL_ROW_HEIGHT) * k);
				const ImVec2 rHi(lo.x + colW, rLo.y + CTRL_ROW_HEIGHT * k);
				ImGui::SetCursorScreenPos(rLo);
				ImGui::PushID(button);
				if(ImGui::InvisibleButton("##bind", ImVec2(colW, CTRL_ROW_HEIGHT * k), NAV_BUTTON)) app.padCapture = button;
				const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
				ImGui::PopID();
				const bool capturing = app.padCapture == button;
				const ImDrawFlags corners = r == col.count - 1 ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersNone;
				if(capturing || hot)
					draw->AddRectFilled(rLo, rHi, capturing ? theme::ACCENT_SOFT : theme::ZEBRA, GROUP_ROUNDING * k, corners);
				if(r) draw->AddLine(rLo, ImVec2(rHi.x, rLo.y), theme::LINE);
				drawText(p, app.fonts.ui, theme::FONT_SIZE, ImVec2(rLo.x + CTRL_ROW_PAD_X * k, rLo.y + (CTRL_ROW_HEIGHT - theme::FONT_SIZE) * 0.5f * k),
					theme::TEXT, padBindingLabel(button));
				const std::string bound = capturing ? std::string("Press a button\xE2\x80\xA6") : bindingLabel(pad, app.padMaps[port].bind[button]);
				ImGui::PushFont(app.fonts.mono, theme::FONT_SIZE_SMALL * k);
				const ImVec2 bs = ImGui::CalcTextSize(bound.c_str());
				ImGui::PopFont();
				const float cw = bs.x + 2.0f * CTRL_CHIP_PAD_X * k;
				const ImVec2 cLo(rHi.x - CTRL_ROW_PAD_X * k - cw, rLo.y + (CTRL_ROW_HEIGHT - CTRL_CHIP_HEIGHT) * 0.5f * k);
				draw->AddRectFilled(cLo, ImVec2(cLo.x + cw, cLo.y + CTRL_CHIP_HEIGHT * k), capturing ? theme::ACCENT : theme::RAISED,
					CTRL_CHIP_ROUNDING * k);
				if(!capturing) draw->AddRect(cLo, ImVec2(cLo.x + cw, cLo.y + CTRL_CHIP_HEIGHT * k), theme::LINE, CTRL_CHIP_ROUNDING * k);
				drawText(p, app.fonts.mono, theme::FONT_SIZE_SMALL, ImVec2(cLo.x + CTRL_CHIP_PAD_X * k, cLo.y + (CTRL_CHIP_HEIGHT * k - bs.y) * 0.5f),
					capturing ? theme::ON_ACCENT : theme::TEXT, bound.c_str());
			}
			draw->AddRect(lo, ImVec2(lo.x + colW, lo.y + h), theme::LINE, GROUP_ROUNDING * k);
			bottom = std::max(bottom, lo.y + h);
		}
		ImGui::SetCursorScreenPos(ImVec2(mapTop.x, bottom));
		ImGui::Dummy(ImVec2(p.width, CONTENT_GAP * k - ImGui::GetStyle().ItemSpacing.y));

		// The footer: what the pad does now, and the way back to the database's mapping.
		ImGui::PushFont(app.fonts.ui, CTRL_FOOTER_SIZE * k);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::ACCENT);
		ImGui::TextUnformatted(ICON_CIRCLE_DOT);
		ImGui::PopStyleColor();
		ImGui::SameLine();
		const PadKind kind = app.padMaps[port].kind;
		const std::string choose = "Choose a button with " + (app.hintPad ? padMark(app.hintPad, PadButton::SOUTH).name : std::string("a click or Enter")) + ", then press the pad's button for it. ";
		if(app.padCapture == PB_WHEEL)
			ImGui::TextUnformatted("Turn the wheel, or push the stick, to the right. Back cancels.");
		else if(app.padCapture >= 0)
			ImGui::Text("Press the pad's button for %s, or move a stick or a trigger. Back cancels.", padBindingLabel(app.padCapture));
		else if(kind == PAD_KIND_PAD3D)
			ImGui::TextUnformatted((choose + "In analog mode the left stick and the triggers are the 3D pad's; the switch changes the mode.").c_str());
		else if(kind == PAD_KIND_WHEEL)
			ImGui::TextUnformatted((choose + "The wheel is the axis bound to it, its centre 127.").c_str());
		else
			ImGui::TextUnformatted((choose + "The left stick always moves the directions too.").c_str());
		ImGui::PopStyleColor();
		ImGui::PopFont();
		ImGui::Dummy(ImVec2(0.0f, CONTROL_SPACING * k));
		if(pageButton(p, ICON_ARROW_ROTATE_LEFT "  Default mapping", false))
		{
			const std::string guid = padGuid(pad);
			resetPadMap(app.settings, guid);
			app.padMaps[port] = loadPadMap(app.settings, guid);
			app.padCapture = -1;
			app.requests.saveSettings = true;
		}
	}

	static void sectionStates(Page& p)
	{
		const std::string folder = p.app.settings.folder() + "/" + STATES_FOLDER;
		groupBegin(p);
		if(rowInfo(p, "Folder", folder, "Open")) openFolder(folder);
		if(p.app.core && p.app.core->started())
		{
			int used = 0;
			for(const StateSlot& slot : p.app.slots) if(slot.exists) used++;
			rowInfo(p, "This game", std::to_string(used) + " of " + std::to_string(STATE_SLOTS) + " slots used", nullptr);
		}
		groupEnd(p);
		note(p, "A state is read back only by the build that wrote it: a new version of chevoz refuses an older state instead "
			"of loading it wrong.");
	}

	static void sectionBackup(Page& p)
	{
		static const char* const MODE_VALUES[] = { "per-game", "shared" };
		static const char* const MODE_NAMES[] = { "Per game", "Shared" };
		groupBegin(p);
		rowChoice(p, KEY_BACKUP_MODE, "per-game", MODE_VALUES, MODE_NAMES, 2, "Memory",
			"One per game, or one for all as a console has; at the next start");
		groupEnd(p);
		if(p.app.core && p.app.core->started())
		{
			const CoreThread& core = *p.app.core;
			groupBegin(p);
			rowInfo(p, "Internal memory", core.internalBackupFile().empty() ? std::string("None") : core.internalBackupFile(), nullptr);
			rowInfo(p, "Cartridge memory", core.cartBackupFile().empty() ? std::string("No backup cartridge") : core.cartBackupFile(), nullptr);
			rowInfo(p, "Last write", core.backupStatus(), nullptr);
			groupEnd(p);
		}
		const std::string folder = p.app.settings.folder() + "/" + BACKUP_FOLDER;
		groupBegin(p);
		if(rowInfo(p, "Folder", folder, "Open")) openFolder(folder);
		groupEnd(p);
	}

	static void sectionBios(Page& p)
	{
		static const char* const REGION_VALUES[] = { "bios", "disc", "japan", "north-america", "europe" };
		static const char* const REGION_NAMES[] = { "BIOS", "Disc", "Japan", "N. America", "Europe" };
		std::string bios = p.app.biosPath.empty() ? std::string("None chosen") : p.app.biosPath;
		if(!p.app.biosName.empty()) bios += "\n" + p.app.biosName;
		groupBegin(p);
		if(rowInfo(p, "BIOS", bios, "Choose...")) p.app.requests.openBios = true;
		if((p.app.pads[0] || p.app.pads[1]) && rowInfo(p, "Choose with the gamepad", "A list of folders here, in place of the system's window", "Browse"))
		{
			const size_t cut = p.app.biosPath.find_last_of("/\\");
			openBrowse(p.app, App::BROWSE_BIOS, cut == std::string::npos ? std::string() : p.app.biosPath.substr(0, cut));
		}
		rowChoice(p, KEY_REGION, "bios", REGION_VALUES, REGION_NAMES, 5, "Region", "At the next start of a disc");
		if(p.app.core && p.app.core->started()) rowInfo(p, "This run", p.app.core->regionName(), nullptr);
		groupEnd(p);

		// The BIOSes beside the chosen one (Sebas, 30-11-2026: "que lea el directorio y permita elegir libre entre la
		// que convenga"): each dump by what it is, not by its file's name ("Sega Saturn BIOS (Oct 12, 1994)" is
		// 1.003 (J)), with the console's area it gives and what is known of it. The folder is read when the section
		// opens on another BIOS, not every frame.
		static std::string listedFor;
		static std::vector<BiosFile> listed;
		if(listedFor != p.app.biosPath)
		{
			listedFor = p.app.biosPath;
			const size_t cut = p.app.biosPath.find_last_of("/\\");
			listed = cut == std::string::npos ? std::vector<BiosFile>() : listBioses(p.app.biosPath.substr(0, cut));
		}
		if(listed.size() > 1)
		{
			note(p, "In the same folder. A game boots only on a console of its own area, unless Region says otherwise.");
			groupBegin(p);
			for(size_t i = 0; i < listed.size(); i++)
			{
				const BiosFile& f = listed[i];
				const bool current = f.path == p.app.biosPath || f.file == p.app.biosPath.substr(p.app.biosPath.find_last_of("/\\") + 1);
				const bool open = f.check.verdict == BiosVerdict::OPEN_BIOS;
				const std::string label = f.check.name + "  -  " + (open ? "every region" : areaName(f.check.area));
				std::string value = f.file;
				if(!f.check.note.empty()) value += "\n" + f.check.note;
				else if(open) value += "\nThe open boot ROM, with none of Sega's code";
				else if(f.check.verdict != BiosVerdict::KNOWN) value += "\nA Saturn BIOS, not one the emulator was measured with";
				ImGui::PushID(static_cast<int>(i));
				if(rowInfo(p, label.c_str(), value, current ? nullptr : "Use")) p.app.requests.useBios = f.path;
				ImGui::PopID();
			}
			groupEnd(p);
		}
	}

	// The cartridges machine::CART_OPTIONS offers, by the names the page shows, in its order.
	constexpr int CART_COUNT = static_cast<int>(sizeof machine::CART_OPTIONS / sizeof machine::CART_OPTIONS[0]);
	static const char* const CART_NAMES[] = { "Empty", "4 Mbit", "8 Mbit", "16 Mbit", "32 Mbit", "1 MB RAM", "4 MB RAM", "4 MB RAM (SAROO)", "Action Replay", "NetLink" };
	static_assert(sizeof CART_NAMES / sizeof CART_NAMES[0] == CART_COUNT, "a name for each of machine::CART_OPTIONS");

	static void sectionExpansion(Page& p)
	{
		static const char* values[CART_COUNT + 1];
		static const char* names[CART_COUNT + 1];
		if(!values[0])
		{
			values[0] = CART_BY_DISC;
			names[0] = "By disc";
			for(int i = 0; i < CART_COUNT; i++)
			{
				values[i + 1] = machine::CART_OPTIONS[i].name;
				names[i + 1] = CART_NAMES[i];
			}
		}
		groupBegin(p);
		rowChoice(p, KEY_CART, CART_BY_DISC, values, names, CART_COUNT + 1, "Cartridge", "Backup memory cartridges by their chip's size, RAM ones by their bytes");
		groupEnd(p);
	}

	static void sectionSaroo(Page& p)
	{
		//? cheviman/saroo-clone#3, cheviman/saroo-clone#7: no SAROO in the native emulator yet; the section says so instead of offering settings that do nothing.
		note(p, "chevoz doesn't emulate a SAROO yet: the board and its firmware are cheviman/saroo-clone#3, and launching a game from the gallery "
			"through it is cheviman/saroo-clone#7. This section chooses the firmware and the SD card's folder once they come.");
	}

	// The folder's own name, for its row's label ("D:/games/saturn/" is "saturn"; a drive or a root, itself).
	static std::string folderName(const std::string& path)
	{
		const size_t last = path.find_last_not_of("/\\");
		if(last == std::string::npos) return path;
		const size_t cut = path.find_last_of("/\\", last);
		return path.substr(cut == std::string::npos ? 0 : cut + 1, last - (cut == std::string::npos ? 0 : cut + 1) + 1);
	}

	// The folder above, "" for the list of drives (above a drive's root on Windows; elsewhere "/" is the top).
	static std::string folderAbove(const std::string& folder)
	{
		const std::filesystem::path path = std::filesystem::u8path(folder);
		const std::filesystem::path above = path.parent_path();
		if(!above.empty() && above != path) return above.u8string();
#ifdef _WIN32
		return std::string();
#else
		return folder;
#endif
	}

	// The folders inside `folder`, by name; the drives there are for "".
	static std::vector<std::string> foldersIn(const std::string& folder)
	{
		std::vector<std::string> found;
		std::error_code ec;
		if(folder.empty())
		{
			for(char letter = 'A'; letter <= 'Z'; letter++)
			{
				const std::string root = std::string(1, letter) + ":\\";
				if(std::filesystem::is_directory(root, ec)) found.push_back(root);
			}
			return found;
		}
		for(std::filesystem::directory_iterator it(std::filesystem::u8path(folder), ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code fe;
			const std::string name = utf8Of(it->path().filename());
			if(it->is_directory(fe) && !fe && !name.empty() && name[0] != '.' && name[0] != '$') found.push_back(utf8Of(it->path()));
		}
		std::sort(found.begin(), found.end());
		return found;
	}

	static void browseTo(App& app, const std::string& folder)
	{
		app.browseFolder = folder;
		app.settingsRowsFocus = true;   // the list changed under the focus: back to its first row
	}

	// Opens the list at `folder`, or the user's own when that isn't one.
	static void openBrowse(App& app, int what, const std::string& folder)
	{
		std::error_code ec;
		std::string at = folder;
		if(at.empty() || !std::filesystem::is_directory(std::filesystem::u8path(at), ec))
		{
			const char* home = SDL_GetUserFolder(SDL_FOLDER_HOME);
			at = home ? home : "";
		}
		while(at.size() > 3 && (at.back() == '/' || at.back() == '\\')) at.pop_back();
		app.browse = what;
		browseTo(app, at);
	}

	// The folder list a gamepad walks (#91): up, into a folder, and the BIOS to use or the folder to add.
	static void sectionBrowse(Page& p)
	{
		App& app = p.app;
		const bool bios = app.browse == App::BROWSE_BIOS;
		// Read when the folder changes, not every frame.
		static std::string listedFor;
		static int listedWhat = App::BROWSE_NONE;
		static std::vector<std::string> folders;
		static std::vector<BiosFile> files;
		if(listedWhat != app.browse || listedFor != app.browseFolder)
		{
			listedWhat = app.browse;
			listedFor = app.browseFolder;
			folders = foldersIn(listedFor);
			files = bios && !listedFor.empty() ? listBioses(listedFor) : std::vector<BiosFile>();
		}
		const std::string at = app.browseFolder;
		std::string go;
		bool move = false, done = false;
		groupBegin(p);
		if(rowInfo(p, "Here", at.empty() ? std::string("The drives") : at, at.empty() ? nullptr : "Up")) { go = folderAbove(at); move = true; }
		if(!bios && !at.empty() && rowInfo(p, "This folder", "Its discs, and the folders' inside it", "Add"))
		{
			std::vector<std::string> library = app.library ? app.library->folders : libraryFolders(app.settings);
			if(std::find(library.begin(), library.end(), at) == library.end()) library.push_back(at);
			setLibraryFolders(app, library);
			done = true;
		}
		for(size_t i = 0; i < files.size(); i++)
		{
			ImGui::PushID(static_cast<int>(i));
			if(rowInfo(p, files[i].check.name.c_str(), files[i].file, "Use"))
			{
				app.requests.useBios = files[i].path;
				done = true;
			}
			ImGui::PopID();
		}
		groupEnd(p);
		if(!folders.empty())
		{
			groupBegin(p);
			for(size_t i = 0; i < folders.size(); i++)
			{
				ImGui::PushID(static_cast<int>(i));
				const std::string name = at.empty() ? folders[i] : folderName(folders[i]);
				if(rowInfo(p, name.c_str(), std::string(), "Open")) { go = folders[i]; move = true; }
				ImGui::PopID();
			}
			groupEnd(p);
		}
		if(move) browseTo(app, go);
		if(done)
		{
			app.browse = App::BROWSE_NONE;
			app.settingsRowsFocus = true;
		}
	}

	static void sectionLibrary(Page& p)
	{
		App& app = p.app;
		if(app.library)
		{
			// The gallery's folders (#90): the path under each one's name, and the button that takes it out.
			std::vector<std::string> folders = app.library->folders;
			int remove = -1;
			groupBegin(p);
			for(size_t i = 0; i < folders.size(); i++)
			{
				ImGui::PushID(static_cast<int>(i));
				if(rowInfo(p, folderName(folders[i]).c_str(), folders[i], "Remove")) remove = static_cast<int>(i);
				ImGui::PopID();
			}
			if(rowInfo(p, "Add a folder", "The folders inside it are looked in too", "Choose...")) app.requests.chooseLibrary = true;
			if((app.pads[0] || app.pads[1]) && rowInfo(p, "Add with the gamepad", "A list of folders here, in place of the system's window", "Browse"))
				openBrowse(app, App::BROWSE_LIBRARY, folders.empty() ? std::string() : folders.back());
			const bool scanning = app.library->scanning();
			const std::string discs = std::to_string(app.library->discs().size()) + (scanning ? " so far, looking..." : " found");
			if(rowInfo(p, "Discs", discs, folders.empty() || scanning ? nullptr : "Look again")) app.requests.rescanLibrary = true;
			groupEnd(p);
			if(remove >= 0)
			{
				folders.erase(folders.begin() + remove);
				setLibraryFolders(app, folders);
			}
			note(p, "Removing a folder takes its games out of the gallery; their files stay where they are.");

			// The covers: downloaded only when the button is pressed, and only with the switch on (#90). The library
			// is one for every game, so the switch writes the global value whatever the page's scope.
			const bool forGame = app.settingsForGame;
			app.settingsForGame = false;
			groupBegin(p);
			rowBool(p, KEY_DOWNLOADS, false, "Download covers when I ask",
				"From libretro-thumbnails, by the disc's Redump name: only that name is sent. A picture of yours beside "
				"the disc, or the game's last screen, goes first");
			app.settingsForGame = forGame;
			if(app.covers && app.library->downloads)
			{
				const std::string status = app.covers->status();
				const bool running = app.covers->running();
				if(rowInfo(p, "Covers", status.empty() ? "For the games with no picture" : status, running ? nullptr : "Find covers"))
					app.covers->find(app.library->discs());
			}
			groupEnd(p);
		}
		const std::string folder = app.settings.folder();
		if(folder.empty())
		{
			note(p, "No data folder: SDL could not give one, so nothing is kept between runs.");
			return;
		}
		const std::string backups = folder + "/" + BACKUP_FOLDER, states = folder + "/" + STATES_FOLDER, logs = folder + "/" + LOG_FOLDER;
		groupBegin(p);
		if(rowInfo(p, "Data folder", folder, "Open")) openFolder(folder);
		rowInfo(p, "Settings file", app.settings.path(), nullptr);
		if(rowInfo(p, "Backup memories", backups, "Open")) openFolder(backups);
		if(rowInfo(p, "Save states", states, "Open")) openFolder(states);
		if(rowInfo(p, "Logs", logs, "Open")) openFolder(logs);
		groupEnd(p);
	}

	static void sectionLog(Page& p)
	{
		groupBegin(p);
		if(rowInfo(p, "Log file", p.app.log.isOpen() ? p.app.log.path() : std::string("No log file: the data folder can't be written"),
			"Open the folder"))
			p.app.requests.openLogFolder = true;
		groupEnd(p);
		note(p, "A bug report needs this folder's chevoz.log, and chevoz.previous.log after a crash.");
	}
}
}
