/**
 *    Name:         ui_video.cpp
 *    Description:  The development layer's video viewers of ui_video.h (#262), over a VideoView.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_video.h"
#include "app/ui_theme.h"
#include "app/icons.h"

#include <imgui.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <string>

namespace saturn
{
namespace app
{
	namespace
	{
		// The window's first-use size at a scale of 1, in points: the list, the canvas and a table's fields fit a
		// 1280x720 window under the menu bar.
		constexpr float VIDEO_W = 560;
		constexpr float VIDEO_H = 640;
		// The list's height and the canvas's largest at a scale of 1, in points.
		constexpr float LIST_H = 160;
		constexpr float CANVAS_MAX_H = 240;
		// The VRAM tab's occupancy bar, in points at a scale of 1.
		constexpr float BAR_H = 18;
		// The memories' sizes, as vramMap covers them: VDP1 VRAM 512 KB (ST-013-R3 1.2), VDP2 VRAM 512 KB and colour
		// RAM 4 KB (ST-058-R2 1.2), the SCU manual's Figure 1.3 areas.
		constexpr uint32_t MEMORY_BYTES[VIDEO_MEMORY_COUNT] = { 0x80000, 0x80000, 0x1000 };
		const char* const MEMORY_NAMES[VIDEO_MEMORY_COUNT] = { "VDP1 VRAM", "VDP2 VRAM", "Colour RAM" };
		const char* const TAB_NAMES[VIDEO_TAB_COUNT] = { "VDP1", "VDP2", "Cycles", "VRAM" };
		const char* const BANK_NAMES[4] = { "A0", "A1", "B0", "B1" };
		// The cycle registers' access code for no access (ST-058-R2 Table 3.5, p. 40).
		constexpr int CYCLE_NONE = 15;
		// The highlight: the chosen table's dots, the others' boxes, over the bank's ground.
		constexpr ImU32 DOT_COLOR = IM_COL32(0xFF, 0x00, 0xFF, 0xFF);
		constexpr ImU32 BOX_COLOR = IM_COL32(0x7E, 0x7B, 0x74, 0x60);
		// The occupancy bar's regions, one colour after another so two neighbours tell apart.
		const ImU32 REGION_COLORS[4] = { IM_COL32(0x7C, 0x93, 0xFF, 0xC0), IM_COL32(0x5F, 0xB8, 0x8A, 0xC0),
			IM_COL32(0xE0, 0xA4, 0x58, 0xC0), IM_COL32(0xC0, 0x7C, 0xD8, 0xC0) };

		const std::vector<debug::VramRegion>& regionsOf(const VideoView& view, int memory)
		{
			return memory == VIDEO_VDP2_VRAM ? view.vdp2Vram : memory == VIDEO_CRAM ? view.cram : view.vdp1Vram;
		}

		// A row's label and its value, in a two-column table.
		void field(const char* name, const char* format, ...) IM_FMTARGS(2);
		void field(const char* name, const char* format, ...)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::dark::DIM), "%s", name);
			ImGui::TableNextColumn();
			va_list args;
			va_start(args, format);
			ImGui::TextV(format, args);
			va_end(args);
		}

		void drawTableFields(const debug::Vdp1Table& t)
		{
			if(!ImGui::BeginTable("fields", 2, ImGuiTableFlags_SizingStretchProp)) return;
			field("table", "%d at %05X%s", t.index, (unsigned)t.address, t.skip ? ", skipped" : "");
			field("command", "%s, jump %s", t.command, t.jump);
			if(std::string(t.jump) == "assign" || std::string(t.jump) == "call")
				field("link", "%05X", (unsigned)t.link);
			field("vertices", "A %d,%d  B %d,%d  C %d,%d  D %d,%d", t.x[0], t.y[0], t.x[1], t.y[1], t.x[2], t.y[2], t.x[3], t.y[3]);
			field("CMDPMOD", "mode %d, calc %d%s%s%s%s%s%s%s, user clip %d", t.colorMode, t.colorCalculation,
				t.msbOn ? ", MSB on" : "", t.highSpeedShrink ? ", HSS" : "", t.preClippingOff ? ", no pre-clip" : "",
				t.mesh ? ", mesh" : "", t.endCodeOff ? ", ECD" : "", t.transparentOff ? ", SPD" : "",
				t.gouraud ? ", Gouraud" : "", t.userClipping);
			field("CMDCOLR", "%04X", (unsigned)t.color);
			if(t.characterWidth || t.characterHeight)
				field("character", "%05X, %d x %d, zoom point %d, dir %d", (unsigned)t.character, t.characterWidth,
					t.characterHeight, t.zoomPoint, t.direction);
			if(t.gouraud) field("Gouraud", "%05X", (unsigned)t.gouraud);
			field("time", "%.0f clocks from %.0f", t.cycles, t.start);
			if(t.left >= 0) field("dots", "%zu, box %d,%d to %d,%d", t.dots, t.left, t.top, t.right, t.bottom);
			else field("dots", "none");
			ImGui::EndTable();
		}

		// The bank, the tables' boxes, and the chosen table's dots; a click on a dot chooses the table that wrote it.
		void drawCanvas(VideoPanelState& state, float k)
		{
			const debug::Vdp1List& list = state.view.list;
			state.canvasScale = 0;
			if(list.bankWidth <= 0 || list.bankHeight <= 0) return;
			const float avail = ImGui::GetContentRegionAvail().x;
			const float scale = std::min(avail / static_cast<float>(list.bankWidth), CANVAS_MAX_H * k / static_cast<float>(list.bankHeight));
			if(scale <= 0) return;
			// A bank dot's corner on the screen.
			const ImVec2 origin = ImGui::GetCursorScreenPos();
			const auto at = [&origin, scale](int x, int y) { return ImVec2(origin.x + static_cast<float>(x) * scale, origin.y + static_cast<float>(y) * scale); };
			const ImVec2 size(static_cast<float>(list.bankWidth) * scale, static_cast<float>(list.bankHeight) * scale);
			ImGui::InvisibleButton("bank", size);
			ImDrawList* draw = ImGui::GetWindowDrawList();
			draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), theme::dark::BG);
			for(const auto& t : list.tables)
				if(t.left >= 0)
					draw->AddRect(at(t.left, t.top), at(t.right + 1, t.bottom + 1), BOX_COLOR);
			for(const DotRun& run : tableRuns(state.view, state.selected))
				draw->AddRectFilled(at(run.x0, run.y), at(run.x1 + 1, run.y + 1), DOT_COLOR);
			state.canvasX = origin.x;
			state.canvasY = origin.y;
			state.canvasScale = scale;
			if(ImGui::IsItemClicked(ImGuiMouseButton_Left))
			{
				const ImVec2 mouse = ImGui::GetIO().MousePos;
				const int found = tableAt(state.view, static_cast<int>((mouse.x - origin.x) / scale),
					static_cast<int>((mouse.y - origin.y) / scale));
				// A click where no table drew keeps the choice: the canvas is for finding a table by its dots.
				if(found >= 0) state.selected = found;
			}
		}

		void drawVdp1(VideoPanelState& state, ImFont* mono, float k)
		{
			const debug::Vdp1List& list = state.view.list;
			ImGui::Text("%zu tables, ended: %s", list.tables.size(), list.ended.c_str());
			if(list.ended == "end")
			{
				ImGui::SameLine();
				ImGui::Text("at %05X", (unsigned)list.end);
			}
			ImGui::Text("%.0f clocks, bank %d x %d, %d bits%s", list.cycles, list.bankWidth, list.bankHeight, list.bits,
				list.doubleInterlace ? ", double interlace" : "");

			const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
				ImGuiTableFlags_SizingStretchProp;
			if(ImGui::BeginTable("list", 6, flags, ImVec2(0, LIST_H * k)))
			{
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn("#");
				ImGui::TableSetupColumn("at");
				ImGui::TableSetupColumn("command");
				ImGui::TableSetupColumn("jump");
				ImGui::TableSetupColumn("CMDCOLR");
				ImGui::TableSetupColumn("dots");
				ImGui::TableHeadersRow();
				ImGui::PushFont(mono);
				ImGuiListClipper clipper;
				clipper.Begin(static_cast<int>(list.tables.size()));
				while(clipper.Step())
					for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
					{
						const debug::Vdp1Table& t = list.tables[static_cast<size_t>(i)];
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						char label[16];
						std::snprintf(label, sizeof(label), "%d", t.index);
						ImGui::PushID(i);
						if(ImGui::Selectable(label, state.selected == i, ImGuiSelectableFlags_SpanAllColumns))
							state.selected = i;
						ImGui::PopID();
						ImGui::TableNextColumn();
						ImGui::Text("%05X", (unsigned)t.address);
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(t.skip ? "(skipped)" : t.command);
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(t.jump);
						ImGui::TableNextColumn();
						ImGui::Text("%04X", (unsigned)t.color);
						ImGui::TableNextColumn();
						ImGui::Text("%zu", t.dots);
					}
				ImGui::PopFont();
				ImGui::EndTable();
			}

			drawCanvas(state, k);
			if(state.selected >= 0 && state.selected < static_cast<int>(list.tables.size()))
			{
				ImGui::PushFont(mono);
				drawTableFields(list.tables[static_cast<size_t>(state.selected)]);
				ImGui::PopFont();
			}
			else
				ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::dark::DIM), "Choose a table in the list or a dot in the bank.");
		}

		void drawVdp2(const VideoView& view, ImFont* mono)
		{
			const debug::Vdp2State& v = view.vdp2;
			ImGui::Text("display %s, back screen %d %d %d", v.displayOff ? "off" : "on", v.back[0], v.back[1], v.back[2]);
			const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp |
				ImGuiTableFlags_ScrollX;
			if(!ImGui::BeginTable("screens", 9, flags)) return;
			ImGui::TableSetupColumn("screen");
			ImGui::TableSetupColumn("drawn");
			ImGui::TableSetupColumn("form");
			ImGui::TableSetupColumn("colours");
			ImGui::TableSetupColumn("maps");
			ImGui::TableSetupColumn("priority");
			ImGui::TableSetupColumn("colour calc");
			ImGui::TableSetupColumn("scroll");
			ImGui::TableSetupColumn("zoom");
			ImGui::TableHeadersRow();
			ImGui::PushFont(mono);
			for(const auto& s : v.screens)
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(s.name.c_str());
				ImGui::TableNextColumn();
				if(s.drawn) ImGui::TextUnformatted("yes");
				else ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::dark::BAD), "left out");
				ImGui::TableNextColumn();
				if(s.bitmap) ImGui::Text("bitmap %d x %d at %05X", s.bitmapWidth, s.bitmapHeight, (unsigned)s.bitmapAddress);
				else ImGui::Text("cells %d x %d, %d-word names", s.cellDots, s.cellDots, s.nameWords);
				ImGui::TableNextColumn();
				ImGui::Text("%d", s.colors);
				ImGui::TableNextColumn();
				if(s.bitmap) ImGui::TextUnformatted("-");
				else
				{
					// The planes' starts, each once: a screen with its four planes on one page shows one address.
					std::vector<uint32_t> starts = s.planeAddresses;
					std::sort(starts.begin(), starts.end());
					starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
					std::string text = std::to_string(s.planeWidth) + "x" + std::to_string(s.planeHeight) + " pages:";
					for(uint32_t a : starts)
					{
						char hex[12];
						std::snprintf(hex, sizeof(hex), " %05X", (unsigned)a);
						text += hex;
					}
					ImGui::TextUnformatted(text.c_str());
				}
				ImGui::TableNextColumn();
				ImGui::Text("%d", s.priority);
				ImGui::TableNextColumn();
				if(s.colorCalculation) ImGui::Text("ratio %d", s.ratio);
				else ImGui::TextUnformatted("-");
				ImGui::TableNextColumn();
				ImGui::Text("%.2f, %.2f", s.scrollX, s.scrollY);
				ImGui::TableNextColumn();
				ImGui::Text("%.3f, %.3f", s.zoomX, s.zoomY);
			}
			ImGui::PopFont();
			ImGui::EndTable();
		}

		void drawCycles(const VideoView& view, ImFont* mono)
		{
			const debug::Vdp2Cycles& c = view.vdp2.cycles;
			ImGui::Text("RAMCTL %04X: VRAM-A %s, VRAM-B %s", (unsigned)c.ramctl, c.splitA ? "split" : "one bank",
				c.splitB ? "split" : "one bank");
			const int timings = std::clamp(c.timings, 1, 8);
			if(ImGui::BeginTable("cycles", timings + 1, ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchSame))
			{
				ImGui::TableSetupColumn("bank");
				for(int t = 0; t < timings; t++)
				{
					char name[8];
					std::snprintf(name, sizeof(name), "T%d", t);
					ImGui::TableSetupColumn(name);
				}
				ImGui::TableHeadersRow();
				for(int b = 0; b < 4; b++)
				{
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(BANK_NAMES[b]);
					for(int t = 0; t < timings; t++)
					{
						ImGui::TableNextColumn();
						const int value = c.value[static_cast<size_t>(b)][static_cast<size_t>(t)];
						const int obeyed = c.obeyed[static_cast<size_t>(b)][static_cast<size_t>(t)];
						// What the VDP2 does in the slot; a register value it doesn't obey (a bank not split, a bank a
						// rotation screen takes, T4-T7 in hi-res) shows in the bad colour, with what was written.
						if(value == obeyed) ImGui::TextUnformatted(obeyed == CYCLE_NONE ? "-" : debug::cycleName(obeyed));
						else ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::dark::BAD), "%s (%X ignored)",
							obeyed == CYCLE_NONE ? "-" : debug::cycleName(obeyed), value);
						if(ImGui::IsItemHovered())
							ImGui::SetTooltip("%s %s T%d: written %X (%s), obeyed %X", BANK_NAMES[b], t < 4 ? "L" : "U", t, value,
								debug::cycleName(value), obeyed);
					}
				}
				ImGui::EndTable();
			}
			ImGui::PushFont(mono);
			ImGui::Text("CYCA0 %04X %04X  CYCA1 %04X %04X  CYCB0 %04X %04X  CYCB1 %04X %04X",
				c.registers[0], c.registers[1], c.registers[2], c.registers[3], c.registers[4], c.registers[5],
				c.registers[6], c.registers[7]);
			ImGui::PopFont();
			if(c.faults.empty())
				ImGui::TextUnformatted("Every screen gets the reads it needs.");
			for(const std::string& fault : c.faults)
				ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::dark::BAD), "%s", fault.c_str());
		}

		void drawVram(VideoPanelState& state, ImFont* mono, float k)
		{
			for(int m = 0; m < VIDEO_MEMORY_COUNT; m++)
			{
				if(m) ImGui::SameLine();
				if(ImGui::RadioButton(MEMORY_NAMES[m], state.memory == m)) state.memory = m;
			}
			const int memory = std::clamp(state.memory, 0, VIDEO_MEMORY_COUNT - 1);
			const std::vector<debug::VramRegion>& regions = regionsOf(state.view, memory);
			const uint32_t bytes = memoryBytes(memory);

			// The memory as a bar, the regions on it.
			const ImVec2 origin = ImGui::GetCursorScreenPos();
			const float width = ImGui::GetContentRegionAvail().x;
			const float height = BAR_H * k;
			ImGui::Dummy(ImVec2(width, height));
			ImDrawList* draw = ImGui::GetWindowDrawList();
			draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), theme::dark::RAISED);
			uint64_t used = 0;
			for(size_t i = 0; i < regions.size(); i++)
			{
				const debug::VramRegion& r = regions[i];
				const float x0 = origin.x + width * static_cast<float>(r.start) / static_cast<float>(bytes);
				const float x1 = origin.x + width * static_cast<float>(std::min(r.end, bytes)) / static_cast<float>(bytes);
				// A region narrower than a point still shows, a point wide.
				draw->AddRectFilled(ImVec2(x0, origin.y), ImVec2(std::max(x1, x0 + 1.0f), origin.y + height), REGION_COLORS[i % 4]);
				used += r.end > r.start ? r.end - r.start : 0;
			}
			ImGui::Text("%zu regions, %llu of %u bytes (ranges two readers share count twice)", regions.size(),
				(unsigned long long)used, (unsigned)bytes);

			const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
				ImGuiTableFlags_SizingStretchProp;
			if(!ImGui::BeginTable("regions", 4, flags)) return;
			ImGui::TableSetupScrollFreeze(0, 1);
			ImGui::TableSetupColumn("start");
			ImGui::TableSetupColumn("end");
			ImGui::TableSetupColumn("bytes");
			ImGui::TableSetupColumn("what");
			ImGui::TableHeadersRow();
			ImGui::PushFont(mono);
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(regions.size()));
			while(clipper.Step())
				for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
				{
					const debug::VramRegion& r = regions[static_cast<size_t>(i)];
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::Text("%05X", (unsigned)r.start);
					ImGui::TableNextColumn();
					ImGui::Text("%05X", (unsigned)r.end);
					ImGui::TableNextColumn();
					ImGui::Text("%u", (unsigned)(r.end - r.start));
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(r.what.c_str());
				}
			ImGui::PopFont();
			ImGui::EndTable();
		}
	}

	std::vector<DotRun> tableRuns(const VideoView& view, int index)
	{
		std::vector<DotRun> runs;
		const int width = view.list.bankWidth;
		if(index < 0 || static_cast<size_t>(index) >= view.dots.size() || width <= 0) return runs;
		// The dots in the order the table wrote them, a dot again where its lines cross: sorted and each once, the
		// runs are the stretches of neighbours on one row.
		std::vector<uint32_t> dots = view.dots[static_cast<size_t>(index)];
		std::sort(dots.begin(), dots.end());
		dots.erase(std::unique(dots.begin(), dots.end()), dots.end());
		const uint32_t w = static_cast<uint32_t>(width);
		for(size_t i = 0; i < dots.size();)
		{
			size_t j = i;
			while(j + 1 < dots.size() && dots[j + 1] == dots[j] + 1 && dots[j + 1] % w != 0) j++;
			runs.push_back({ static_cast<int>(dots[i] / w), static_cast<int>(dots[i] % w), static_cast<int>(dots[j] % w) });
			i = j + 1;
		}
		return runs;
	}

	int tableAt(const VideoView& view, int x, int y)
	{
		const int width = view.list.bankWidth;
		if(width <= 0 || x < 0 || y < 0 || x >= width || y >= view.list.bankHeight) return -1;
		const uint32_t dot = static_cast<uint32_t>(y) * static_cast<uint32_t>(width) + static_cast<uint32_t>(x);
		// The last table to write the dot is the one on top: the walk draws in the list's order.
		for(size_t i = std::min(view.list.tables.size(), view.dots.size()); i-- > 0;)
		{
			const debug::Vdp1Table& t = view.list.tables[i];
			if(t.left < 0 || x < t.left || x > t.right || y < t.top || y > t.bottom) continue;
			const std::vector<uint32_t>& dots = view.dots[i];
			if(std::find(dots.begin(), dots.end(), dot) != dots.end()) return static_cast<int>(i);
		}
		return -1;
	}

	uint32_t memoryBytes(int memory)
	{
		return memory >= 0 && memory < VIDEO_MEMORY_COUNT ? MEMORY_BYTES[memory] : 0;
	}

	bool drawVideoPanels(VideoPanelState& state, ImFont* mono, float k, bool* open, bool canRead)
	{
		ImGui::SetNextWindowSize(ImVec2(VIDEO_W * k, VIDEO_H * k), ImGuiCond_FirstUseEver);
		bool asked = false;
		if(!ImGui::Begin("Video", open, ImGuiWindowFlags_NoCollapse))
		{
			ImGui::End();
			return false;
		}
		const ImVec4 dim = ImGui::ColorConvertU32ToFloat4(theme::dark::DIM);

		ImGui::BeginDisabled(!canRead);
		if(ImGui::Button(ICON_ROTATE "  Read")) asked = true;
		ImGui::EndDisabled();
		ImGui::SameLine();
		if(!state.haveView) ImGui::TextColored(dim, "%s", canRead ? "Not read yet." : "No disc running.");
		else ImGui::TextColored(dim, "read at frame %lld", (long long)state.view.frame);

		if(state.haveView && !state.view.error.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, theme::dark::BAD);
			ImGui::TextWrapped("%s", state.view.error.c_str());
			ImGui::PopStyleColor();
		}

		if(ImGui::BeginTabBar("video"))
		{
			for(int tab = 0; tab < VIDEO_TAB_COUNT; tab++)
			{
				const ImGuiTabItemFlags flags = state.tabAsked == tab ? ImGuiTabItemFlags_SetSelected : 0;
				if(!ImGui::BeginTabItem(TAB_NAMES[tab], nullptr, flags)) continue;
				state.tab = tab;
				if(state.haveView && state.view.error.empty())
				{
					if(tab == VIDEO_TAB_VDP1) drawVdp1(state, mono, k);
					else if(tab == VIDEO_TAB_VDP2) drawVdp2(state.view, mono);
					else if(tab == VIDEO_TAB_CYCLES) drawCycles(state.view, mono);
					else drawVram(state, mono, k);
				}
				ImGui::EndTabItem();
			}
			ImGui::EndTabBar();
		}
		state.tabAsked = -1;
		ImGui::End();
		return asked;
	}
}
}
