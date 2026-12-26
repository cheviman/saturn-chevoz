/**
 *    Name:         sci_log.h
 *    Description:  Each SH-2's SCI characters as lines of the log (#92, #26): "sci master f=N: text". It only reads the
 *                  machine (Sh2::sciOut, sciFlush), and goes on with whoever had sciOut before (--sci-out).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "sh2/sh2.h"
#include "machine/machine.h"

#include <functional>
#include <string>

namespace saturn
{
namespace debug
{
	class SciLog
	{
	public:
		// `line` gets each line. Attach again after the CPUs are built anew by a power-on; a SYSRES keeps sciOut.
		// The object must outlive the CPUs' use of it.
		void attach(Sh2& master, Sh2& slave, std::function<void(const std::string&)> line)
		{
			sink_ = std::move(line);
			for(std::string& partial : partial_) partial.clear();
			chain(master, 0);
			chain(slave, 1);
		}
		// At a frame's end: the characters that finished by then (#144).
		static void flush()
		{
			saturn::machine::cpu->sciFlush();
			saturn::machine::cpuSlave->sciFlush();
		}
	private:
		// A line with no end is cut here: a program that never sends one, or a link cable's bytes.
		static constexpr size_t LINE_MAX_BYTES = 512;

		void chain(Sh2& cpu, int which)
		{
			cpu.sciOut = [this, which, before = cpu.sciOut](const Sh2& c, int64_t cycle, uint8_t byte) {
				if(before) before(c, cycle, byte);
				take(which, byte);
			};
		}
		void take(int which, uint8_t byte)
		{
			std::string& line = partial_[which];
			if(byte != '\n')
			{
				// Other control characters would break the one line per line; "\r" ends a line with "\n".
				if(byte != '\r') line.push_back(byte < 0x20 && byte != '\t' ? '.' : static_cast<char>(byte));
				if(line.size() < LINE_MAX_BYTES) return;
			}
			sink_((which ? "sci slave f=" : "sci master f=") + std::to_string(saturn::machine::framesEmulated) + ": " + line);
			line.clear();
		}

		std::function<void(const std::string&)> sink_;
		std::string partial_[2];
	};
}
}
