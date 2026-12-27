/**
 *    Name:         settings.cpp
 *    Description:  The player's settings (#91): read, write and query the INI file.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.1.1: paths taken as UTF-8, #356), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/settings.h"
#include "machine/host_text.h"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace saturn
{
namespace app
{
	static std::string trim(const std::string& s)
	{
		size_t start = 0;
		size_t end = s.size();
		while(start < end && (s[start] == ' ' || s[start] == '\t'))
			start++;
		while(end > start && (s[end - 1] == ' ' || s[end - 1] == '\t'))
			end--;
		return s.substr(start, end - start);
	}

	bool Settings::load(const std::string& folder)
	{
		sections.clear();
		game.clear();
		dataFolder = folder;
		filePath.clear();

		if(folder.empty())
			return true;

		// The folder and the file's path are UTF-8 (#356).
		const fs::path file = pathFromUtf8(folder) / SETTINGS_FILE;
		filePath = utf8Of(file);

		std::error_code ec;
		if(!fs::exists(file, ec) || ec)
			return true;

		std::ifstream in(file, std::ios::binary);
		if(!in)
			return false;

		std::string currentSection = GLOBAL_SECTION;
		std::string line;
		while(std::getline(in, line))
		{
			if(!line.empty() && line.back() == '\r')
				line.pop_back();

			std::string trimmed = trim(line);
			if(trimmed.empty() || trimmed[0] == '#')
				continue;

			if(trimmed[0] == '[' && trimmed.back() == ']')
			{
				currentSection = trimmed.substr(1, trimmed.size() - 2);
				sections[currentSection];
				continue;
			}

			size_t eq = trimmed.find('=');
			if(eq == std::string::npos)
				continue;

			std::string key = trim(trimmed.substr(0, eq));
			std::string value = trim(trimmed.substr(eq + 1));
			sections[currentSection][key] = value;
		}

		return true;
	}

	bool Settings::save() const
	{
		if(filePath.empty())
			return false;

		std::error_code ec;
		const fs::path file = pathFromUtf8(filePath), written = pathFromUtf8(filePath + ".tmp");
		const fs::path parent = file.parent_path();
		if(!parent.empty())
			fs::create_directories(parent, ec);

		std::ofstream out(written, std::ios::binary);
		if(!out)
			return false;

		bool first = true;
		for(const auto& [name, section] : sections)
		{
			if(!first)
				out << "\n";
			first = false;

			out << "[" << name << "]\n";
			for(const auto& [key, value] : section)
				out << key << " = " << value << "\n";
		}

		out.close();
		if(out.fail())
			return false;

		fs::remove(file, ec);
		fs::rename(written, file, ec);
		return !ec;
	}

	std::string Settings::get(const std::string& key, const std::string& fallback) const
	{
		if(!game.empty())
		{
			auto it = sections.find(gameSection());
			if(it != sections.end())
			{
				auto kit = it->second.find(key);
				if(kit != it->second.end())
					return kit->second;
			}
		}

		auto it = sections.find(GLOBAL_SECTION);
		if(it != sections.end())
		{
			auto kit = it->second.find(key);
			if(kit != it->second.end())
				return kit->second;
		}

		return fallback;
	}

	int Settings::getInt(const std::string& key, int fallback) const
	{
		std::string value = get(key, "");
		if(value.empty())
			return fallback;

		char* end = nullptr;
		long result = std::strtol(value.c_str(), &end, 10);
		if(end == value.c_str() || *end != '\0')
			return fallback;

		return static_cast<int>(result);
	}

	bool Settings::getBool(const std::string& key, bool fallback) const
	{
		std::string value = get(key, "");
		if(value == "true" || value == "1" || value == "yes" || value == "on")
			return true;
		if(value == "false" || value == "0" || value == "no" || value == "off")
			return false;
		return fallback;
	}

	void Settings::set(const std::string& key, const std::string& value, bool forGame)
	{
		std::string sectionName = forGame && !game.empty() ? gameSection() : GLOBAL_SECTION;
		sections[sectionName][key] = value;
	}

	void Settings::clearForGame(const std::string& key)
	{
		if(game.empty())
			return;

		auto it = sections.find(gameSection());
		if(it != sections.end())
			it->second.erase(key);
	}

	bool Settings::gameOverrides(const std::string& key) const
	{
		if(game.empty())
			return false;

		auto it = sections.find(gameSection());
		return it != sections.end() && it->second.find(key) != it->second.end();
	}

	void Settings::removeGlobalPrefix(const std::string& prefix)
	{
		auto found = sections.find(GLOBAL_SECTION);
		if(found == sections.end()) return;
		Section& global = found->second;
		for(auto it = global.lower_bound(prefix); it != global.end() && it->first.compare(0, prefix.size(), prefix) == 0;)
			it = global.erase(it);
	}
}
}
