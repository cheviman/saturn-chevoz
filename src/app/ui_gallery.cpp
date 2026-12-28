/**
 *    Name:         ui_gallery.cpp
 *    Description:  chevoz's gallery (#90), as Sebas's pen.dev frame "Gallery" (local/ui.pen): the top bar with the
 *                  tabs and the search, the grid of cards, the details with the IP.BIN table, the hint bar, the
 *                  on-screen keyboard and the settings panel. Every size below is the frame's, in points at a scale
 *                  of 1 (a 1280x720 window). And the first screen of a run with no BIOS or no library (#137), which
 *                  has no frame in the file: it is made of the gallery's bars, buttons, sizes and colours.
 *    Version:      0.2.2
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.2.2: Start on the first screen, #367; the button that reads the folders again, #368), 27-12-2026 (0.2.1: paths taken as UTF-8, #356), 22-12-2026 (#137: the set up screen), 30-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_gallery.h"
#include "machine/host_text.h"
#include "app/icons.h"
#include "app/region_check.h"
#include "app/ui_theme.h"

#include <imgui.h>
#include <imgui_internal.h>   // NavInputSource: whether the pad or the keyboard opened the search

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace saturn
{
namespace app
{
	// The frame's regions: the top bar, the hint bar, the details panel on the right, the grid's margins.
	constexpr float TOP_BAR_HEIGHT = 64.0f;
	constexpr float HINT_BAR_HEIGHT = 48.0f;
	constexpr float DETAILS_WIDTH = 360.0f;
	constexpr float EDGE = 24.0f;                 // the grid's and the bars' side margin
	constexpr float SECTION_TOP = 20.0f;          // the grid's title from the top bar
	constexpr float SECTION_GAP = 16.0f;          // the title to the first row
	// The Game Card component: the cover, the title and the meta line under it, the gaps between cards.
	constexpr float CARD_WIDTH = 160.0f;
	constexpr float CARD_COVER = 200.0f;
	constexpr float CARD_HEIGHT = 245.0f;
	constexpr float CARD_GAP_X = 18.0f;
	constexpr float CARD_GAP_Y = 16.0f;
	constexpr float COLUMN_SLACK = 0.001f;        // of a column, for the float division of an exact fit
	constexpr float CARD_TITLE_Y = 208.0f;
	constexpr float CARD_META_Y = 232.0f;
	constexpr float CARD_INSET = 12.0f;           // the fallback's text from the cover's edge
	constexpr float CARD_FALLBACK_PRODUCT_Y = 155.0f;
	constexpr float CARD_FALLBACK_TITLE_Y = 172.0f;
	constexpr float BADGE = 24.0f;                // the picture source's badge, at 8,8
	constexpr float BADGE_INSET = 8.0f;
	constexpr float BADGE_ROUNDING = 6.0f;
	constexpr float STAR_INSET = 12.0f;           // the favourite's star from the cover's top right
	constexpr float FOCUS_RING = 2.0f;
	constexpr ImU32 FALLBACK_TOP = IM_COL32(0xEC, 0xEA, 0xE6, 0xFF);    // the cover's gradient with no picture
	constexpr ImU32 FALLBACK_BOTTOM = IM_COL32(0xDC, 0xDA, 0xD5, 0xFF);
	constexpr ImU32 TEST_DISC_ICON = IM_COL32(0xA3, 0xAB, 0xB9, 0xFF);  // the design's compact-disc on a test disc
	// The details panel: its padding, the hero picture, the IP.BIN table's rows, the stats, the actions.
	constexpr float DETAILS_PAD = 20.0f;
	constexpr float HERO_HEIGHT = 112.0f;
	constexpr float ROW_HEIGHT = 30.0f;
	constexpr float ROW_INSET = 12.0f;
	constexpr float STAT_HEIGHT = 55.0f;
	constexpr float STAT_GAP = 12.0f;
	constexpr float ACTION_HEIGHT = 44.0f;
	constexpr float ACTION_GAP = 10.0f;
	// The top bar: the brand mark, the tabs (pills), the search box, the square buttons.
	constexpr float BRAND_MARK = 7.0f;            // the mark's radius (14 across)
	constexpr float TAB_HEIGHT = 33.0f;
	constexpr float TAB_PAD = 14.0f;
	constexpr float TAB_GAP = 4.0f;
	constexpr float SEARCH_WIDTH = 280.0f;
	constexpr float SEARCH_MIN_WIDTH = 160.0f;   // a narrow window (960 points since fea136d) shrinks the search
	constexpr float SEARCH_HEIGHT = 38.0f;
	constexpr float BAR_GAP = 24.0f;
	constexpr float BUTTON_GAP = 8.0f;           // the folder's two buttons, side by side
	constexpr float PAD_PILL_X = 12.0f;          // the pad status's padding inside its outline
	constexpr float PAD_PILL_Y = 6.0f;
	// The hint bar's glyphs: a ring 24 across with the button's letter.
	constexpr float GLYPH = 12.0f;
	constexpr float HINT_GAP = 28.0f;
	// Type sizes in points.
	// The first screen (#137). The pen has no frame for it: the margins, the radius and the type sizes are the
	// gallery's and the Settings page's; the card's width leaves the same air at its sides as the Settings rows.
	constexpr float SETUP_WIDTH = 760.0f;
	constexpr float SETUP_HEAD = 72.0f;            // the title and its line, to the card
	constexpr float SETUP_SUBTITLE_Y = 34.0f;
	constexpr float SETUP_ROW = 96.0f;
	constexpr float SETUP_ROW_TITLE_Y = 16.0f;
	constexpr float SETUP_ROW_TEXT_Y = 38.0f;
	constexpr float SETUP_ROW_DETAIL_Y = 58.0f;
	constexpr float SETUP_MARK_X = 34.0f;          // the step's mark, its centre from the card's left
	constexpr float SETUP_TEXT_X = 64.0f;
	constexpr float SETUP_BUTTON_WIDTH = 120.0f;
	constexpr float SETUP_MIN_TOP = 24.0f;

	constexpr float SIZE_BRAND = 20.0f;
	constexpr float SIZE_NAME = 22.0f;
	constexpr float SIZE_VALUE = 15.0f;
	constexpr float SIZE_CARD = 13.0f;
	constexpr float SIZE_SMALL = 12.0f;
	constexpr float SIZE_META = 11.0f;
	constexpr float SIZE_FALLBACK = 10.0f;
	// The on-screen keyboard: its keys and its rows, a key's size.
	// A key is 48 by 48 points with 8 between keys: a pad's focus and a pointer both need targets that size, apart
	// (ui-ux-pro-max: 44-48 points, at least 8 between; Sebas, 29-11-2026: "tenes los botones pegados").
	constexpr float KEY_WIDTH = 48.0f;
	constexpr float KEY_HEIGHT = 48.0f;
	constexpr float KEY_GAP = 8.0f;
	constexpr int KEYS_PER_ROW = 13;
	static const char* const KEY_ROWS[] = { "ABCDEFGHIJKLM", "NOPQRSTUVWXYZ", "0123456789-.'" };
	constexpr int SEARCH_TEXT_SIZE = 128;
	constexpr float PANEL_PAD = 20.0f;           // the panels' padding, the details panel's
	constexpr int64_t SECONDS_PER_MINUTE = 60;
	constexpr int64_t SECONDS_PER_HOUR = 3600;
	constexpr int DAYS_AS_WORDS = 7;              // "N days ago" up to a week, a date after
	// The test discs' product ID (Disc::testDisc).
	static const char* const TAB_NAMES[GALLERY_TABS] = { "All", "Favourites", "Recent", "Test discs" };
	static const char* const SECTION_NAMES[GALLERY_TABS] = { "All games", "Favourites", "Recently played", "Test discs" };

	static std::string lower(std::string s)
	{
		for(char& c : s) c = (char)std::tolower((unsigned char)c);
		return s;
	}

	std::vector<const Disc*> galleryView(const GalleryModel& model, int tab, const std::string& search)
	{
		const std::string needle = lower(search);
		std::vector<const Disc*> out;
		for(const Disc& d : model.discs)
		{
			const DiscState st = model.state ? model.state(d.key()) : DiscState{};
			if(tab == TAB_FAVOURITES && !st.favourite) continue;
			if(tab == TAB_RECENT && st.lastPlayed == 0) continue;
			if(tab == TAB_TEST && !d.testDisc()) continue;
			if(!needle.empty())
			{
				const std::string name = utf8Of(pathFromUtf8(d.path).filename());
				if(lower(d.title).find(needle) == std::string::npos && lower(d.product).find(needle) == std::string::npos
					&& lower(name).find(needle) == std::string::npos) continue;
			}
			out.push_back(&d);
		}
		if(tab == TAB_RECENT)
			std::stable_sort(out.begin(), out.end(), [&](const Disc* a, const Disc* b)
				{ return model.state(a->key()).lastPlayed > model.state(b->key()).lastPlayed; });
		return out;
	}

	std::string lastPlayedText(int64_t when, int64_t now)
	{
		if(when <= 0) return "Never";
		SDL_DateTime a{}, b{};
		if(!SDL_TimeToDateTime(SDL_SECONDS_TO_NS(when), &a, true) || !SDL_TimeToDateTime(SDL_SECONDS_TO_NS(now), &b, true)) return "Never";
		// Days between the two local dates, counted by the calendar, not by 24-hour spans.
		auto dayNumber = [](const SDL_DateTime& t) { return (int64_t)t.year * 372 + (t.month - 1) * 31 + (t.day - 1); };
		const int64_t yearsApart = b.year - a.year;
		char text[32];
		if(yearsApart == 0 && a.month == b.month)
		{
			const int64_t days = dayNumber(b) - dayNumber(a);
			if(days <= 0) return "Today";
			if(days == 1) return "Yesterday";
			if(days < DAYS_AS_WORDS) { std::snprintf(text, sizeof text, "%lld days ago", (long long)days); return text; }
		}
		else
		{
			const int64_t days = (now - when) / (SECONDS_PER_HOUR * 24);
			if(days < 1) return "Yesterday";   // a month or a year changed overnight
			if(days < DAYS_AS_WORDS) { std::snprintf(text, sizeof text, "%lld days ago", (long long)days + 1); return text; }
		}
		std::snprintf(text, sizeof text, "%02d-%02d-%04d", a.day, a.month, a.year);
		return text;
	}

	static void textAt(ImDrawList* dl, ImFont* font, float points, float k, ImVec2 at, ImU32 colour, const char* text,
		float clip = 0.0f)
	{
		if(clip > 0.0f)
		{
			// Cut with an ellipsis to the width, so a long title never runs past its card.
			std::string cut = text;
			const float size = points * k;
			if(font->CalcTextSizeA(size, FLT_MAX, 0.0f, cut.c_str()).x > clip)
			{
				while(!cut.empty() && font->CalcTextSizeA(size, FLT_MAX, 0.0f, (cut + "...").c_str()).x > clip) cut.pop_back();
				cut += "...";
			}
			dl->AddText(font, size, at, colour, cut.c_str());
			return;
		}
		dl->AddText(font, points * k, at, colour, text);
	}

	// A picture filling a rectangle as the design's "cover" mode: scaled to cover it, centred, the rest cut.
	static void coverImage(ImDrawList* dl, ImTextureID texture, ImVec2 size, ImVec2 a, ImVec2 b, float rounding)
	{
		const float w = b.x - a.x, h = b.y - a.y;
		const float scale = std::max(w / size.x, h / size.y);
		const float u = (w / scale) / size.x, v = (h / scale) / size.y;
		const ImVec2 uv0((1.0f - u) * 0.5f, (1.0f - v) * 0.5f), uv1(uv0.x + u, uv0.y + v);
		dl->AddImageRounded(ImTextureRef(texture), a, b, uv0, uv1, IM_COL32_WHITE, rounding);
	}

	static const char* sourceIcon(PictureSource source)
	{
		switch(source)
		{
		case PictureSource::USER: return ICON_IMAGE;
		case PictureSource::FRAME: return ICON_CAMERA;
		case PictureSource::DOWNLOADED: return ICON_CLOUD_ARROW_DOWN;
		default: return ICON_COMPACT_DISC;
		}
	}

	static std::string sourceText(const Disc& d)
	{
		switch(d.pictureSource())
		{
		case PictureSource::USER:
		{
			const bool covers = lower(utf8Of(pathFromUtf8(d.userPicture).parent_path().filename())) == "covers";
			return covers ? "Your picture \xC2\xB7 covers folder" : "Your picture \xC2\xB7 beside the disc";
		}
		case PictureSource::FRAME: return "The game's last screen";
		case PictureSource::DOWNLOADED: return "Downloaded \xC2\xB7 libretro-thumbnails";
		default: return "No picture yet: play it once, or put a cover.png beside it";
		}
	}

	// A button this file draws, focus ring included: ImGui's own nav cursor isn't drawn on it, or with a pad there
	// were two rings, one inside the other (seen 30-11-2026). EnableNav: ImGui 1.92 leaves an InvisibleButton out of
	// the pad's navigation otherwise (ImGuiItemFlags_NoNav).
	static bool navButton(const char* id, ImVec2 size)
	{
		ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32_BLACK_TRANS);
		const bool pressed = ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
		ImGui::PopStyleColor();
		return pressed;
	}

	// The design's panels: the bars and the grid have no fill of their own, the window's BG shows (the theme gives
	// every child SURFACE, and the whole gallery was the details panel's colour, #137), and no panel has corners.
	static void pushPenPanels()
	{
		ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32_BLACK_TRANS);
		ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
	}

	static void popPenPanels()
	{
		ImGui::PopStyleVar();
		ImGui::PopStyleColor();
	}

	// One card of the grid. Returns true when it asks to start the game: A or Enter on it, or a double click.
	static bool drawCard(App& app, GalleryState& state, const GalleryModel& model, const Disc& d, float k, GalleryActions& actions)
	{
		const ImVec2 at = ImGui::GetCursorScreenPos();
		ImGui::PushID(d.path.c_str());
		const bool pressed = navButton("card", ImVec2(CARD_WIDTH * k, CARD_HEIGHT * k));
		const bool focused = ImGui::IsItemFocused();
		const bool hovered = ImGui::IsItemHovered();
		bool start = false;
		// A press by the mouse selects (it comes with the button's release); by the pad (A) or the keyboard (Enter),
		// ImGui's nav activation, it starts.
		if(pressed && !ImGui::IsMouseReleased(ImGuiMouseButton_Left)) start = true;
		if(hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) start = true;
		// The pointer moving onto a card takes the focus too, so the card the pad focused before doesn't take the
		// selection back on the frames the mouse stands still (Sebas, 29-11-2026: it marked the hovered card, then
		// flickered back to the one selected before).
		const ImVec2 delta = ImGui::GetIO().MouseDelta;
		if(hovered && !focused && (delta.x != 0.0f || delta.y != 0.0f))
		{
			ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
			ImGui::SetNavCursorVisible(false);
		}
		// While the grid asks for the focus back, the one on a card is ImGui's, not the user's choice: when the gallery
		// comes back (from the Settings page or a game) ImGui gives its window a first focus on the next frame, the
		// first card, and that took the selection from the card left (seen in the window, 29-11-2026).
		const bool chosen = focused && !state.focusGrid;
		if(pressed || chosen || (hovered && (delta.x != 0.0f || delta.y != 0.0f))) state.selectedPath = d.path;
		if(focused)
		{
			state.focusedTitle = d.title;
			if(ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false)) actions.favourite = d.key();
		}
		ImGui::PopID();

		ImDrawList* dl = ImGui::GetWindowDrawList();
		const DiscState st = model.state ? model.state(d.key()) : DiscState{};
		const ImVec2 a = at, b(at.x + CARD_WIDTH * k, at.y + CARD_COVER * k);
		const float r = theme::ROUNDING * k;
		ImVec2 size;
		const ImTextureID texture = model.picture ? model.picture(d.picture(), size) : ImTextureID_Invalid;
		if(texture != ImTextureID_Invalid) coverImage(dl, texture, size, a, b, r);
		else
		{
			// One rounded rectangle, its vertices shaded from top to bottom. Three rectangles stood for it before, and
			// the plain one covered the gradient's first 10 points: a band across every cover (seen 30-11-2026, #137).
			const int first = dl->VtxBuffer.Size;
			dl->AddRectFilled(a, b, FALLBACK_TOP, r);
			ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, first, dl->VtxBuffer.Size, a, ImVec2(a.x, b.y), FALLBACK_TOP, FALLBACK_BOTTOM);
			textAt(dl, app.fonts.mono, SIZE_FALLBACK, k, ImVec2(a.x + CARD_INSET * k, a.y + CARD_FALLBACK_PRODUCT_Y * k), theme::DIM, d.product.c_str());
			textAt(dl, app.fonts.uiBold, SIZE_CARD, k, ImVec2(a.x + CARD_INSET * k, a.y + CARD_FALLBACK_TITLE_Y * k), theme::MUTED,
				d.title.c_str(), (CARD_WIDTH - 2 * CARD_INSET) * k);
		}
		const bool lit = focused || state.selectedPath == d.path;
		if(lit) state.litCards++;
		dl->AddRect(a, b, lit ? theme::ACCENT : theme::LINE, r, 0, (lit ? FOCUS_RING : 1.0f) * k);
		// The picture's source, a badge at the top left; the favourite's star at the top right.
		const ImVec2 ba(a.x + BADGE_INSET * k, a.y + BADGE_INSET * k), bb(ba.x + BADGE * k, ba.y + BADGE * k);
		dl->AddRectFilled(ba, bb, theme::SURFACE, BADGE_ROUNDING * k);
		const char* icon = sourceIcon(d.pictureSource());
		const ImVec2 is = app.fonts.ui->CalcTextSizeA(SIZE_SMALL * k, FLT_MAX, 0.0f, icon);
		textAt(dl, app.fonts.ui, SIZE_SMALL, k, ImVec2(ba.x + (BADGE * k - is.x) * 0.5f, ba.y + (BADGE * k - is.y) * 0.5f),
			d.testDisc() && d.pictureSource() == PictureSource::NONE ? TEST_DISC_ICON : theme::MUTED, icon);
		if(st.favourite)
		{
			const ImVec2 ss = app.fonts.ui->CalcTextSizeA(SIZE_VALUE * k, FLT_MAX, 0.0f, ICON_STAR);
			textAt(dl, app.fonts.ui, SIZE_VALUE, k, ImVec2(b.x - STAR_INSET * k - ss.x, a.y + STAR_INSET * k), theme::ACCENT, ICON_STAR);
		}
		textAt(dl, app.fonts.uiBold, SIZE_CARD, k, ImVec2(a.x, a.y + CARD_TITLE_Y * k), theme::TEXT, d.title.c_str(), CARD_WIDTH * k);
		const std::string meta = (d.testDisc() ? std::string("Test disc") : d.region) + " \xC2\xB7 " + playedText(st.playedSeconds);
		textAt(dl, app.fonts.ui, SIZE_META, k, ImVec2(a.x, a.y + CARD_META_Y * k), theme::DIM, meta.c_str(), CARD_WIDTH * k);
		return start;
	}

	// A row of the IP.BIN table: the label on the left, the value on the right in the mono font, every other row
	// with the zebra's wash.
	static void tableRow(App& app, ImDrawList* dl, ImVec2 at, float width, float k, int row, const char* label, const std::string& value)
	{
		if(row % 2 == 0) dl->AddRectFilled(at, ImVec2(at.x + width, at.y + ROW_HEIGHT * k), theme::ZEBRA, theme::ROUNDING_ROW * k);
		const float y = at.y + (ROW_HEIGHT * k - SIZE_SMALL * k) * 0.5f;
		textAt(dl, app.fonts.ui, SIZE_SMALL, k, ImVec2(at.x + ROW_INSET * k, y), theme::DIM, label);
		const float labelRoom = app.fonts.ui->CalcTextSizeA(SIZE_SMALL * k, FLT_MAX, 0.0f, label).x + 2 * ROW_INSET * k;
		const float room = width - labelRoom - ROW_INSET * k;
		std::string cut = value;
		const float size = SIZE_SMALL * k;
		while(!cut.empty() && app.fonts.mono->CalcTextSizeA(size, FLT_MAX, 0.0f, cut.c_str()).x > room) cut.pop_back();
		const float w = app.fonts.mono->CalcTextSizeA(size, FLT_MAX, 0.0f, cut.c_str()).x;
		dl->AddText(app.fonts.mono, size, ImVec2(at.x + width - ROW_INSET * k - w, y), theme::TEXT, cut.c_str());
	}

	// A tooltip of the gallery's: a charcoal pill with light text, the design's small size, padded and rounded,
	// shown after the pointer rests on the item (Sebas, 29-11-2026: "el tooltip esta feo", ImGui's default box).
	constexpr float TIP_PAD_X = 10.0f;
	constexpr float TIP_PAD_Y = 6.0f;
	constexpr float TIP_ROUNDING = 8.0f;
	constexpr float TIP_OFFSET = 10.0f;        // under the item, not under the pointer

	static void tooltip(App& app, const char* text, float k)
	{
		if(!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) return;
		const ImVec2 item = ImGui::GetItemRectMin(), itemMax = ImGui::GetItemRectMax();
		ImGui::SetNextWindowPos(ImVec2((item.x + itemMax.x) * 0.5f, itemMax.y + TIP_OFFSET * k), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(TIP_PAD_X * k, TIP_PAD_Y * k));
		ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, TIP_ROUNDING * k);
		ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
		ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::TEXT);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::ON_ACCENT);
		if(ImGui::BeginTooltip())
		{
			ImGui::PushFont(app.fonts.ui, SIZE_SMALL * k);
			ImGui::TextUnformatted(text);
			ImGui::PopFont();
			ImGui::EndTooltip();
		}
		ImGui::PopStyleColor(2);
		ImGui::PopStyleVar(3);
	}

	// A button of the design's: a rounded box filled with `fill`, its label centred. Nav-focusable.
	static bool boxButton(const char* id, const char* label, ImVec2 size, ImU32 fill, ImU32 text, ImFont* font, float points, float k)
	{
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const bool pressed = navButton(id, size);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
		dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), fill, theme::ROUNDING * k);
		if(hot) dl->AddRect(at, ImVec2(at.x + size.x, at.y + size.y), theme::ACCENT, theme::ROUNDING * k, 0, FOCUS_RING * k);
		const ImVec2 ts = font->CalcTextSizeA(points * k, FLT_MAX, 0.0f, label);
		dl->AddText(font, points * k, ImVec2(at.x + (size.x - ts.x) * 0.5f, at.y + (size.y - ts.y) * 0.5f), text, label);
		return pressed;
	}

	static void drawDetails(App& app, GalleryState& state, const GalleryModel& model, const Disc* d, float k, GalleryActions& actions)
	{
		const float w = (DETAILS_WIDTH - 2 * DETAILS_PAD) * k;
		ImDrawList* dl = ImGui::GetWindowDrawList();
		ImGui::SetCursorPos(ImVec2(DETAILS_PAD * k, DETAILS_PAD * k));
		if(!d)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
			ImGui::TextUnformatted(model.scanning ? "Looking for discs in the library..." : "No disc here. Add a folder in Settings, or try another tab.");
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			return;
		}
		const DiscState st = model.state ? model.state(d->key()) : DiscState{};
		ImVec2 at = ImGui::GetCursorScreenPos();
		// The hero: the game's picture, or the fallback's gradient.
		ImVec2 size;
		const ImTextureID texture = model.picture ? model.picture(d->picture(), size) : ImTextureID_Invalid;
		const ImVec2 hb(at.x + w, at.y + HERO_HEIGHT * k);
		if(texture != ImTextureID_Invalid) coverImage(dl, texture, size, at, hb, theme::ROUNDING * k);
		else dl->AddRectFilled(at, hb, FALLBACK_BOTTOM, theme::ROUNDING * k);
		dl->AddRect(at, hb, theme::LINE, theme::ROUNDING * k);
		at.y += (HERO_HEIGHT + 14.0f) * k;
		// The name and where its picture comes from.
		textAt(dl, app.fonts.uiBold, SIZE_NAME, k, at, theme::TEXT, d->title.c_str(), w);
		at.y += (SIZE_NAME + 11.0f) * k;
		const std::string source = std::string(sourceIcon(d->pictureSource())) + "  " + sourceText(*d);
		textAt(dl, app.fonts.ui, SIZE_SMALL, k, at, theme::DIM, source.c_str(), w);
		at.y += (SIZE_SMALL + 2.0f + 14.0f) * k;
		// The IP.BIN table: what identifies the disc.
		const struct { const char* label; std::string value; } rows[] = {
			{ "Title (IP.BIN)", d->title }, { "Product", d->product }, { "Version", d->version }, { "Region", d->region },
			{ "Peripherals", d->peripherals } };
		int n = 0;
		for(const auto& row : rows) { tableRow(app, dl, at, w, k, n++, row.label, row.value); at.y += ROW_HEIGHT * k; }
		at.y += 14.0f * k;
		// The stats: played and last played.
		const float sw = (w - STAT_GAP * k) * 0.5f;
		const struct { const char* icon; std::string value; const char* label; } stats[] = {
			{ ICON_STOPWATCH, playedText(st.playedSeconds), "played" }, { ICON_CLOCK_ROTATE_LEFT, lastPlayedText(st.lastPlayed, model.now), "last played" } };
		for(int i = 0; i < 2; i++)
		{
			const ImVec2 sa(at.x + i * (sw + STAT_GAP * k), at.y);
			dl->AddRectFilled(sa, ImVec2(sa.x + sw, sa.y + STAT_HEIGHT * k), theme::RAISED, theme::ROUNDING * k);
			const std::string value = std::string(stats[i].icon) + "  " + stats[i].value;
			textAt(dl, app.fonts.uiBold, SIZE_VALUE, k, ImVec2(sa.x + 10 * k, sa.y + 9 * k), theme::TEXT, value.c_str(), sw - 20 * k);
			textAt(dl, app.fonts.ui, SIZE_META, k, ImVec2(sa.x + 10 * k, sa.y + 33 * k), theme::DIM, stats[i].label);
		}
		at.y += (STAT_HEIGHT + 14.0f) * k;
		//? cheviman/saroo-clone#7: the SAROO marks (which firmware launched it) and the SAROO button come with the launch through SAROO.
		// The actions: Play, and the favourite's star.
		ImGui::SetCursorScreenPos(at);
		const float fav = ACTION_HEIGHT * k;
		ImGuiWindow* panel = ImGui::GetCurrentWindow();
		if(boxButton("play", ICON_PLAY "  Play", ImVec2(w - fav - ACTION_GAP * k, ACTION_HEIGHT * k), theme::ACCENT, theme::ON_ACCENT, app.fonts.uiBold, SIZE_VALUE, k))
			actions.start = d->path;
		const ImGuiID play = ImGui::GetItemID();
		const bool onPlay = ImGui::IsItemFocused();
		ImGui::SameLine(0.0f, ACTION_GAP * k);
		if(boxButton("favourite", ICON_STAR, ImVec2(fav, fav), theme::RAISED, st.favourite ? theme::ACCENT : theme::DIM, app.fonts.ui, SIZE_VALUE, k))
			actions.favourite = d->key();
		const ImGuiID star = ImGui::GetItemID();
		const bool onStar = ImGui::IsItemFocused();
		state.inDetails = onPlay || onStar;
		(void)star;
		// The dpad moves in and out of the details with ImGui's navigation; X brings the focus straight to Play and B
		// takes it back to the card.
		if(state.focusDetails)
		{
			ImGui::FocusWindow(panel);
			ImGui::SetFocusID(play, panel);
			ImGui::SetNavCursorVisible(true);
			state.focusDetails = false;
		}
		else if((onPlay || onStar) && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) state.focusGrid = true;
	}

	static void glyph(ImDrawList* dl, App& app, ImVec2 centre, float k, const char* letter, ImU32 colour)
	{
		dl->AddCircle(centre, GLYPH * k, colour, 0, 1.5f * k);
		const ImVec2 ts = app.fonts.uiBold->CalcTextSizeA(SIZE_META * k, FLT_MAX, 0.0f, letter);
		dl->AddText(app.fonts.uiBold, SIZE_META * k, ImVec2(centre.x - ts.x * 0.5f, centre.y - ts.y * 0.5f), colour, letter);
	}

	// One hint of a bottom bar, at `x`: the button's glyph (a name longer than an icon as text) and what it does.
	// Returns where the next one goes.
	static float drawHint(ImDrawList* dl, App& app, float x, float cy, float k, const char* letter, ImU32 colour, const char* what)
	{
		if(std::strlen(letter) > 3)
		{
			const ImVec2 ls = app.fonts.uiBold->CalcTextSizeA(SIZE_META * k, FLT_MAX, 0.0f, letter);
			dl->AddText(app.fonts.uiBold, SIZE_META * k, ImVec2(x, cy - ls.y * 0.5f), colour, letter);
			x += ls.x + 8 * k;
		}
		else
		{
			glyph(dl, app, ImVec2(x + GLYPH * k, cy), k, letter, colour);
			x += 2 * GLYPH * k + 8 * k;
		}
		const ImVec2 ts = app.fonts.ui->CalcTextSizeA(SIZE_CARD * k, FLT_MAX, 0.0f, what);
		dl->AddText(app.fonts.ui, SIZE_CARD * k, ImVec2(x, cy - ts.y * 0.5f), theme::MUTED, what);
		return x + ts.x + HINT_GAP * k;
	}

	static void drawHints(App& app, const GalleryModel& model, int count, ImVec2 a, ImVec2 b, float k)
	{
		ImDrawList* dl = ImGui::GetWindowDrawList();
		dl->AddRectFilled(a, b, theme::BG);
		dl->AddLine(a, ImVec2(b.x, a.y), theme::LINE);
		const struct { const char* letter; ImU32 colour; const char* what; } hints[] = {
			{ "A", theme::OK, "Play" }, { "X", theme::ACCENT, "Details" }, { "Y", theme::ACCENT, "Favourite" },
			{ "B", theme::BAD, "Back" }, { ICON_BARS, theme::MUTED, "Settings" }, { ICON_WINDOW_RESTORE, theme::MUTED, "Search" },
			{ "LB RB", theme::MUTED, "Tabs" } };
		float x = a.x + EDGE * k;
		const float cy = (a.y + b.y) * 0.5f;
		// The pad's buttons are explained only while a pad is connected (Sebas, 29-11-2026): with the mouse they are
		// noise; the count and the folder stay.
		for(const auto& h : hints)
		{
			if(!model.padConnected) break;
			x = drawHint(dl, app, x, cy, k, h.letter, h.colour, h.what);
		}
		char right[512];
		const std::string folder = app.library && !app.library->folders.empty() ? app.library->folders[0] : std::string();
		std::snprintf(right, sizeof right, "%s%d discs \xC2\xB7 %s", model.scanning ? "Scanning... " : "", count, folder.c_str());
		const ImVec2 rs = app.fonts.mono->CalcTextSizeA(SIZE_SMALL * k, FLT_MAX, 0.0f, right);
		dl->AddText(app.fonts.mono, SIZE_SMALL * k, ImVec2(b.x - EDGE * k - rs.x, cy - rs.y * 0.5f), theme::DIM, right);
	}

	// The top bar: the brand, the tabs with their counts, the search box, the folder and settings buttons, the pad.
	// The bars' brand, the mark and the name. Returns where it ends, from the bar's left.
	static float drawBrand(ImDrawList* dl, App& app, ImVec2 o, float cy, float k)
	{
		dl->AddCircleFilled(ImVec2(o.x + EDGE * k + BRAND_MARK * k, cy), BRAND_MARK * k, theme::ACCENT);
		const ImVec2 bs = app.fonts.uiBold->CalcTextSizeA(SIZE_BRAND * k, FLT_MAX, 0.0f, "chevoz");
		const float x = EDGE * k + 2 * BRAND_MARK * k + 10 * k;
		dl->AddText(app.fonts.uiBold, SIZE_BRAND * k, ImVec2(o.x + x, cy - bs.y * 0.5f), theme::TEXT, "chevoz");
		return x + bs.x;
	}

	// The bars' right end: the pad and the settings' gear. Returns the gear's left, from the bar's left.
	static float drawPadAndGear(ImDrawList* dl, App& app, ImVec2 o, float cy, float width, bool padConnected, float k, bool& settings)
	{
		const char* pad = padConnected ? ICON_GAMEPAD "  Port 1" : ICON_GAMEPAD "  No pad";
		const ImVec2 ps = app.fonts.ui->CalcTextSizeA(SIZE_SMALL * k, FLT_MAX, 0.0f, pad);
		float right = width - EDGE * k - ps.x - 2 * PAD_PILL_X * k;
		const float pillH = ps.y + 2 * PAD_PILL_Y * k;
		dl->AddRect(ImVec2(o.x + right, cy - pillH * 0.5f), ImVec2(o.x + width - EDGE * k, cy + pillH * 0.5f), theme::LINE, pillH * 0.5f);
		dl->AddText(app.fonts.ui, SIZE_SMALL * k, ImVec2(o.x + right + PAD_PILL_X * k, cy - ps.y * 0.5f), padConnected ? theme::MUTED : theme::DIM, pad);
		right -= BAR_GAP * k + SEARCH_HEIGHT * k;
		ImGui::SetCursorPos(ImVec2(right, (TOP_BAR_HEIGHT - SEARCH_HEIGHT) * 0.5f * k));
		if(boxButton("settings", ICON_GEAR, ImVec2(SEARCH_HEIGHT * k, SEARCH_HEIGHT * k), theme::SURFACE, theme::MUTED, app.fonts.ui, SIZE_VALUE, k))
			settings = true;
		tooltip(app, "Settings (Menu)", k);
		return right;
	}

	static void drawTopBar(App& app, GalleryState& state, const GalleryModel& model, float k, GalleryActions& actions)
	{
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const ImVec2 o = ImGui::GetWindowPos();
		const float width = ImGui::GetWindowWidth();
		const float cy = o.y + TOP_BAR_HEIGHT * k * 0.5f;
		dl->AddLine(ImVec2(o.x, o.y + TOP_BAR_HEIGHT * k - 1), ImVec2(o.x + width, o.y + TOP_BAR_HEIGHT * k - 1), theme::LINE);
		const float brandW = drawBrand(dl, app, o, cy, k);

		// The tabs: pills, the chosen one raised. LB and RB on the pad go through them.
		float x = brandW + BAR_GAP * k;
		for(int t = 0; t < GALLERY_TABS; t++)
		{
			char count[16];
			std::snprintf(count, sizeof count, "%d", (int)galleryView(model, t, std::string()).size());
			// The chosen tab at 600, its count in the mono font. The design's other tabs are at 500: Inter Medium isn't
			// among the embedded fonts (Regular and SemiBold), so they are Regular.
			ImFont* const font = state.tab == t ? app.fonts.uiBold : app.fonts.ui;
			const ImVec2 ls = font->CalcTextSizeA(theme::FONT_SIZE * k, FLT_MAX, 0.0f, TAB_NAMES[t]);
			const ImVec2 cs = app.fonts.mono->CalcTextSizeA(SIZE_SMALL * k, FLT_MAX, 0.0f, count);
			const float tw = TAB_PAD * k * 2 + ls.x + 8 * k + cs.x;
			ImGui::SetCursorPos(ImVec2(x, (TOP_BAR_HEIGHT - TAB_HEIGHT) * 0.5f * k));
			ImGui::PushID(t);
			const ImVec2 ta = ImGui::GetCursorScreenPos();
			if(navButton("tab", ImVec2(tw, TAB_HEIGHT * k))) { state.tab = t; state.focusGrid = true; }
			const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
			ImGui::PopID();
			const ImVec2 tb(ta.x + tw, ta.y + TAB_HEIGHT * k);
			if(state.tab == t) dl->AddRectFilled(ta, tb, theme::RAISED, TAB_HEIGHT * k * 0.5f);
			if(hot) dl->AddRect(ta, tb, theme::ACCENT, TAB_HEIGHT * k * 0.5f, 0, FOCUS_RING * k);
			const float ty = ta.y + (TAB_HEIGHT * k - ls.y) * 0.5f;
			dl->AddText(font, theme::FONT_SIZE * k, ImVec2(ta.x + TAB_PAD * k, ty), state.tab == t ? theme::TEXT : theme::MUTED, TAB_NAMES[t]);
			dl->AddText(app.fonts.mono, SIZE_SMALL * k, ImVec2(ta.x + TAB_PAD * k + ls.x + 8 * k, ty + (ls.y - cs.y) * 0.5f + 1), theme::DIM, count);
			x += tw + TAB_GAP * k;
		}

		// From the right: the pad, the settings, the folder, the search.
		float right = drawPadAndGear(dl, app, o, cy, width, model.padConnected, k, actions.settings);
		right -= BAR_GAP * k + SEARCH_HEIGHT * k;
		ImGui::SetCursorPos(ImVec2(right, (TOP_BAR_HEIGHT - SEARCH_HEIGHT) * 0.5f * k));
		if(boxButton("folder", ICON_FOLDER_OPEN, ImVec2(SEARCH_HEIGHT * k, SEARCH_HEIGHT * k), theme::SURFACE, theme::MUTED, app.fonts.ui, SIZE_VALUE, k))
			actions.chooseFolder = true;
		tooltip(app, "Add a library folder", k);
		right -= BUTTON_GAP * k + SEARCH_HEIGHT * k;
		ImGui::SetCursorPos(ImVec2(right, (TOP_BAR_HEIGHT - SEARCH_HEIGHT) * 0.5f * k));
		if(boxButton("rescan", ICON_ROTATE, ImVec2(SEARCH_HEIGHT * k, SEARCH_HEIGHT * k), theme::SURFACE, theme::MUTED, app.fonts.ui, SIZE_VALUE, k))
			actions.rescan = true;
		tooltip(app, "Look for new discs and covers (F5)", k);
		// The search takes the room between the tabs and the buttons, up to the design's width.
		const float searchW = std::max(SEARCH_MIN_WIDTH * k, std::min(SEARCH_WIDTH * k, right - BAR_GAP * k - x));
		right -= BAR_GAP * k + searchW;
		ImGui::SetCursorPos(ImVec2(right, (TOP_BAR_HEIGHT - SEARCH_HEIGHT) * 0.5f * k));
		const ImVec2 sa = ImGui::GetCursorScreenPos();
		if(navButton("search", ImVec2(searchW, SEARCH_HEIGHT * k))) state.keyboardOpen = true;
		const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
		const ImVec2 sb(sa.x + searchW, sa.y + SEARCH_HEIGHT * k);
		dl->AddRectFilled(sa, sb, theme::SURFACE, theme::ROUNDING * k);
		dl->AddRect(sa, sb, hot ? theme::ACCENT : theme::LINE, theme::ROUNDING * k, 0, hot ? FOCUS_RING * k : 1.0f);
		const std::string shown = state.search.empty() ? "Search title, product number..." : state.search;
		const ImVec2 qs = app.fonts.ui->CalcTextSizeA(SIZE_CARD * k, FLT_MAX, 0.0f, ICON_MAGNIFYING_GLASS);
		dl->AddText(app.fonts.ui, SIZE_CARD * k, ImVec2(sa.x + 14 * k, sa.y + (SEARCH_HEIGHT * k - qs.y) * 0.5f), theme::DIM, ICON_MAGNIFYING_GLASS);
		textAt(dl, app.fonts.ui, SIZE_CARD, k, ImVec2(sa.x + 39 * k, sa.y + (SEARCH_HEIGHT * k - qs.y) * 0.5f),
			state.search.empty() ? theme::DIM : theme::TEXT, shown.c_str(), searchW - 50 * k);
	}

	// The on-screen keyboard for the search: the pad's way to type (Sebas, 28-11-2026: driven by the pad alone).
	// The keyboard's own text box takes a physical keyboard's typing at the same time.
	// The theme's window padding and item spacing, as drawGallery found them before setting both to 0 for its own
	// layout: the search's keyboard and the settings are popups begun inside the gallery and take them back.
	static ImVec2 panelPadding, panelSpacing;

	static void pushPanelStyle(float k)
	{
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(std::max(panelPadding.x, PANEL_PAD * k), std::max(panelPadding.y, PANEL_PAD * k)));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(std::max(panelSpacing.x, KEY_GAP * k), std::max(panelSpacing.y, KEY_GAP * k)));
	}

	static void drawKeyboard(App& app, GalleryState& state, float k)
	{
		if(state.keyboardOpen && !ImGui::IsPopupOpen("search"))
		{
			ImGui::OpenPopup("search");
		}
		const ImGuiViewport* view = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(ImVec2(view->WorkPos.x + view->WorkSize.x * 0.5f, view->WorkPos.y + (TOP_BAR_HEIGHT + 16) * k), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::SURFACE);
		pushPanelStyle(k);
		if(!ImGui::BeginPopupModal("search", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
		{
			ImGui::PopStyleVar(2);
			ImGui::PopStyleColor();
			state.keyboardOpen = false;
			return;
		}
		static bool byPad = false;
		if(ImGui::IsWindowAppearing()) byPad = ImGui::GetCurrentContext()->NavInputSource == ImGuiInputSource_Gamepad;
		char text[SEARCH_TEXT_SIZE];
		std::snprintf(text, sizeof text, "%s", state.search.c_str());
		const float rowWidth = (KEYS_PER_ROW * KEY_WIDTH + (KEYS_PER_ROW - 1) * KEY_GAP) * k;
		ImGui::SetNextItemWidth(rowWidth);
		if(ImGui::IsWindowAppearing() && !byPad) ImGui::SetKeyboardFocusHere();
		bool done = false;
		if(ImGui::InputTextWithHint("##query", ICON_MAGNIFYING_GLASS "  Search title, product number...", text, sizeof text, ImGuiInputTextFlags_EnterReturnsTrue))
			done = true;
		state.search = text;
		ImGui::Spacing();
		ImGui::PushFont(app.fonts.uiBold, SIZE_VALUE * k);
		bool first = true;
		for(const char* row : KEY_ROWS)
		{
			for(const char* c = row; *c; c++)
			{
				if(c != row) ImGui::SameLine(0.0f, KEY_GAP * k);
				const char label[2] = { *c, 0 };
				if(first && ImGui::IsWindowAppearing() && byPad) ImGui::SetKeyboardFocusHere();
				first = false;
				if(ImGui::Button(label, ImVec2(KEY_WIDTH * k, KEY_HEIGHT * k)) && state.search.size() + 1 < SEARCH_TEXT_SIZE)
					state.search += *c;
			}
		}
		ImGui::PopFont();
		const float wide = (rowWidth - 3 * KEY_GAP * k) / 4;
		if(ImGui::Button("Space", ImVec2(wide, KEY_HEIGHT * k))) state.search += ' ';
		ImGui::SameLine(0.0f, KEY_GAP * k);
		if(ImGui::Button(ICON_ARROW_ROTATE_LEFT "  Delete", ImVec2(wide, KEY_HEIGHT * k)) && !state.search.empty()) state.search.pop_back();
		ImGui::SameLine(0.0f, KEY_GAP * k);
		if(ImGui::Button(ICON_XMARK "  Clear", ImVec2(wide, KEY_HEIGHT * k))) state.search.clear();
		ImGui::SameLine(0.0f, KEY_GAP * k);
		ImGui::PushStyleColor(ImGuiCol_Button, theme::ACCENT);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::ACCENT);
		ImGui::PushStyleColor(ImGuiCol_Text, theme::ON_ACCENT);
		if(ImGui::Button(ICON_CHECK "  Done", ImVec2(wide, KEY_HEIGHT * k))) done = true;
		ImGui::PopStyleColor(3);
		// Start ends the search as Done does; B or Esc too, keeping what was typed.
		if(!ImGui::IsWindowAppearing() && (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)
			|| ImGui::IsKeyPressed(ImGuiKey_Escape, false))) done = true;
		if(done)
		{
			state.keyboardOpen = false;
			state.focusGrid = true;
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor();
	}

	GalleryActions drawGallery(App& app, GalleryState& state, const GalleryModel& model, float k)
	{
		GalleryActions actions;
		state.litCards = 0;
		const ImGuiViewport* view = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(view->WorkPos);
		ImGui::SetNextWindowSize(view->WorkSize);
		panelPadding = ImGui::GetStyle().WindowPadding;
		panelSpacing = ImGui::GetStyle().ItemSpacing;
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, theme::BG);
		ImGui::Begin("gallery", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
			| ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
		// Back from the Settings page, the guide or a game: the focus goes to the selected card.
		if(ImGui::IsWindowAppearing()) state.focusGrid = true;
		const bool modal = state.keyboardOpen;

		// The pad's own buttons, while no panel is over the gallery: LB and RB change tab, Start opens the settings,
		// Back (View) the search's keyboard, B clears the search or comes back from the details, X the details.
		if(!modal && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
		{
			if(ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) { state.tab = (state.tab + GALLERY_TABS - 1) % GALLERY_TABS; state.focusGrid = true; }
			if(ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) { state.tab = (state.tab + 1) % GALLERY_TABS; state.focusGrid = true; }
			if(ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false)) actions.settings = true;
			if(ImGui::IsKeyPressed(ImGuiKey_F5, false)) actions.rescan = true;
			if(ImGui::IsKeyPressed(ImGuiKey_GamepadBack, false)) state.keyboardOpen = true;
			if(ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false)) state.focusDetails = true;
			// B from the details goes back to the card (drawDetails); from the grid it clears the search.
			if(ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !state.inDetails)
			{
				if(!state.search.empty()) state.search.clear();
				state.focusGrid = true;
			}
		}

		pushPenPanels();
		ImGui::BeginChild("top", ImVec2(0.0f, TOP_BAR_HEIGHT * k), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);
		drawTopBar(app, state, model, k, actions);
		ImGui::EndChild();

		const std::vector<const Disc*> shown = galleryView(model, state.tab, state.search);
		state.shown = (int)shown.size();
		// A new scan empties the grid and fills it again: the disc that was selected is selected again once it ends.
		if(actions.rescan && !model.scanning) state.selectAfterScan = state.selectedPath;
		else if(!model.scanning && !state.selectAfterScan.empty())
		{
			for(const Disc* d : shown)
				if(d->path == state.selectAfterScan) { state.selectedPath = d->path; state.focusGrid = true; }
			state.selectAfterScan.clear();
		}
		const float bodyH = view->WorkSize.y - (TOP_BAR_HEIGHT + HINT_BAR_HEIGHT) * k;
		const float gridW = view->WorkSize.x - DETAILS_WIDTH * k;

		// The grid: as many columns as the width holds, scrolling down. NavFlattened with the top bar and the details,
		// so the dpad goes from a card up to the tabs and right to Play.
		ImGui::BeginChild("grid", ImVec2(gridW, bodyH), ImGuiChildFlags_NavFlattened);
		ImGuiWindow* grid = ImGui::GetCurrentWindow();
		ImGui::SetCursorPos(ImVec2(EDGE * k, SECTION_TOP * k));
		ImGui::PushStyleColor(ImGuiCol_Text, theme::MUTED);
		ImGui::PushFont(app.fonts.uiBold, SIZE_CARD * k);
		if(state.search.empty()) ImGui::TextUnformatted(SECTION_NAMES[state.tab]);
		else ImGui::Text("%s \xE2\x80\x9C%s\xE2\x80\x9D", SECTION_NAMES[state.tab], state.search.c_str());
		ImGui::PopFont();
		ImGui::PopStyleColor();
		// The design's window holds five cards exactly (1280 - 360 - 2 x 24 = 5 x 160 + 4 x 18), and the division then
		// lands a hair under 5 at a display scale of 1.25: the grid showed four (seen 30-11-2026, #137). COLUMN_SLACK
		// of a card's step is far under a pixel and far over the rounding.
		const int columns = std::max(1, (int)((gridW - 2 * EDGE * k + CARD_GAP_X * k) / ((CARD_WIDTH + CARD_GAP_X) * k) + COLUMN_SLACK));
		state.focusedTitle.clear();
		bool anySelected = false;
		std::vector<ImGuiID> cardIds(shown.size());
		std::vector<ImRect> cardRects(shown.size());
		int selectedCard = -1, focusedCard = -1;
		for(size_t i = 0; i < shown.size(); i++)
		{
			const int col = (int)(i % columns), row = (int)(i / columns);
			ImGui::SetCursorPos(ImVec2((EDGE + col * (CARD_WIDTH + CARD_GAP_X)) * k,
				(SECTION_TOP + SIZE_CARD + SECTION_GAP + row * (CARD_HEIGHT + CARD_GAP_Y)) * k));
			if(drawCard(app, state, model, *shown[i], k, actions)) actions.start = shown[i]->path;
			cardIds[i] = ImGui::GetItemID();
			cardRects[i] = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
			if(ImGui::IsItemFocused()) focusedCard = (int)i;
			if(shown[i]->path == state.selectedPath) { anySelected = true; selectedCard = (int)i; }
			// The card ImGui's own first focus takes (a window's nav init), instead of the first tab of the top bar.
			if(i == 0) ImGui::SetItemDefaultFocus();
		}
		// The pad's focus: on the selected card when the grid takes it back (from the details, a tab, the search), on
		// the first one when that card isn't shown. The dpad then moves it with ImGui's navigation.
		int target = -1;
		auto pressed = [](ImGuiKey pad, ImGuiKey arrow) { return ImGui::IsKeyPressed(pad, true) || ImGui::IsKeyPressed(arrow, true); };
		const ImVec2 mouseMove = ImGui::GetIO().MouseDelta;
		const bool userMoved = mouseMove.x != 0.0f || mouseMove.y != 0.0f
			|| pressed(ImGuiKey_GamepadDpadRight, ImGuiKey_RightArrow) || pressed(ImGuiKey_GamepadDpadLeft, ImGuiKey_LeftArrow)
			|| pressed(ImGuiKey_GamepadDpadUp, ImGuiKey_UpArrow) || pressed(ImGuiKey_GamepadDpadDown, ImGuiKey_DownArrow);
		if(state.focusGrid && !modal && !shown.empty())
		{
			// While the scan still adds cards, the focus stays on the first in the grid's order (it landed on the
			// first card found, not the first sorted, seen 29-11-2026), until the user moves the pad or the mouse:
			// a first scan of a large library takes long, and the grid is usable meanwhile. Once it ends, the focus
			// goes on the selected card.
			// Asked again until the card has it: ImGui's nav init of the window can take the first frame.
			const int wanted = model.scanning ? 0 : (selectedCard >= 0 ? selectedCard : 0);
			if(model.scanning && userMoved) state.focusGrid = false;
			else if(!model.scanning && focusedCard == wanted) state.focusGrid = false;
			else target = wanted;
		}
		if(target >= 0)
		{
			ImGui::FocusWindow(grid);
			ImGui::SetFocusID(cardIds[target], grid);
			// Shown whenever there is a pad, not only once it was used: ImGui drops the pad's A while the nav cursor
			// is hidden (NavUpdate), so the first A on the gallery did nothing (30-11-2026, app_gallery 1b).
			ImGui::SetNavCursorVisible(model.padConnected || ImGui::GetCurrentContext()->NavInputSource == ImGuiInputSource_Gamepad);
			ImGui::ScrollToRect(grid, cardRects[target]);
			state.selectedPath = shown[target]->path;
			anySelected = true;
		}
		if(shown.empty())
		{
			// focusGrid stays asked for: the first card takes the focus once the scan or the search gives one.
			ImGui::SetCursorPos(ImVec2(EDGE * k, (SECTION_TOP + SIZE_CARD + SECTION_GAP) * k));
			ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
			ImGui::TextUnformatted(model.scanning ? "Looking for discs..." : state.search.empty() ? "Nothing here yet." : "No disc matches the search.");
			ImGui::PopStyleColor();
		}
		// Room under the last row, so the scroll reaches it.
		const int rows = ((int)shown.size() + columns - 1) / columns;
		ImGui::SetCursorPos(ImVec2(0.0f, (SECTION_TOP + SIZE_CARD + SECTION_GAP + rows * (CARD_HEIGHT + CARD_GAP_Y)) * k));
		ImGui::Dummy(ImVec2(1.0f, EDGE * k));
		ImGui::EndChild();
		if(!anySelected) state.selectedPath = shown.empty() ? std::string() : shown[0]->path;

		// The details of the selected card.
		ImGui::SameLine(0.0f, 0.0f);
		ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::SURFACE);
		ImGui::BeginChild("details", ImVec2(DETAILS_WIDTH * k, bodyH), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);
		ImGui::GetWindowDrawList()->AddLine(ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x, ImGui::GetWindowPos().y + bodyH), theme::LINE);
		const Disc* selected = nullptr;
		for(const Disc* d : shown) if(d->path == state.selectedPath) { selected = d; break; }
		drawDetails(app, state, model, selected, k, actions);
		ImGui::EndChild();
		ImGui::PopStyleColor();
		popPenPanels();

		const ImVec2 ha(view->WorkPos.x, view->WorkPos.y + view->WorkSize.y - HINT_BAR_HEIGHT * k);
		drawHints(app, model, (int)model.discs.size(), ha, ImVec2(ha.x + view->WorkSize.x, ha.y + HINT_BAR_HEIGHT * k), k);

		drawKeyboard(app, state, k);
		ImGui::End();
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(2);
		return actions;
	}

	static std::string fileName(const std::string& path)
	{
		const size_t cut = path.find_last_of("/\\");
		return cut == std::string::npos ? path : path.substr(cut + 1);
	}

	// What one step of the first screen says.
	struct SetupRow
	{
		const char* id;
		const char* icon;
		const char* title;
		std::string text;        // what it is while it isn't set, what was chosen once it is
		std::string detail;      // the path, or a warning
		bool done = false;
		bool warn = false;       // the detail is a warning, wrapped, not a path
	};

	// One step: its mark (a check once set), its texts and its button. True when the button was pressed.
	static bool drawSetupRow(App& app, const SetupRow& row, ImVec2 cursor, float width, bool last, float k)
	{
		ImGui::SetCursorPos(cursor);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const float h = SETUP_ROW * k;
		if(!last) dl->AddLine(ImVec2(at.x, at.y + h), ImVec2(at.x + width, at.y + h), theme::LINE);

		const char* mark = row.done && !row.warn ? ICON_CIRCLE_CHECK : row.warn ? ICON_TRIANGLE_EXCLAMATION : row.icon;
		const ImU32 markColour = row.warn ? theme::BAD : row.done ? theme::OK : theme::MUTED;
		const ImVec2 ms = app.fonts.ui->CalcTextSizeA(SIZE_BRAND * k, FLT_MAX, 0.0f, mark);
		dl->AddText(app.fonts.ui, SIZE_BRAND * k, ImVec2(at.x + SETUP_MARK_X * k - ms.x * 0.5f, at.y + (h - ms.y) * 0.5f), markColour, mark);

		const float buttonX = width - DETAILS_PAD * k - SETUP_BUTTON_WIDTH * k;
		const float textW = buttonX - SETUP_TEXT_X * k - DETAILS_PAD * k;
		const float tx = at.x + SETUP_TEXT_X * k;
		// With no third line the two others go down half its step, so the row stays centred on its button.
		const float down = row.detail.empty() ? (SETUP_ROW_DETAIL_Y - SETUP_ROW_TEXT_Y) * 0.5f * k : 0.0f;
		dl->AddText(app.fonts.uiBold, theme::FONT_SIZE * k, ImVec2(tx, at.y + SETUP_ROW_TITLE_Y * k + down), theme::TEXT, row.title);
		textAt(dl, app.fonts.ui, SIZE_CARD, k, ImVec2(tx, at.y + SETUP_ROW_TEXT_Y * k + down), theme::MUTED, row.text.c_str(), textW);
		if(row.warn)
			dl->AddText(app.fonts.ui, SIZE_SMALL * k, ImVec2(tx, at.y + SETUP_ROW_DETAIL_Y * k), theme::BAD, row.detail.c_str(), nullptr, textW);
		else if(!row.detail.empty())
			textAt(dl, app.fonts.mono, SIZE_SMALL, k, ImVec2(tx, at.y + SETUP_ROW_DETAIL_Y * k), theme::DIM, row.detail.c_str(), textW);

		ImGui::SetCursorPos(ImVec2(cursor.x + buttonX, cursor.y + (SETUP_ROW - SEARCH_HEIGHT) * 0.5f * k));
		return boxButton(row.id, row.done ? "Change..." : "Choose...", ImVec2(SETUP_BUTTON_WIDTH * k, SEARCH_HEIGHT * k),
			theme::RAISED, theme::TEXT, app.fonts.ui, SIZE_CARD, k);
	}

	SetupActions drawSetup(App& app, SetupState& state, const SetupModel& model, float k)
	{
		SetupActions actions;
		const bool bios = !model.biosPath.empty(), library = !model.folders.empty(), disc = !model.discPath.empty();
		const bool ready = bios && (library || disc);
		const ImGuiViewport* view = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(view->WorkPos);
		ImGui::SetNextWindowSize(view->WorkSize);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, theme::BG);
		ImGui::Begin("setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
			| ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
		if(ImGui::IsWindowAppearing()) state.target = -1;
		if(ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false))
			actions.settings = true;

		pushPenPanels();
		ImGui::BeginChild("top", ImVec2(0.0f, TOP_BAR_HEIGHT * k), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);
		{
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const ImVec2 o = ImGui::GetWindowPos();
			const float width = ImGui::GetWindowWidth(), cy = o.y + TOP_BAR_HEIGHT * k * 0.5f;
			dl->AddLine(ImVec2(o.x, o.y + TOP_BAR_HEIGHT * k - 1), ImVec2(o.x + width, o.y + TOP_BAR_HEIGHT * k - 1), theme::LINE);
			drawBrand(dl, app, o, cy, k);
			drawPadAndGear(dl, app, o, cy, width, model.padConnected, k, actions.settings);
		}
		ImGui::EndChild();

		// The steps, centred; the child scrolls in a window too low for them.
		const float bodyH = view->WorkSize.y - (TOP_BAR_HEIGHT + HINT_BAR_HEIGHT) * k;
		ImGui::SetCursorPos(ImVec2(0.0f, TOP_BAR_HEIGHT * k));
		ImGui::BeginChild("steps", ImVec2(0.0f, bodyH), ImGuiChildFlags_NavFlattened);
		ImGuiWindow* body = ImGui::GetCurrentWindow();
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const float width = std::min(SETUP_WIDTH * k, ImGui::GetWindowWidth() - 2 * EDGE * k);
		const float contentH = (SETUP_HEAD + 3 * SETUP_ROW + DETAILS_PAD + ACTION_HEIGHT) * k;
		const float left = (ImGui::GetWindowWidth() - width) * 0.5f;
		float y = std::max(SETUP_MIN_TOP * k, (bodyH - contentH) * 0.5f);

		ImGui::SetCursorPos(ImVec2(left, y));
		const ImVec2 head = ImGui::GetCursorScreenPos();
		dl->AddText(app.fonts.uiBold, SIZE_NAME * k, head, theme::TEXT, "Set up chevoz");
		textAt(dl, app.fonts.ui, SIZE_CARD, k, ImVec2(head.x, head.y + SETUP_SUBTITLE_Y * k), theme::MUTED,
			"chevoz runs your own BIOS and your own discs: it carries neither. Choose a BIOS, and a folder, a disc or both.", width);
		y += SETUP_HEAD * k;

		ImGui::SetCursorPos(ImVec2(left, y));
		const ImVec2 card = ImGui::GetCursorScreenPos(), cardEnd(card.x + width, card.y + 3 * SETUP_ROW * k);
		dl->AddRectFilled(card, cardEnd, theme::SURFACE, theme::ROUNDING * k);
		dl->AddRect(card, cardEnd, theme::LINE, theme::ROUNDING * k);

		// The focus goes to what is missing: the BIOS, then the games, then the button that leaves. Only when that
		// changes, so a player who moves away isn't pulled back; and asked again until the button has it, as the
		// gallery's grid does: ImGui's nav init of the window takes the first frame (app_setup fails without it).
		const int target = !bios ? SETUP_BIOS : !ready ? SETUP_GAMES : SETUP_GO;
		ImGuiID focusId = 0;
		auto focusHere = [&](int step) {
			if(target == state.target || target != step) return;
			if(ImGui::IsItemFocused()) state.target = target;
			else focusId = ImGui::GetItemID();
		};

		SetupRow row;
		row.id = "bios";
		row.icon = ICON_MICROCHIP;
		row.title = "BIOS";
		row.text = bios ? model.biosName : "The console's boot ROM, a 512 KB file.";
		if(bios && model.biosArea) row.text = std::string(areaName(model.biosArea)) + "  \xC2\xB7  " + row.text;
		row.warn = bios && !model.biosNote.empty();
		row.detail = row.warn ? model.biosNote : model.biosPath;
		row.done = bios;
		if(drawSetupRow(app, row, ImVec2(left, y), width, false, k)) actions.chooseBios = true;
		focusHere(SETUP_BIOS);
		y += SETUP_ROW * k;

		row = SetupRow();
		row.id = "folder";
		row.icon = ICON_FOLDER_OPEN;
		row.title = "Games folder";
		row.text = "A folder of your discs: chevoz shows them as a gallery.";
		if(library)
		{
			const std::string count = std::to_string(model.discsFound) + (model.discsFound == 1 ? " disc" : " discs");
			row.text = model.scanning ? "Looking for discs: " + count + " so far" : count + " found";
			row.detail = model.folders[0];
			if(model.folders.size() > 1) row.detail = std::to_string(model.folders.size()) + " folders, the first " + row.detail;
		}
		row.done = library;
		if(drawSetupRow(app, row, ImVec2(left, y), width, false, k)) actions.chooseFolder = true;
		focusHere(SETUP_GAMES);
		y += SETUP_ROW * k;

		row = SetupRow();
		row.id = "disc";
		row.icon = ICON_COMPACT_DISC;
		// With a folder chosen this step read as one more to do before going on (Sebas, 27-12-2026, #367).
		row.title = library && !disc ? "A single disc (optional)" : "A single disc";
		row.text = disc ? fileName(model.discPath) : "To play one without a folder: a .cue, .chd, .iso, .bin or .img.";
		row.detail = model.discPath;
		row.done = disc;
		if(drawSetupRow(app, row, ImVec2(left, y), width, true, k)) actions.chooseDisc = true;
		y += (SETUP_ROW + DETAILS_PAD) * k;

		// The way out: Start, to the library or else to the disc; with both, the disc has a button of its own. Until something is missing, a line that says what.
		ImGui::SetCursorPos(ImVec2(left, y));
		if(!ready)
		{
			const ImVec2 at = ImGui::GetCursorScreenPos();
			const char* missing = !bios && !library && !disc ? "Still to choose: a BIOS, and a games folder or a disc."
				: !bios ? "Still to choose: a BIOS." : "Still to choose: a games folder or a disc.";
			const ImVec2 ts = app.fonts.ui->CalcTextSizeA(SIZE_CARD * k, FLT_MAX, 0.0f, missing);
			dl->AddText(app.fonts.ui, SIZE_CARD * k, ImVec2(at.x + width - ts.x, at.y + (ACTION_HEIGHT * k - ts.y) * 0.5f), theme::DIM, missing);
			ImGui::Dummy(ImVec2(width, ACTION_HEIGHT * k));
		}
		else
		{
			const float w = library && disc ? (width - ACTION_GAP * k) * 0.5f : width;
			const ImVec2 size(w, ACTION_HEIGHT * k);
			if(library)
			{
				if(boxButton("library", ICON_PLAY "  Start", size, theme::ACCENT, theme::ON_ACCENT, app.fonts.uiBold, SIZE_VALUE, k))
					actions.openLibrary = true;
				focusHere(SETUP_GO);
			}
			if(disc)
			{
				if(library) ImGui::SameLine(0.0f, ACTION_GAP * k);
				if(boxButton("play", library ? ICON_COMPACT_DISC "  Play the disc" : ICON_PLAY "  Start", size, library ? theme::RAISED : theme::ACCENT,
					library ? theme::TEXT : theme::ON_ACCENT, app.fonts.uiBold, SIZE_VALUE, k))
					actions.playDisc = true;
				if(!library) focusHere(SETUP_GO);
			}
		}
		if(focusId)
		{
			ImGui::FocusWindow(body);
			ImGui::SetFocusID(focusId, body);
			ImGui::SetNavCursorVisible(model.padConnected);   // as the gallery's: the first A counts
		}
		ImGui::EndChild();

		popPenPanels();

		// The gallery's bottom bar, with the pad's buttons that do something here.
		ImDrawList* bar = ImGui::GetWindowDrawList();
		const ImVec2 ha(view->WorkPos.x, view->WorkPos.y + view->WorkSize.y - HINT_BAR_HEIGHT * k);
		const ImVec2 hb(ha.x + view->WorkSize.x, ha.y + HINT_BAR_HEIGHT * k);
		bar->AddRectFilled(ha, hb, theme::BG);
		bar->AddLine(ha, ImVec2(hb.x, ha.y), theme::LINE);
		if(model.padConnected)
		{
			const float cy = (ha.y + hb.y) * 0.5f;
			const float x = drawHint(bar, app, ha.x + EDGE * k, cy, k, "A", theme::OK, "Select");
			drawHint(bar, app, x, cy, k, ICON_BARS, theme::MUTED, "Settings");
		}
		ImGui::End();
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(2);
		return actions;
	}
}
}
