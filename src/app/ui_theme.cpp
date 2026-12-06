/**
 *    Name:         ui_theme.cpp
 *    Description:  chevoz's look in Dear ImGui (#261): the design's colour tokens, its spacing, and the fonts.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_theme.h"
#include "app/icons.h"

#include <imgui.h>

// The embedded font byte arrays (generated from the .otf files in the repo).
extern const unsigned char font_inter_regular[];
extern const unsigned int font_inter_regular_size;
extern const unsigned char font_inter_semibold[];
extern const unsigned int font_inter_semibold_size;
extern const unsigned char font_mono_regular[];
extern const unsigned int font_mono_regular_size;
extern const unsigned char font_fa_solid[];
extern const unsigned int font_fa_solid_size;

namespace saturn
{
namespace app
{
namespace theme
{
namespace
{
	// The design's sizes in pixels at a scale of 1 (a 1280x720 window), from the pen.dev file (local/ui.pen).
	constexpr float WINDOW_ROUNDING     = 10.0f;
	constexpr float CHILD_ROUNDING      = 10.0f;
	constexpr float POPUP_ROUNDING      = 10.0f;
	constexpr float FRAME_ROUNDING      = 8.0f;
	constexpr float GRAB_ROUNDING       = 8.0f;
	constexpr float TAB_ROUNDING        = 8.0f;
	constexpr float SCROLLBAR_ROUNDING  = 10.0f;
	constexpr float WINDOW_BORDER       = 1.0f;
	constexpr float FRAME_BORDER        = 0.0f;
	constexpr float POPUP_BORDER        = 1.0f;
	constexpr float WINDOW_PAD_X        = 16.0f;
	constexpr float WINDOW_PAD_Y        = 16.0f;
	constexpr float FRAME_PAD_X         = 12.0f;
	constexpr float FRAME_PAD_Y         = 8.0f;
	constexpr float ITEM_SPACE_X        = 10.0f;
	constexpr float ITEM_SPACE_Y        = 8.0f;
	constexpr float ITEM_INNER_X        = 8.0f;
	constexpr float ITEM_INNER_Y        = 6.0f;
	constexpr float CELL_PAD_X          = 8.0f;
	constexpr float CELL_PAD_Y          = 6.0f;
	constexpr float INDENT_SPACING      = 20.0f;
	constexpr float SCROLLBAR_SIZE      = 12.0f;
	constexpr float GRAB_MIN_SIZE       = 10.0f;

	// The dark palette's colours, kept so pushDark() can restore them.
	ImVec4 darkColors[ImGuiCol_COUNT];

	// Converts a colour token to an ImVec4, optionally scaling its alpha.
	ImVec4 col(ImU32 c, float alpha = 1.0f)
	{
		ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
		v.w *= alpha;
		return v;
	}

	// Sets every ImGuiCol from the palette's fields.
	void setColors(ImVec4* c, const Palette& p)
	{
		c[ImGuiCol_Text] = col(p.text);
		c[ImGuiCol_TextDisabled] = col(p.dim);
		c[ImGuiCol_WindowBg] = col(p.bg);
		c[ImGuiCol_ChildBg] = col(p.surface);
		c[ImGuiCol_PopupBg] = col(p.surface);
		c[ImGuiCol_Border] = col(p.line);
		c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
		c[ImGuiCol_FrameBg] = col(p.raised);
		c[ImGuiCol_FrameBgHovered] = col(p.zebra);
		c[ImGuiCol_FrameBgActive] = col(p.line);
		c[ImGuiCol_TitleBg] = col(p.header);
		c[ImGuiCol_TitleBgActive] = col(p.header);
		c[ImGuiCol_TitleBgCollapsed] = col(p.header);
		c[ImGuiCol_MenuBarBg] = col(p.header);
		c[ImGuiCol_ScrollbarBg] = col(p.bg);
		c[ImGuiCol_ScrollbarGrab] = col(p.line);
		c[ImGuiCol_ScrollbarGrabHovered] = col(p.dim);
		c[ImGuiCol_ScrollbarGrabActive] = col(p.muted);
		c[ImGuiCol_CheckMark] = col(p.accent);
		c[ImGuiCol_SliderGrab] = col(p.accent);
		c[ImGuiCol_SliderGrabActive] = col(p.accent);
		c[ImGuiCol_Button] = col(p.raised);
		c[ImGuiCol_ButtonHovered] = col(p.zebra);
		c[ImGuiCol_ButtonActive] = col(p.accent, 0.6f);
		c[ImGuiCol_Header] = col(p.accentSoft);
		c[ImGuiCol_HeaderHovered] = col(p.zebra);
		c[ImGuiCol_HeaderActive] = col(p.accentSoft);
		c[ImGuiCol_Separator] = col(p.line);
		c[ImGuiCol_SeparatorHovered] = col(p.accent);
		c[ImGuiCol_SeparatorActive] = col(p.accent);
		c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
		c[ImGuiCol_ResizeGripHovered] = col(p.accent, 0.5f);
		c[ImGuiCol_ResizeGripActive] = col(p.accent);
		c[ImGuiCol_Tab] = col(p.surface);
		c[ImGuiCol_TabHovered] = col(p.raised);
		c[ImGuiCol_TabSelected] = col(p.raised);
		c[ImGuiCol_TabSelectedOverline] = col(p.accent);
		c[ImGuiCol_TabDimmed] = col(p.surface);
		c[ImGuiCol_TabDimmedSelected] = col(p.raised);
		c[ImGuiCol_DockingPreview] = col(p.accent, 0.5f);
		c[ImGuiCol_DockingEmptyBg] = col(p.bg);
		c[ImGuiCol_TextSelectedBg] = col(p.accent, 0.35f);
		c[ImGuiCol_NavCursor] = col(p.accent);
		c[ImGuiCol_ModalWindowDimBg] = col(p.text, 0.45f);
		c[ImGuiCol_PlotLines] = col(p.muted);
		c[ImGuiCol_PlotHistogram] = col(p.accent);
		c[ImGuiCol_TableHeaderBg] = col(p.header);
		c[ImGuiCol_TableBorderStrong] = col(p.line);
		c[ImGuiCol_TableBorderLight] = col(p.line);
		c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
		c[ImGuiCol_TableRowBgAlt] = col(p.zebra);
		c[ImGuiCol_DragDropTarget] = col(p.accent);
	}
}

Fonts loadFonts(float scale)
{
	ImFontAtlas* fonts = ImGui::GetIO().Fonts;
	Fonts result;

	// Inter Regular: the default font, loaded first.
	ImFontConfig cfg;
	cfg.FontDataOwnedByAtlas = false;
	result.ui = fonts->AddFontFromMemoryTTF((void*)font_inter_regular, (int)font_inter_regular_size,
		FONT_SIZE * scale, &cfg);

	// Merge the icons into Inter Regular.
	ImFontConfig icons;
	icons.MergeMode = true;
	icons.FontDataOwnedByAtlas = false;
	icons.PixelSnapH = true;
	icons.GlyphMinAdvanceX = FONT_SIZE * scale;
	static const ImWchar range[] = { ICON_RANGE_FIRST, ICON_RANGE_LAST, 0 };
	fonts->AddFontFromMemoryTTF((void*)font_fa_solid, (int)font_fa_solid_size, FONT_SIZE * scale, &icons, range);

	// Inter SemiBold.
	cfg = ImFontConfig();
	cfg.FontDataOwnedByAtlas = false;
	result.uiBold = fonts->AddFontFromMemoryTTF((void*)font_inter_semibold, (int)font_inter_semibold_size,
		FONT_SIZE * scale, &cfg);
	icons = ImFontConfig();
	icons.MergeMode = true;
	icons.FontDataOwnedByAtlas = false;
	icons.PixelSnapH = true;
	icons.GlyphMinAdvanceX = FONT_SIZE * scale;
	fonts->AddFontFromMemoryTTF((void*)font_fa_solid, (int)font_fa_solid_size, FONT_SIZE * scale, &icons, range);

	// JetBrains Mono.
	cfg = ImFontConfig();
	cfg.FontDataOwnedByAtlas = false;
	result.mono = fonts->AddFontFromMemoryTTF((void*)font_mono_regular, (int)font_mono_regular_size,
		FONT_SIZE * scale, &cfg);
	icons = ImFontConfig();
	icons.MergeMode = true;
	icons.FontDataOwnedByAtlas = false;
	icons.PixelSnapH = true;
	icons.GlyphMinAdvanceX = FONT_SIZE * scale;
	fonts->AddFontFromMemoryTTF((void*)font_fa_solid, (int)font_fa_solid_size, FONT_SIZE * scale, &icons, range);

	return result;
}

void apply(float scale)
{
	ImGuiStyle& s = ImGui::GetStyle();
	s = ImGuiStyle();

	s.WindowRounding = WINDOW_ROUNDING;
	s.ChildRounding = CHILD_ROUNDING;
	s.PopupRounding = POPUP_ROUNDING;
	s.FrameRounding = FRAME_ROUNDING;
	s.GrabRounding = GRAB_ROUNDING;
	s.TabRounding = TAB_ROUNDING;
	s.ScrollbarRounding = SCROLLBAR_ROUNDING;

	s.WindowBorderSize = WINDOW_BORDER;
	s.FrameBorderSize = FRAME_BORDER;
	s.PopupBorderSize = POPUP_BORDER;

	s.WindowPadding = ImVec2(WINDOW_PAD_X, WINDOW_PAD_Y);
	s.FramePadding = ImVec2(FRAME_PAD_X, FRAME_PAD_Y);
	s.ItemSpacing = ImVec2(ITEM_SPACE_X, ITEM_SPACE_Y);
	s.ItemInnerSpacing = ImVec2(ITEM_INNER_X, ITEM_INNER_Y);
	s.CellPadding = ImVec2(CELL_PAD_X, CELL_PAD_Y);
	s.IndentSpacing = INDENT_SPACING;
	s.ScrollbarSize = SCROLLBAR_SIZE;
	s.GrabMinSize = GRAB_MIN_SIZE;

	s.ScaleAllSizes(scale);

	setColors(s.Colors, LIGHT);
	setColors(darkColors, DARK);
}

void pushDark()
{
	for (int i = 0; i < ImGuiCol_COUNT; i++)
		ImGui::PushStyleColor(i, darkColors[i]);
}

void popDark()
{
	ImGui::PopStyleColor(ImGuiCol_COUNT);
}
}
}
}
