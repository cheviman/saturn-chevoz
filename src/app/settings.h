/**
 *    Name:         settings.h
 *    Description:  The player's settings (#264): one text file in the platform's own place for an application's
 *                  data, a global section and one section per game whose keys override the global ones.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <map>
#include <string>

namespace saturn
{
namespace app
{
	// SDL_GetPrefPath's folder: %APPDATA%\saturn-fullset\saturn on Windows, $XDG_DATA_HOME/saturn-fullset/saturn
	// (~/.local/share/...) on Linux, ~/Library/Application Support/saturn-fullset/saturn on macOS. The settings, the
	// log, the save states and the backup memories all live under it, so one folder is what a bug report carries.
	const char* const PREF_ORG = "saturn-fullset";
	const char* const PREF_APP = "saturn";
	const char* const SETTINGS_FILE = "settings.ini";
	const char* const GLOBAL_SECTION = "global";
	// A game's section is "game <product number>", the disc's own ID (IP.BIN's product number, ST-040-R4 is the
	// SDK side's; here only its bytes as the CD block reads them).
	const char* const GAME_SECTION_PREFIX = "game ";

	// "key = value" lines under "[section]" headers, '#' comments: written by the menus and readable and editable by
	// hand. Unknown keys are kept as they are, so a newer build's settings survive an older one.
	class Settings
	{
	public:
		// Reads SETTINGS_FILE from `folder` (SDL_GetPrefPath's, given by main.cpp; this file stays free of SDL so a
		// test reads it alone). A missing file is the defaults; false only when the file exists and can't be read.
		// An empty folder keeps the settings for this run only.
		bool load(const std::string& folder);
		// Writes the whole file again (a temporary beside it, then renamed, so a crash never leaves half a file).
		bool save() const;

		// The game whose section overrides the global one: "" for none (the start screen, or a disc with no ID).
		void setGame(const std::string& productNumber) { game = productNumber; }
		const std::string& currentGame() const { return game; }

		// A value as this game sees it: the game's section first, then the global one, then `fallback`.
		std::string get(const std::string& key, const std::string& fallback) const;
		int getInt(const std::string& key, int fallback) const;
		bool getBool(const std::string& key, bool fallback) const;

		// Writes to the game's section when `forGame` (and a game is running), else to the global one.
		void set(const std::string& key, const std::string& value, bool forGame);
		void setInt(const std::string& key, int value, bool forGame) { set(key, std::to_string(value), forGame); }
		void setBool(const std::string& key, bool value, bool forGame) { set(key, value ? "true" : "false", forGame); }
		// Takes the game's own value away, so the global one shows through again.
		void clearForGame(const std::string& key);
		bool gameOverrides(const std::string& key) const;
		// Removes every global key that starts with `prefix` (a pad's whole mapping, "pad.<guid>.").
		void removeGlobalPrefix(const std::string& prefix);

		const std::string& folder() const { return dataFolder; }
		const std::string& path() const { return filePath; }

	private:
		using Section = std::map<std::string, std::string>;
		std::map<std::string, Section> sections;
		std::string game;
		std::string dataFolder;
		std::string filePath;
		std::string gameSection() const { return std::string(GAME_SECTION_PREFIX) + game; }
	};
}
}
