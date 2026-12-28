/**
 *    Name:         ui_theme.h
 *    Description:  chevoz's look in Dear ImGui (#88): the design's colour tokens, its spacing, and the fonts.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.2.0: icon buttons and tooltips, icons centred by their ink, #373), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/app.h"

#include <imgui.h>

namespace saturn
{
namespace app
{
namespace theme
{
	// The colour tokens of the interface's design (Sebas's pen.dev file, local/ui.pen; docs/decisions.md): a light
	// theme from the Japanese Saturn's grey case, warm greys, charcoal text and one ink-blue accent. IM_COL32 takes
	// R, G, B, A.
	constexpr ImU32 BG          = IM_COL32(0xD9, 0xD7, 0xD2, 0xFF);   // the window behind everything
	constexpr ImU32 SURFACE     = IM_COL32(0xE9, 0xE7, 0xE3, 0xFF);   // panels, menus, the side bars
	constexpr ImU32 RAISED      = IM_COL32(0xF5, 0xF4, 0xF1, 0xFF);   // a control on a surface, the selected tab
	constexpr ImU32 ZEBRA       = IM_COL32(0xE1, 0xDF, 0xDA, 0xFF);   // every other row of a table
	constexpr ImU32 HEADER      = IM_COL32(0xDE, 0xDC, 0xD7, 0xFF);   // a panel's title strip, the hint bar
	constexpr ImU32 LINE        = IM_COL32(0xBC, 0xB9, 0xB2, 0xFF);   // borders and separators
	constexpr ImU32 TEXT        = IM_COL32(0x1C, 0x1C, 0x1C, 0xFF);
	constexpr ImU32 MUTED       = IM_COL32(0x45, 0x43, 0x3F, 0xFF);   // secondary text, idle icons
	constexpr ImU32 DIM         = IM_COL32(0x5C, 0x59, 0x53, 0xFF);   // hints, counts, disabled: the pen's #64615B was 4.3 to 1 on BG, under the 4.5 small text needs (#371)
	constexpr ImU32 ACCENT      = IM_COL32(0x1F, 0x3F, 0xAE, 0xFF);   // the one accent: focus, the primary action
	constexpr ImU32 ACCENT_SOFT = IM_COL32(0x1F, 0x3F, 0xAE, 0x1A);   // the selected row's wash
	constexpr ImU32 ON_ACCENT   = IM_COL32(0xFF, 0xFF, 0xFF, 0xFF);   // text on the accent
	constexpr ImU32 OK          = IM_COL32(0x1A, 0x6A, 0x3B, 0xFF);   // the pen's #1E7B45 was 3.7 to 1 on BG
	constexpr ImU32 BAD         = IM_COL32(0xB3, 0x26, 0x1E, 0xFF);
	constexpr ImU32 INFO        = IM_COL32(0x1F, 0x3F, 0xAE, 0xFF);

	// The development layer's tokens: the same family dark, warm greys with a lighter ink blue, the names the same.
	namespace dark
	{
		constexpr ImU32 BG          = IM_COL32(0x14, 0x14, 0x13, 0xFF);
		constexpr ImU32 SURFACE     = IM_COL32(0x1C, 0x1C, 0x1B, 0xFF);
		constexpr ImU32 RAISED      = IM_COL32(0x26, 0x26, 0x24, 0xFF);
		constexpr ImU32 ZEBRA       = IM_COL32(0x20, 0x20, 0x1F, 0xFF);
		constexpr ImU32 HEADER      = IM_COL32(0x18, 0x18, 0x17, 0xFF);
		constexpr ImU32 LINE        = IM_COL32(0x36, 0x35, 0x31, 0xFF);
		constexpr ImU32 TEXT        = IM_COL32(0xEC, 0xEA, 0xE5, 0xFF);
		constexpr ImU32 MUTED       = IM_COL32(0xA8, 0xA5, 0x9E, 0xFF);
		constexpr ImU32 DIM         = IM_COL32(0x91, 0x8E, 0x87, 0xFF);   // the pen's #7E7B74 was 3.6 to 1 on RAISED
		constexpr ImU32 ACCENT      = IM_COL32(0x7C, 0x93, 0xFF, 0xFF);
		constexpr ImU32 ACCENT_SOFT = IM_COL32(0x7C, 0x93, 0xFF, 0x26);
		constexpr ImU32 ON_ACCENT   = IM_COL32(0x0B, 0x0B, 0x0B, 0xFF);
		constexpr ImU32 OK          = IM_COL32(0x5B, 0xBF, 0x7A, 0xFF);
		constexpr ImU32 BAD         = IM_COL32(0xE5, 0x53, 0x4B, 0xFF);
		constexpr ImU32 INFO        = IM_COL32(0x7C, 0x93, 0xFF, 0xFF);
	}

	// One palette's tokens, so apply() and pushDark() set ImGui's colours from either with the same mapping.
	struct Palette
	{
		ImU32 bg, surface, raised, zebra, header, line, text, muted, dim, accent, accentSoft, onAccent, ok, bad, info;
	};
	constexpr Palette LIGHT = {BG, SURFACE, RAISED, ZEBRA, HEADER, LINE, TEXT, MUTED, DIM, ACCENT, ACCENT_SOFT, ON_ACCENT, OK, BAD, INFO};
	constexpr Palette DARK = {dark::BG, dark::SURFACE, dark::RAISED, dark::ZEBRA, dark::HEADER, dark::LINE, dark::TEXT,
		dark::MUTED, dark::DIM, dark::ACCENT, dark::ACCENT_SOFT, dark::ON_ACCENT, dark::OK, dark::BAD, dark::INFO};

	// The design's sizes in points at a scale of 1 (a 1280x720 window): text 14, small text 12, title 22,
	// corners 10 on cards and buttons and 8 on rows, padding 12 by 8 on controls.
	constexpr float FONT_SIZE       = 14.0f;
	constexpr float FONT_SIZE_SMALL = 12.0f;
	constexpr float FONT_SIZE_TITLE = 22.0f;
	constexpr float ROUNDING        = 10.0f;
	constexpr float ROUNDING_ROW    = 8.0f;

	// Loads the embedded fonts at FONT_SIZE times `scale`, each with fa-solid-900's glyphs from ICON_RANGE_FIRST to
	// ICON_RANGE_LAST merged in (icons.h). Call once, before the renderer backend builds its font texture.
	Fonts loadFonts(float scale);
	// An icon of icons.h, `size` pixels high, with what is drawn of it centred on `centre`. A text's box is the line's, with
	// the font's ascent and the glyph's advance: an icon centred by its box sits up and to one side (Sebas, 27-12-2026,
	// of the Settings page's X: "ni centrada esta").
	void drawIcon(ImDrawList* dl, ImFont* font, float size, ImVec2 centre, ImU32 colour, const char* icon);

	// An invisible button the pad reaches, whose focus ring the caller draws: ImGui's own nav cursor isn't drawn on it, or
	// there were two rings, one inside the other (seen 30-11-2026). EnableNav: ImGui 1.92 leaves an InvisibleButton out
	// of the pad's navigation otherwise (ImGuiItemFlags_NoNav).
	bool navButton(const char* id, ImVec2 size);

	// The design's icon button (local/ui.pen, "Btn gear"): `size` pixels, filled with `fill`, the icon centred, the accent's
	// ring under the pointer or the focus. `k` is the scale.
	constexpr float ICON_BUTTON = 38.0f;      // its side in points
	constexpr float ICON_BUTTON_ICON = 17.0f;
	constexpr float FOCUS_RING = 2.0f;
	bool iconButton(const char* id, const char* icon, ImFont* font, ImVec2 size, float iconSize, float rounding, ImU32 fill, ImU32 colour, float k);

	// The tooltip of the item drawn last: a charcoal pill with light text under it, after the pointer rests there (Sebas,
	// 29-11-2026: "el tooltip esta feo", of ImGui's own box).
	void tooltip(ImFont* font, const char* text, float k);

	// Sets ImGui's style from LIGHT, scaled by `scale` (the display's content scale), and keeps DARK's colours for
	// pushDark().
	void apply(float scale);
	// The development layer's windows draw between pushDark() and popDark(): every ImGuiCol from DARK.
	void pushDark();
	void popDark();
}
}
}
