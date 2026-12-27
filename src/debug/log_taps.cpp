/**
 *    Name:         log_taps.cpp
 *    Description:  log_taps.h's lines, each starting with its source and the frame.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/log_taps.h"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <set>
#include <stdexcept>
#include <utility>

#include "debug/event_watch.h"
#include "debug/log_stream.h"
#include "machine/machine.h"

namespace saturn
{
namespace debug
{
namespace
{
	std::atomic<void (*)(const std::string&)> writer{ nullptr };
	std::mutex radarLock;
	std::set<std::pair<std::string, uint32_t>> radarSaid;

	void say(const char* source, const std::string& what)
	{
		const std::string line = std::string(source) + " f=" + std::to_string(machine::framesEmulated) + ": " + what;
		if(void (*write)(const std::string&) = writer.load()) write(line);
		else runLog().add(LogLevel::INFO, line);
	}

	// The radar's first access of each kind to each address the emulator doesn't consume: every one would be a line an
	// access, and bus.mmioUnknown() counts them.
	void unknownAccess(const std::string& type, uint32_t a, int size)
	{
		{
			std::lock_guard<std::mutex> g(radarLock);
			if(!radarSaid.insert({ type, a }).second) return;
		}
		char text[128];
		const std::string chip = nameAddress(a).chip;    // for the log's filter by chip
		std::snprintf(text, sizeof(text), "%s of %d bytes at %08X, not implemented (the first time)%s%s",
			type == "W" ? "write" : "read", size, static_cast<unsigned>(a), chip.empty() ? "" : ", ", chip.c_str());
		say(LOG_TAPS[0], text);
	}

	void cdCommand(const uint16_t cr[4])
	{
		char text[64];
		std::snprintf(text, sizeof(text), "command CR1-CR4 %04X %04X %04X %04X", cr[0], cr[1], cr[2], cr[3]);
		say(LOG_TAPS[1], text);
	}

	void loaded(const std::string& what) { say(LOG_TAPS[2], what); }
}

	void setLogTap(const std::string& source, bool on)
	{
		if(source == LOG_TAPS[0])
		{
			{
				std::lock_guard<std::mutex> g(radarLock);
				radarSaid.clear();
			}
			SystemBus::radarHook = on ? &unknownAccess : nullptr;
		}
		else if(source == LOG_TAPS[1]) SystemBus::cdCommandHook = on ? &cdCommand : nullptr;
		else if(source == LOG_TAPS[2]) machine::loaderHook = on ? &loaded : nullptr;
		else throw std::invalid_argument("no log source to turn on called \"" + source + "\": mmio, cdblock or loader");
	}

	bool logTap(const std::string& source)
	{
		if(source == LOG_TAPS[0]) return SystemBus::radarHook.load() != nullptr;
		if(source == LOG_TAPS[1]) return SystemBus::cdCommandHook.load() != nullptr;
		if(source == LOG_TAPS[2]) return machine::loaderHook.load() != nullptr;
		return false;
	}

	void setLogTapWriter(void (*write)(const std::string& line)) { writer = write; }
}
}
