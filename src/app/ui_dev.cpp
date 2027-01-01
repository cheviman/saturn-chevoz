/**
 *    Name:         ui_dev.cpp
 *    Description:  chevoz's development layer (#88's start of #92): the "Development" menu, the "Machine" panel and
 *                  the video viewers (#262, ui_video.h), built only with CHEVOZ_DEV_LAYER, drawn on top of the user layer.
 *    Version:      0.1.3
 *    Created:      29-11-2026
 *    Modified:     01-01-2027 (0.1.3: the log's boxes wrap and its lines show from the start, #92), 22-12-2026 (#137: the set up screen), 21-12-2026 (0.1.1: the video viewers, read on the core's thread between two frames, #262), 03-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_dev.h"
#include "app/ui_theme.h"
#include "app/icons.h"
#include "app/ui_video.h"
#include "app/ui_debug.h"
#include "app/ui_heaps.h"
#include "debug/log_stream.h"
#include "debug/log_taps.h"

#include <imgui.h>
#include <deque>
#include <vector>

namespace saturn
{
namespace app
{
	// The rate plot's history: 240 frames is four seconds at 60 fps, enough to see a stall and a recovery.
	constexpr int RATE_HISTORY = 240;
	// The plot's upper bound: a little above NTSC's 59.83 Hz field rate, so a healthy run sits near the top.
	constexpr float RATE_PLOT_MAX = 70.0f;
	// The "Machine" panel's first-use size at a scale of 1 (a 1280x720 window), in points.
	constexpr int MACHINE_W = 300;
	constexpr int MACHINE_H = 280;
	// The "Log" panel's first-use size at a scale of 1, at the window's bottom left.
	constexpr int LOG_W = 620;
	constexpr int LOG_H = 330;
	// The rate plot's height at a scale of 1, in points.
	constexpr int PLOT_H = 48;

	static void drawMachine(App& app, float k, bool open);
	static void drawVideo(App& app, float k);
	static void drawLog(App& app, float k);

	// The video viewers' window and what it shows (#262): one machine, one window.
	static bool videoVisible = false;
	static VideoPanelState videoPanel;
	// The frame count the last read was asked at, so a paused run is read again once a step has moved it.
	static int64_t videoAskedAt = -1;

	bool& videoViewersShown() { return videoVisible; }

	// The "Debugger" panel (#92) and what it shows.
	static bool debuggerVisible = false;
	static DebugPanelState debugPanel;
	// The "Heaps" panel (#263) and what it shows.
	static bool heapsVisible = false;
	static HeapsPanelState heapsPanel;

	void drawDevLayer(App& app)
	{
		// The panels' size follows the display's content scale, like the fonts (ui_theme.h).
		const float k = ImGui::GetFontSize() / theme::FONT_SIZE;
		drawVideo(app, k);
		CoreThread* running = app.core && app.core->started() && !app.core->finished() ? app.core : nullptr;
		// Closed, or the layer hidden: the heaps' reader comes off the machine.
		if((!app.devVisible || !heapsVisible) && heapsPanel.watched) closeHeaps(running, heapsPanel);
		if(!app.devVisible)
			return;

		const float w = MACHINE_W * k;
		const float h = MACHINE_H * k;

		// The first-use size, not a constraint: it applies once and the window keeps the user's size after.
		ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
		// The development layer is the design's dark family over the user layer's light one (ui_theme.h).
		theme::pushDark();
		const bool open = ImGui::Begin("Machine", &app.devVisible, ImGuiWindowFlags_NoCollapse);
		drawMachine(app, k, open);
		ImGui::End();
		theme::popDark();
		drawLog(app, k);
		if(heapsVisible)
		{
			theme::pushDark();
			drawHeapsPanel(heapsPanel, running, k, &heapsVisible);
			theme::popDark();
		}
		if(debuggerVisible)
		{
			theme::pushDark();
			drawDebugPanel(debugPanel, app.core && app.core->started() && !app.core->finished() ? app.core : nullptr,
				app.fonts.mono, k, &debuggerVisible);
			theme::popDark();
		}
	}

	// The next box goes beside the last one if it fits in the window, or on a new row: the sources are more than a row holds.
	static void sameLineIfFits(const char* label)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const float box = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize(label).x;
		const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
		if(ImGui::GetItemRectMax().x + style.ItemSpacing.x + box <= right) ImGui::SameLine();
	}

	// The run's one log (#92): the lines of the log file, filtered by level and source.
	static void drawLog(App& app, float k)
	{
		static std::deque<LogLine> lines;
		static bool hidden[std::size(LOG_SOURCES)] = {};
		static bool errorsOnly = false;
		static int chip = 0;                    // 0 any, else LOG_CHIPS' index and one
		static int frames[2] = { 0, 0 };        // first and last; 0: any
		for(LogLine& line : app.log.linesAfter(lines.empty() ? 0 : lines.back().number))
			lines.push_back(std::move(line));
		while(lines.size() > LOG_KEPT) lines.pop_front();

		ImGui::SetNextWindowPos(ImVec2(0, ImGui::GetIO().DisplaySize.y - LOG_H * k), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize(ImVec2(LOG_W * k, LOG_H * k), ImGuiCond_FirstUseEver);
		theme::pushDark();
		if(ImGui::Begin("Log", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoFocusOnAppearing))
		{
			ImGui::Checkbox("Errors only", &errorsOnly);
			for(size_t i = 0; i < std::size(LOG_SOURCES); i++)
			{
				bool shown = !hidden[i];
				sameLineIfFits(LOG_SOURCES[i]);
				if(ImGui::Checkbox(LOG_SOURCES[i], &shown)) hidden[i] = !shown;
			}
			// The sources that are off until asked for (debug/log_taps.h): a box on writes them from here on.
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Record");
			for(const char* tap : debug::LOG_TAPS)
			{
				bool on = debug::logTap(tap);
				ImGui::SameLine();
				ImGui::PushID("record");
				if(ImGui::Checkbox(tap, &on)) debug::setLogTap(tap, on);
				ImGui::PopID();
			}
			// By chip and by frames (debug::LogFilter).
			ImGui::SetNextItemWidth(110 * k);
			std::string chips("any chip", 9);
			for(const char* name : debug::LOG_CHIPS) chips.append(name).push_back('\0');
			ImGui::Combo("##chip", &chip, chips.c_str());
			ImGui::SameLine();
			ImGui::SetNextItemWidth(160 * k);
			ImGui::InputInt2("frames (0: any)", frames);
			debug::LogFilter filter;
			if(chip > 0) filter.chip = debug::LOG_CHIPS[chip - 1];
			if(frames[0] > 0) filter.from = frames[0];
			if(frames[1] > 0) filter.to = frames[1];
			ImGui::BeginChild("lines", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
			ImGui::PushFont(app.fonts.mono);
			const bool atEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY();
			for(const LogLine& line : lines)
			{
				if((errorsOnly && line.level != LogLevel::ERROR) || !filter.passes(line)) continue;
				bool skip = false;
				for(size_t i = 0; i < std::size(LOG_SOURCES); i++)
					if(hidden[i] && line.source == LOG_SOURCES[i]) skip = true;
				if(skip) continue;
				if(line.level == LogLevel::ERROR) ImGui::PushStyleColor(ImGuiCol_Text, theme::dark::BAD);
				ImGui::TextUnformatted(line.text.c_str());
				if(line.level == LogLevel::ERROR) ImGui::PopStyleColor();
			}
			if(atEnd) ImGui::SetScrollHereY(1.0f);
			ImGui::PopFont();
			ImGui::EndChild();
		}
		ImGui::End();
		theme::popDark();
	}

	// The viewers read the machine on the core's thread between two frames (CoreThread::requestVideo): the interface
	// never touches the machine. Paused, they follow the frame: a step reads again. Running, they read on Read, as a
	// read stops the run for a moment (a save state and a load).
	static void drawVideo(App& app, float k)
	{
		if(!videoVisible)
			return;
		CoreThread* core = app.core && app.core->started() && !app.core->finished() ? app.core : nullptr;
		if(core)
		{
			if(core->takeVideo(videoPanel.view))
				videoPanel.haveView = true;
			if(core->paused() && !core->videoBusy() && core->frameCount() != videoAskedAt)
			{
				videoAskedAt = core->frameCount();
				core->requestVideo();
			}
		}
		theme::pushDark();
		const bool asked = drawVideoPanels(videoPanel, app.fonts.mono, k, &videoVisible, core != nullptr);
		theme::popDark();
		if(asked && core && !core->videoBusy())
		{
			videoAskedAt = core->frameCount();
			core->requestVideo();
		}
	}

	static void drawMachine(App& app, float k, bool open)
	{
		if(!open) return;
		const ImVec4 dim = ImGui::ColorConvertU32ToFloat4(theme::dark::DIM);

		if(!(app.core && app.core->started()))
		{
			ImGui::TextColored(dim, "No disc running.");
			return;
		}

		// The run controls: pause/run, and step (only while paused).
		{
			const bool paused = app.core->paused();
			if(ImGui::Button(paused ? ICON_PLAY "  Run" : ICON_PAUSE "  Pause"))
				app.core->setPaused(!paused);
			ImGui::SameLine();
			ImGui::BeginDisabled(!paused);
			if(ImGui::Button(ICON_FORWARD_STEP "  Frame"))
				app.core->stepFrame();
			ImGui::EndDisabled();
		}

		if(ImGui::Button("Debugger")) debuggerVisible = !debuggerVisible;
		ImGui::SameLine();
		if(ImGui::Button("Heaps")) heapsVisible = !heapsVisible;

		// The VDP2's layers (#92): a box off takes that screen out of the picture; the machine runs the same.
		{
			static const char* const LABELS[CoreThread::LAYER_COUNT] = { "NBG0", "NBG1", "NBG2", "NBG3", "RBG0", "Sprites" };
			unsigned off = app.core->layersOff();
			for(int i = 0; i < CoreThread::LAYER_COUNT; i++)
			{
				bool shown = !(off >> i & 1);
				if(i % 3) ImGui::SameLine();
				if(ImGui::Checkbox(LABELS[i], &shown)) app.core->setLayersOff(off ^= 1u << i);
			}
			// The VDP1's (#92): a box off redraws its list without that, for the screen only.
			static const char* const VDP1[] = { "Textures", "Gouraud", "Mesh", "Half transparency" };
			unsigned without = app.core->vdp1Off();
			for(int i = 0; i < 4; i++)
			{
				bool shown = !(without >> i & 1);
				if(i % 2) ImGui::SameLine();
				if(ImGui::Checkbox(VDP1[i], &shown)) app.core->setVdp1Off(without ^= 1u << i);
			}
		}

		ImGui::Spacing();

		// The machine's state, in the mono font: frame numbers, addresses, product numbers.
		ImGui::PushFont(app.fonts.mono);
		ImGui::BeginTable("stats", 2, ImGuiTableFlags_SizingStretchProp);
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextColored(dim, "frame");
		ImGui::TableNextColumn();
		ImGui::Text("%lld", (long long)app.core->frameCount());
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextColored(dim, "rate");
		ImGui::TableNextColumn();
		ImGui::Text("%.2f fps", app.core->rate());
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextColored(dim, "audio lead");
		ImGui::TableNextColumn();
		if(app.core->audioLeadMs() < 0.0)
			ImGui::TextUnformatted("-");
		else
			ImGui::Text("%.1f ms, %lld dry", app.core->audioLeadMs(), (long long)app.core->audioDryCount());
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextColored(dim, "disc");
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(app.core->discTitle().c_str());
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextColored(dim, "product");
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(app.core->discProduct().c_str());
		ImGui::EndTable();
		ImGui::PopFont();

		ImGui::Spacing();

		// The rate over the last four seconds: one sample per ImGui frame, the run's fps() at that moment.
		static std::deque<float> history;
		history.push_back((float)app.core->rate());
		while((int)history.size() > RATE_HISTORY)
			history.pop_front();
		std::vector<float> plot(history.begin(), history.end());
		ImGui::PlotLines("##rate", plot.data(), (int)plot.size(), 0, nullptr, 0.0f, RATE_PLOT_MAX,
			ImVec2(0, PLOT_H * k));

		// A compose error or other self-stop: the reason the run ended, in the bad colour.
		if(!app.core->failure().empty())
		{
			ImGui::Spacing();
			ImGui::PushStyleColor(ImGuiCol_Text, theme::dark::BAD);
			ImGui::TextWrapped("%s", app.core->failure().c_str());
			ImGui::PopStyleColor();
		}
	}
}
}
