/**
 *    Name:         player_settings.cpp
 *    Description:  The player's settings by name: settings.ini's keys into the application (#264); the Settings
 *                  page (ui_settings.cpp) reads and writes them.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/player_settings.h"

#include <algorithm>
#include <string>

namespace saturn
{
namespace app
{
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
}
}
