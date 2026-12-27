/**
 *    Name:         ui_heaps.cpp
 *    Description:  The "Heaps" panel (ui_heaps.h).
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     27-12-2026 (0.1.1: a paused machine gives its row once), 26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_heaps.h"

#include "debug/debugger.h"
#include "debug/symbols.h"
#include "machine/machine.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>

namespace saturn::app
{
	// The panel's first-use size at a scale of 1, in points, and a graph's height.
	constexpr int HEAPS_W = 520;
	constexpr int HEAPS_H = 560;
	constexpr int GRAPH_H = 48;
	// How often the interface asks: the reader gathers every frame on its own.
	constexpr auto HEAPS_ASK_EVERY = std::chrono::milliseconds(100);
	// Sound RAM's size (SCSP-ST-077-R2, 1.2: 4 Mbit).
	constexpr int64_t SOUND_RAM_BYTES = 0x80000;

	namespace
	{
		// The reader on the core's thread, which owns it: a row per frame.
		struct Reader : CoreThread::FrameWatch
		{
			std::unique_ptr<debug::HeapTracker> tracker;
			std::string elf, error;
			bool video = false;
			void frameEnded(int64_t frame) override
			{
				try { tracker->sample(frame, video); }
				catch(const debug::DebugError& e) { error = e.what(); }
			}
			bool readsChips() const override { return video; }
		};
	}

	std::vector<CallerUse> byCaller(const std::vector<debug::LiveBlock>& live)
	{
		std::map<std::pair<std::string, int>, CallerUse> sums;
		for(const debug::LiveBlock& b : live)
		{
			CallerUse& use = sums[{ b.caller, b.heap }];
			use.caller = b.caller;
			use.heap = b.heap;
			use.blocks++;
			use.bytes += b.size;
		}
		std::vector<CallerUse> out;
		for(auto& s : sums) out.push_back(std::move(s.second));
		std::stable_sort(out.begin(), out.end(), [](const CallerUse& a, const CallerUse& b) { return a.bytes > b.bytes; });
		return out;
	}

	bool askHeaps(CoreThread& core, HeapsPanelState& state)
	{
		if(state.asked.valid()) return false;
		state.answer = std::make_shared<HeapsAnswer>();
		state.watched = &core;
		state.askedAt = std::chrono::steady_clock::now();
		state.asked = core.call([&core, out = state.answer, elf = state.elfAsked, video = state.video](debug::Session& session)
		{
			std::shared_ptr<Reader> reader = std::dynamic_pointer_cast<Reader>(core.frameWatch());
			if(!reader || reader->elf != elf)
			{
				reader = std::make_shared<Reader>();
				reader->elf = elf;
				debug::HeapLayout layout;       // no heaps: the memories' graphs alone
				if(!elf.empty())
				{
					try { layout = debug::heapLayout(debug::Symbols(std::filesystem::u8path(elf))); }
					catch(const std::exception& e) { reader->error = e.what(); }
				}
				reader->tracker = std::make_unique<debug::HeapTracker>(std::move(layout));
				reader->tracker->watchSoundRam();
				core.setFrameWatch(reader);
				out->fresh = true;
			}
			reader->video = video;
			// Paused since the reader came, no frame has ended: the machine as it stands is its first row. Only then: the
			// rows handed over are forgotten, and a pause would give its frame again at every answer.
			if(out->fresh && !session.inFrame()) reader->frameEnded(machine::framesEmulated);
			out->rows = reader->tracker->frames();
			reader->tracker->forgetFrames();
			out->error = reader->error;
			if(!session.inFrame())
			{
				out->callers = byCaller(reader->tracker->live());
				out->read = true;
			}
		});
		return true;
	}

	bool takeHeaps(HeapsPanelState& state)
	{
		if(!state.asked.valid() || state.asked.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
		try
		{
			state.asked.get();
			HeapsAnswer& a = *state.answer;
			if(a.fresh)
			{
				state.rows.clear();
				state.callers.clear();
			}
			state.rows.insert(state.rows.end(), a.rows.begin(), a.rows.end());
			if(state.rows.size() > HEAPS_ROWS) state.rows.erase(state.rows.begin(), state.rows.end() - HEAPS_ROWS);
			if(a.read) state.callers = std::move(a.callers);
			state.error = a.error;
		}
		catch(const std::exception& e) { state.error = e.what(); }
		return true;
	}

	void closeHeaps(CoreThread* core, HeapsPanelState& state)
	{
		// A core that ended has dropped its reader by itself.
		if(core && core == state.watched)
			core->call([core](debug::Session&) { core->setFrameWatch(nullptr); });
		state.watched = nullptr;
		state.asked = {};
		state.rows.clear();
		state.callers.clear();
		state.error.clear();
	}

	// One graph over the rows that have the figure, with the newest one written on it.
	template<class Figure>
	static void graph(const char* label, const std::vector<debug::HeapTracker::Frame>& rows, float k, const std::string& text, Figure figure)
	{
		std::vector<float> plot;
		plot.reserve(rows.size());
		for(const auto& r : rows)
		{
			const int64_t v = figure(r);
			if(v >= 0) plot.push_back((float)v);
		}
		ImGui::Text("%s: %s", label, text.c_str());
		ImGui::PushID(label);
		ImGui::PlotLines("##graph", plot.data(), (int)plot.size(), 0, nullptr, 0.0f, FLT_MAX, ImVec2(-1.0f, GRAPH_H * k));
		ImGui::PopID();
	}

	void drawHeapsPanel(HeapsPanelState& state, CoreThread* core, float k, bool* open)
	{
		takeHeaps(state);
		ImGui::SetNextWindowSize(ImVec2(HEAPS_W * k, HEAPS_H * k), ImGuiCond_FirstUseEver);
		const bool shown = ImGui::Begin("Heaps", open, ImGuiWindowFlags_NoCollapse);
		if(!shown || !core)
		{
			if(shown) ImGui::TextUnformatted("No disc running.");
			ImGui::End();
			return;
		}
		if(std::chrono::steady_clock::now() - state.askedAt >= HEAPS_ASK_EVERY) askHeaps(*core, state);

		ImGui::SetNextItemWidth(-90.0f * k);
		ImGui::InputText("##elf", state.elf, sizeof state.elf);
		ImGui::SameLine();
		if(ImGui::Button("Read ELF")) state.elfAsked = state.elf;
		ImGui::Checkbox("Video memories, every frame (slows the game)", &state.video);
		if(!state.error.empty()) ImGui::TextWrapped("%s", state.error.c_str());

		if(!state.rows.empty())
		{
			const debug::HeapTracker::Frame& last = state.rows.back();
			ImGui::Text("Frame %lld", (long long)last.frame);
			bool any = false;
			for(int heap = 0; heap < debug::HEAPS; heap++)
			{
				if(!last.present[heap]) continue;
				any = true;
				char text[160];
				std::snprintf(text, sizeof text, "%llu used, %llu free (largest %llu), %u + %u blocks",
					(unsigned long long)last.used[heap], (unsigned long long)last.free[heap], (unsigned long long)last.largestFree[heap],
					last.usedBlocks[heap], last.freeBlocks[heap]);
				graph(debug::heapName(heap), state.rows, k, text, [heap](const debug::HeapTracker::Frame& r)
					{ return r.present[heap] ? (int64_t)r.used[heap] : -1; });
			}
			if(!any) ImGui::TextUnformatted(state.elfAsked.empty() ? "No ELF read: no heaps." : "No heap in memory.");
			if(last.soundRam >= 0)
				graph("Sound RAM written", state.rows, k, std::to_string(last.soundRam) + " of " + std::to_string(SOUND_RAM_BYTES),
					[](const debug::HeapTracker::Frame& r) { return r.soundRam; });
			static const char* const VIDEO[3] = { "VDP1 VRAM read", "VDP2 VRAM read", "Colour RAM read" };
			for(int m = 0; m < 3; m++)
				if(last.video[m] >= 0)
					graph(VIDEO[m], state.rows, k, std::to_string(last.video[m]),
						[m](const debug::HeapTracker::Frame& r) { return r.video[m]; });
		}

		if(!state.callers.empty() && ImGui::BeginTable("##callers", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
		{
			ImGui::TableSetupColumn("Asked by");
			ImGui::TableSetupColumn("Heap");
			ImGui::TableSetupColumn("Blocks");
			ImGui::TableSetupColumn("Bytes");
			ImGui::TableHeadersRow();
			for(const CallerUse& use : state.callers)
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(use.caller.empty() ? "(before the panel opened)" : use.caller.c_str());
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(debug::heapName(use.heap));
				ImGui::TableNextColumn();
				ImGui::Text("%u", use.blocks);
				ImGui::TableNextColumn();
				ImGui::Text("%llu", (unsigned long long)use.bytes);
			}
			ImGui::EndTable();
		}
		ImGui::End();
	}
}
