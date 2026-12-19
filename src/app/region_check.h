/**
 *    Name:         region_check.h
 *    Description:  What the window can say before a disc boots (#130, #90): the console's area the BIOS will
 *                  compare with the disc's, and the notice when the disc isn't for it; and the notice when the
 *                  BIOS drew nothing in the first seconds. Pure functions, so tests/app/bios_region.cpp holds them.
 *    Version:      0.1.0
 *    Created:      30-11-2026
 *    Modified:     30-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <string>

namespace saturn
{
namespace app
{
	// The console's area letter, as IP.BIN's area field writes it ('J' Japan, 'U' North America, 'E' Europe PAL):
	// the Region setting's when it forces one, the BIOS's own (bios_check.h's biosArea) for "bios", and 0 for
	// "disc" (machine::applyRegion gives the console the disc's first area, so the disc boots wherever it is from)
	// or an unknown setting.
	inline char consoleArea(const std::string& regionMode, char biosArea)
	{
		if(regionMode == "japan") return 'J';
		if(regionMode == "north-america") return 'U';
		if(regionMode == "europe") return 'E';
		if(regionMode == "disc") return 0;
		return biosArea;
	}

	inline const char* areaName(char area)
	{
		switch(area)
		{
		case 'J': return "Japan";
		case 'U': return "North America";
		case 'E': return "Europe";
		default: return "";
		}
	}

	// The notice at Play when the disc isn't for the console: a console boots a disc only when the disc's area
	// field holds the console's symbol (docs/decisions.md, cheviman/saturn-fullset#39: 68 runs on four BIOSes; measured again in the
	// window on 30-11-2026: Virtua Fighter 2 (J) on 1.01a (U) and Sega Rally (U) on a Japanese area stay black,
	// Sega Rally (U) on 1.00 (J) and 1.01 (J) as North America draws). Empty when the field holds the symbol, when
	// the console's area is 0 (Region: Disc) or when the field is empty (a disc whose IP.BIN wasn't read: nothing
	// is said that isn't known). `fromBios` says where the console's area came from, so the notice names the
	// setting that changes it.
	inline std::string regionNotice(const std::string& title, const std::string& discAreas, char console, bool fromBios)
	{
		if(console == 0 || discAreas.empty() || discAreas.find(console) != std::string::npos) return std::string();
		return title + " is for " + discAreas + " and the console is " + areaName(console)
			+ (fromBios ? " (the BIOS's area)" : " (the Region setting)")
			+ ": a Saturn boots only a disc for its own area. Settings, BIOS, Region: Disc.";
	}

	// The notice when the BIOS drew nothing: every frame since power-on was one colour or had the display off for
	// `seconds` seconds. A BIOS draws its logo within a second or two of power-on on every dump the emulator was
	// measured with, so a black screen this long is the BIOS not running, not a slow boot. `note` is what
	// bios_check.h knows of the dump, appended when there is one.
	inline std::string noPictureNotice(const std::string& biosName, int seconds, const std::string& note)
	{
		return "No picture in " + std::to_string(seconds) + " s with " + biosName + ": the BIOS drew nothing. "
			+ (note.empty() ? std::string("Try another dump (Settings, BIOS).") : note);
	}
}
}
