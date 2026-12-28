/**
 *    Name:         ui_theme.cpp
 *    Description:  chevoz's look in Dear ImGui (#88): the design's colour tokens, its spacing, and the fonts.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.2.0: icon buttons and tooltips, icons centred by their ink, #373), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_theme.h"
#include "app/icons.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <cfloat>
#include <cmath>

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

// Font Awesome draws an icon round 0.375 of its size above the baseline, and Inter's capitals have their middle at 0.300
// of theirs: merged as they come, every icon of the window stood that much above the words beside it (#371).
constexpr float ICON_DROP = 0.375f - 0.300f;

constexpr float TIP_PAD_X = 10.0f;
constexpr float TIP_PAD_Y = 6.0f;
constexpr float TIP_ROUNDING = 8.0f;
constexpr float TIP_OFFSET = 10.0f;        // under the item, not under the pointer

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
	icons.GlyphOffset.y = ICON_DROP * FONT_SIZE * scale;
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
	icons.GlyphOffset.y = ICON_DROP * FONT_SIZE * scale;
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
	icons.GlyphOffset.y = ICON_DROP * FONT_SIZE * scale;
	fonts->AddFontFromMemoryTTF((void*)font_fa_solid, (int)font_fa_solid_size, FONT_SIZE * scale, &icons, range);

	return result;
}

void drawIcon(ImDrawList* dl, ImFont* font, float size, ImVec2 centre, ImU32 colour, const char* icon)
{
	unsigned int code = 0;
	ImTextCharFromUtf8(&code, icon, nullptr);
	ImFontBaked* baked = font->GetFontBaked(size);
	const ImFontGlyph* g = baked->FindGlyph((ImWchar)code);
	const float s = size / baked->Size;
	dl->AddText(font, size, ImVec2(std::round(centre.x - (g->X0 + g->X1) * 0.5f * s), std::round(centre.y - (g->Y0 + g->Y1) * 0.5f * s)), colour, icon);
}

bool navButton(const char* id, ImVec2 size)
{
	ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32_BLACK_TRANS);
	const bool pressed = ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
	ImGui::PopStyleColor();
	return pressed;
}

bool iconButton(const char* id, const char* icon, ImFont* font, ImVec2 size, float iconSize, float rounding, ImU32 fill, ImU32 colour, float k)
{
	const ImVec2 at = ImGui::GetCursorScreenPos(), end(at.x + size.x, at.y + size.y);
	const bool pressed = navButton(id, size);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(at, end, ImGui::IsItemActive() ? LINE : fill, rounding);
	if(ImGui::IsItemHovered() || ImGui::IsItemFocused()) dl->AddRect(at, end, ACCENT, rounding, 0, FOCUS_RING * k);
	drawIcon(dl, font, iconSize, ImVec2(at.x + size.x * 0.5f, at.y + size.y * 0.5f), colour, icon);
	return pressed;
}

void tooltip(ImFont* font, const char* text, float k)
{
	if(!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) return;
	const ImVec2 item = ImGui::GetItemRectMin(), itemMax = ImGui::GetItemRectMax();
	// Centred under the item, and inside the window for one at its edge.
	const ImVec2 ts = font->CalcTextSizeA(FONT_SIZE_SMALL * k, FLT_MAX, 0.0f, text);
	const ImGuiViewport* view = ImGui::GetMainViewport();
	const float half = ts.x * 0.5f + (TIP_PAD_X + TIP_OFFSET) * k;
	const float x = ImClamp((item.x + itemMax.x) * 0.5f, view->Pos.x + half, ImMax(view->Pos.x + half, view->Pos.x + view->Size.x - half));
	ImGui::SetNextWindowPos(ImVec2(x, itemMax.y + TIP_OFFSET * k), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(TIP_PAD_X * k, TIP_PAD_Y * k));
	// A tooltip is a window of its own to Dear ImGui, not a popup: the pages' square windows made it square.
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, TIP_ROUNDING * k);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
	ImGui::PushStyleColor(ImGuiCol_PopupBg, TEXT);
	ImGui::PushStyleColor(ImGuiCol_Text, ON_ACCENT);
	if(ImGui::BeginTooltip())
	{
		ImGui::PushFont(font, FONT_SIZE_SMALL * k);
		ImGui::TextUnformatted(text);
		ImGui::PopFont();
		ImGui::EndTooltip();
	}
	ImGui::PopStyleColor(2);
	ImGui::PopStyleVar(4);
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
