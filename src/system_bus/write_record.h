/*
 *    Name:         write_record.h
 *    Description:  Who wrote each byte of VDP1 VRAM, VDP2 VRAM, colour RAM and sound RAM last, for the debugger's
 *                  maps (#321). Off unless a debugging session asks for it: the bus's pages of those memories are then
 *                  read-only, so their writes leave the fast path for _watchedWrite, as sound RAM's do while the DSP's
 *                  ring is watched (#328). It only observes: it is no machine state.
 *                  //? Not recorded: what the SCSP's DSP writes in its ring.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "scsp/ring_watch.h"

namespace saturn
{

class WriteRecord
{
public:
	enum Memory { VDP1_VRAM, VDP2_VRAM, CRAM, SOUND_RAM, MEMORIES };
	// A CPU: the instruction that wrote. The SCU's DMA: its level, and as pc the instruction of the SH-2 that last
	// wrote its enable register.
	using Writer = RingWatch::Writer;

	WriteRecord() { restart(); }
	// The PC that enabled each SCU DMA level.
	std::array<uint32_t, 3> dmaStarter = {};
	std::array<uint32_t, 3> dmaStarterReturn = {};     // and its PR then

	void wrote(Memory m, uint32_t offset, const Writer& by)
	{
		bytes[m][offset % bytes[m].size()] = by;
	}
	const std::vector<Writer>& of(Memory m) const { return bytes[m]; }
	// Nobody saw who wrote what is there now: a state loaded, a reset.
	void restart()
	{
		const size_t sizes[MEMORIES] = { 0x80000, 0x80000, 0x1000, 0x80000 };
		for(int m = 0; m < MEMORIES; m++) bytes[m].assign(sizes[m], Writer());
		dmaStarter = {};
		dmaStarterReturn = {};
	}

private:
	std::array<std::vector<Writer>, MEMORIES> bytes;
};

} // namespace saturn
