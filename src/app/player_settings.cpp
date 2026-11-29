/**
 *    Name:         player_settings.cpp
 *    Description:  The player's settings by name: settings.ini's keys into the application, and the pause
 *                  guide's Settings tab rows that read and write them (#264).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/player_settings.h"
#include "app/ui_theme.h"
#include "app/icons.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace saturn
{
namespace app
{
	// The slider's share of a setting row's width: the left keeps the label and its help, the slider gets the
	// rest of the row.
	constexpr float INT_SLIDER_SHARE = 0.35f;

	void applySettings(App& app)
	{
		const Settings& s = app.settings;

		// Video.
		app.present.integerScale = s.getBool(KEY_INTEGER_SCALE, false);
		app.present.linearFilter = s.get(KEY_FILTER, "nearest") == "linear";
		app.present.vsync = s.getBool(KEY_VSYNC, true);
		const std::string aspect = s.get(KEY_ASPECT, "tv");
		app.present.aspect = aspect == "square" ? ASPECT_SQUARE : (aspect == "stretch" ? ASPECT_STRETCH : ASPECT_TV);
		const int windowScale = std::clamp(s.getInt(KEY_WINDOW_SCALE, 0), 0, WINDOW_SCALE_MAX);
		if(windowScale != app.present.windowScale)
		{
			app.present.windowScale = windowScale;
			app.requests.applyWindowSize = true;
		}
		const std::string gpu = s.get(KEY_GPU_BACKEND, "auto");
		app.present.gpuBackend = (gpu == "auto") ? "" : gpu;
		const bool fullscreen = s.getBool(KEY_FULLSCREEN, false);
		if(fullscreen != app.present.fullscreen)
		{
			// The main loop changes present.fullscreen once the window really changed.
			app.requests.toggleFullscreen = true;
		}

		// Audio.
		const std::string device = s.get(KEY_AUDIO_DEVICE, "");
		const int volume = std::clamp(s.getInt(KEY_VOLUME, VOLUME_MAX), 0, VOLUME_MAX);
		const int latency = std::clamp(s.getInt(KEY_LATENCY, 3), LATENCY_MIN, LATENCY_MAX);
		if(device != app.audio.device || volume != app.audio.volume || latency != app.audio.latencyFrames)
		{
			app.audio.device = device;
			app.audio.volume = volume;
			app.audio.latencyFrames = latency;
			app.requests.reopenAudio = true;
		}

		// The BIOS, when none was given on the command line.
		if(app.biosPath.empty()) app.biosPath = s.get(KEY_BIOS, "");
	}

	// The row's left side as #261's settings rows drew it: the label and its help, with a "game" tag when
	// the game's section overrides the key.
	static void rowStart(App& app, const char* key, const char* label, const char* help)
	{
		ImGui::BeginGroup();
		ImGui::TextUnformatted(label);
		if(app.settings.gameOverrides(key))
		{
			ImGui::SameLine();
			ImGui::PushStyleColor(ImGuiCol_Text, theme::ACCENT);
			ImGui::TextUnformatted("game");
			ImGui::PopStyleColor();
		}
		ImGui::PushStyleColor(ImGuiCol_Text, theme::DIM);
		ImGui::TextUnformatted(help);
		ImGui::PopStyleColor();
		ImGui::EndGroup();
	}

	// Writes the value to the game's or the global section, reapplies it, and asks for the file to be saved.
	static void changed(App& app, const char* key, const std::string& value)
	{
		app.settings.set(key, value, app.settingsForGame);
		applySettings(app);
		app.requests.saveSettings = true;
	}

	// "Use global": takes the game's own value away so the global one shows through again.
	static void useGlobal(App& app, const char* key)
	{
		if(!app.settingsForGame || !app.settings.gameOverrides(key)) return;
		ImGui::SameLine();
		if(ImGui::SmallButton("Use global"))
		{
			app.settings.clearForGame(key);
			applySettings(app);
			app.requests.saveSettings = true;
		}
	}

	void settingBool(App& app, const char* key, bool fallback, const char* label, const char* help, float width)
	{
		ImGui::PushID(key);
		const float x = ImGui::GetCursorPosX();
		rowStart(app, key, label, help);
		bool value = app.settings.getBool(key, fallback);
		useGlobal(app, key);
		ImGui::SameLine(x + width - ImGui::GetFrameHeight());
		if(ImGui::Checkbox("##on", &value))
			changed(app, key, value ? "true" : "false");
		ImGui::PopID();
	}

	void settingChoice(App& app, const char* key, const char* fallback, const char* const* values, const char* const* names,
		int count, const char* label, const char* help, float width)
	{
		ImGui::PushID(key);
		const float x = ImGui::GetCursorPosX();
		rowStart(app, key, label, help);
		const std::string current = app.settings.get(key, fallback);
		useGlobal(app, key);

		// The buttons right-aligned: the sum of each button's text and its frame padding, with the item spacing
		// between them.
		const ImGuiStyle& style = ImGui::GetStyle();
		float total = 0.0f;
		for(int i = 0; i < count; i++)
		{
			total += ImGui::CalcTextSize(names[i]).x + 2.0f * style.FramePadding.x;
			if(i < count - 1) total += style.ItemSpacing.x;
		}
		ImGui::SameLine(x + width - total);
		for(int i = 0; i < count; i++)
		{
			ImGui::PushID(i);
			if(i > 0) ImGui::SameLine();
			const bool selected = current == values[i];
			if(selected)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::ACCENT);
				ImGui::PushStyleColor(ImGuiCol_Text, theme::ON_ACCENT);
			}
			if(ImGui::Button(names[i]) && !selected)
				changed(app, key, values[i]);
			if(selected) ImGui::PopStyleColor(4);
			ImGui::PopID();
		}
		ImGui::PopID();
	}

	void settingInt(App& app, const char* key, int fallback, int low, int high, int step, const char* label, const char* help,
		float width)
	{
		ImGui::PushID(key);
		const float x = ImGui::GetCursorPosX();
		rowStart(app, key, label, help);
		int v = std::clamp(app.settings.getInt(key, fallback), low, high);
		useGlobal(app, key);
		const float sliderWidth = width * INT_SLIDER_SHARE;
		ImGui::SameLine(x + width - sliderWidth);
		ImGui::SetNextItemWidth(sliderWidth);
		const int before = v;
		ImGui::SliderInt("##v", &v, low, high);
		// Snap to the step: the slider moves by one, the setting moves by `step`.
		v = low + (int)std::lround((double)(v - low) / step) * step;
		v = std::clamp(v, low, high);
		// IsItemDeactivatedAfterEdit covers the mouse; the pad's left and right change the value without
		// activating the item, so a plain change while it is not active counts too.
		if(ImGui::IsItemDeactivatedAfterEdit() || (v != before && !ImGui::IsItemActive()))
			changed(app, key, std::to_string(v));
		ImGui::PopID();
	}
}
}
