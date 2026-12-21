/**
 *    Name:         ui_dev.cpp
 *    Description:  chevoz's development layer (#88's start of #92): the "Development" menu, the "Machine" panel and
 *                  the video viewers (#262, ui_video.h), built only with CHEVOZ_DEV_LAYER, drawn on top of the user layer.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     21-12-2026 (0.1.1: the video viewers, read on the core's thread between two frames, #262), 03-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_dev.h"
#include "app/ui_theme.h"
#include "app/icons.h"
#include "app/ui_video.h"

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
	constexpr int MACHINE_H = 220;
	// The rate plot's height at a scale of 1, in points.
	constexpr int PLOT_H = 48;

	static void drawMachine(App& app, float k, bool open);
	static void drawVideo(App& app, float k);

	// The video viewers' window and what it shows (#262): one machine, one window.
	static bool videoVisible = false;
	static VideoPanelState videoPanel;
	// The frame count the last read was asked at, so a paused run is read again once a step has moved it.
	static int64_t videoAskedAt = -1;

	void drawDevMenu(App& app)
	{
		if(ImGui::BeginMenu("Development"))
		{
			ImGui::MenuItem(ICON_BUG "  Development panels", "F12", &app.devVisible);
			ImGui::MenuItem(ICON_LAYER_GROUP "  Video viewers", nullptr, &videoVisible);
			ImGui::EndMenu();
		}
	}

	void drawDevLayer(App& app)
	{
		// The panels' size follows the display's content scale, like the fonts (ui_theme.h).
		const float k = ImGui::GetFontSize() / theme::FONT_SIZE;
		drawVideo(app, k);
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
