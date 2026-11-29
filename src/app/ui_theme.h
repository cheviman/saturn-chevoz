/**
 *    Name:         ui_theme.h
 *    Description:  saturn's look in Dear ImGui (#261): the design's colour tokens, its spacing, and the fonts.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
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
	constexpr ImU32 DIM         = IM_COL32(0x64, 0x61, 0x5B, 0xFF);   // hints, counts, disabled
	constexpr ImU32 ACCENT      = IM_COL32(0x1F, 0x3F, 0xAE, 0xFF);   // the one accent: focus, the primary action
	constexpr ImU32 ACCENT_SOFT = IM_COL32(0x1F, 0x3F, 0xAE, 0x1A);   // the selected row's wash
	constexpr ImU32 ON_ACCENT   = IM_COL32(0xFF, 0xFF, 0xFF, 0xFF);   // text on the accent
	constexpr ImU32 OK          = IM_COL32(0x1E, 0x7B, 0x45, 0xFF);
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
		constexpr ImU32 DIM         = IM_COL32(0x7E, 0x7B, 0x74, 0xFF);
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
	// Sets ImGui's style from LIGHT, scaled by `scale` (the display's content scale), and keeps DARK's colours for
	// pushDark().
	void apply(float scale);
	// The development layer's windows draw between pushDark() and popDark(): every ImGuiCol from DARK.
	void pushDark();
	void popDark();
}
}
}
