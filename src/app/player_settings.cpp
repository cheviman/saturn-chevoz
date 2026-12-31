/**
 *    Name:         player_settings.cpp
 *    Description:  The player's settings by name: settings.ini's keys into the application (#91); the Settings
 *                  page (ui_settings.cpp) reads and writes them.
 *    Version:      0.2.2
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.2.2: paths taken as UTF-8, #356), 18-12-2026 (0.2.1: video.gpu_adapter, #293), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/host_text.h"
#include "app/player_settings.h"
#include "app/library.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// #90's first settings file, beside settings.ini.
#define LIBRARY_INI "library.ini"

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
		app.present.gpuAdapter = s.get(KEY_GPU_ADAPTER, "auto");
		app.present.gpuDraws = s.getBool(KEY_GPU_DRAWS, false);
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

		if(app.library) app.library->downloads = s.getBool(KEY_DOWNLOADS, false);
	}

	static std::string folderKey(size_t i) { return KEY_LIBRARY_FOLDER + std::to_string(i + 1); }

	std::vector<std::string> libraryFolders(const Settings& settings)
	{
		std::vector<std::string> folders;
		for(std::string folder; !(folder = settings.get(folderKey(folders.size()), "")).empty();) folders.push_back(folder);
		return folders;
	}

	static void writeFolders(Settings& settings, const std::vector<std::string>& folders)
	{
		settings.removeGlobalPrefix(KEY_LIBRARY_FOLDER);
		for(size_t i = 0; i < folders.size(); i++) settings.set(folderKey(i), folders[i], false);
	}

	void setLibraryFolders(App& app, const std::vector<std::string>& folders)
	{
		std::vector<std::string> kept;
		for(const std::string& folder : folders)
		{
			// settings.ini is a line a value: a line break in a folder's name would be read back as another setting.
			if(folder.find_first_of("\r\n") == std::string::npos) kept.push_back(folder);
			else app.notice = "A folder with a line break in its name can't be in the library.";
		}
		writeFolders(app.settings, kept);
		app.requests.saveSettings = true;
		if(!app.library) return;
		app.library->folders = kept;
		app.library->scan();
	}

	bool importLibraryIni(Settings& settings)
	{
		if(settings.folder().empty() || !settings.get(KEY_DOWNLOADS, "").empty() || !libraryFolders(settings).empty()) return false;
		std::ifstream in(pathFromUtf8(settings.folder()) / LIBRARY_INI);
		if(!in.is_open()) return false;
		std::vector<std::string> folders;
		std::string downloads = "false", line;
		while(std::getline(in, line))
		{
			if(!line.empty() && line.back() == '\r') line.pop_back();
			const size_t eq = line.find('=');
			if(eq == std::string::npos) continue;
			const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
			if(key == "folder" && !value.empty()) folders.push_back(value);
			else if(key == "downloads") downloads = value == "1" ? "true" : "false";
			else if(key == "bios" && !value.empty() && settings.get(KEY_BIOS, "").empty()) settings.set(KEY_BIOS, value, false);
		}
		writeFolders(settings, folders);
		settings.set(KEY_DOWNLOADS, downloads, false);   // also the mark that library.ini was taken over
		return true;
	}
}
}
