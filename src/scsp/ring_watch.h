/**
 *    Name:         ring_watch.h
 *    Description:  Says when the SCSP's DSP writes, in its ring buffer, over sound RAM the program filled (#328): who
 *                  wrote each byte since the DSP's program and its ring were set, and one notice for each program and ring.
 *    Version:      0.1.0
 *    Created:      22-12-2026
 *    Modified:     22-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "bus.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace saturn
{

// The DSP writes its ring buffer in sound RAM on its own, for as long as MPRO holds a program: SNDOFF stops the 68000
// and not the DSP. The boot ROM leaves it one, with its ring at 0x30000 to 0x3FFFF, so a program that calls SNDOFF and
// fills sound RAM loses what it puts there unless it clears MPRO first (cheviman/saturn-fullset's sound_saturn.c), and
// nothing said so but the noise.
//
// The watch keeps, for each byte of sound RAM, who wrote it: a CPU, or the SCU's DMA (its levels and its DSP's). A
// write to MPRO ($800 to $BFF) or to RBL and RBP ($402) starts the record again: what was in the ring before the
// program was set is the ring's to write over. The DSP's first write in its ring over a recorded byte is a notice.
// COEF and MADRS don't start it again: a driver changes them as the program runs.
//? A driver that sets its program first and clears the ring after gets a notice too: a byte written with 0 is a byte
//? written, and the watch doesn't tell the two apart.
//
// It observes: the machine runs the same with it or without it. Who holds one gives it to the bus (SystemBus::watchRing)
// between the power-on and the first frame. With none, no write asks for it (system_bus.cpp's _buildPages, m68k.cpp)
// and the DSP runs the code it ran before (scsp.cpp's _executeDsp).
class RingWatch
{
public:
	static constexpr uint32_t SOUND_RAM_BYTES = 0x80000;
	// MPRO, 128 steps of 8 bytes ($800 to $BFF).
	static constexpr size_t PROGRAM_BYTES = 0x400;

	struct Writer
	{
		Initiator who = Initiator::NONE;
		uint8_t level = 0;      // the SCU's DMA: its level, 0 to 2
		uint32_t pc = 0;        // a CPU: the instruction that wrote, or that started its DMAC's transfer
		uint32_t ret = 0;       // an SH-2's PR at that moment (#321): where that function returns to, if it called nothing
	};

	struct Notice
	{
		int64_t frame = 0;      // the frame it happened in, counted from 0 at the power-on
		uint32_t address = 0;   // the byte written over: these three are sound RAM's addresses, from 0
		uint32_t ringStart = 0;
		uint32_t ringEnd = 0;   // the ring's last byte
		Writer writer;          // who had written the byte
		std::array<uint8_t, PROGRAM_BYTES> program = {};
		std::string text() const;
	};

	RingWatch();

	// The frame running: the machine's frame loop sets it.
	int64_t frame = 0;
	// Called with each notice as it is found, inside the frame.
	std::function<void(const Notice&)> onNotice;
	// Every notice since the watch was made: one for each program and ring.
	const std::vector<Notice>& notices() const { return _notices; }

	// A CPU or the SCU's DMA wrote `size` bytes at `address`.
	void wrote(uint32_t address, int size, const Writer& writer);
	// Something else did (the SCSP's own DMA, the debugger): who had written them before no longer matters.
	void forget(uint32_t address, int size);
	// The record starts again: the DSP's program or its ring were set, or the machine is another one (a reset, a state
	// loaded, whose bytes nobody saw written). The notices stay.
	void restart();
	// The DSP wrote a word at `address`. Its ring: `ringBytes` from `ringStart`; `program`: MPRO as it stands.
	void dspWrote(uint32_t address, uint32_t ringStart, uint32_t ringBytes, const uint8_t* program)
	{
		// Most of a run: nobody wrote sound RAM since the ring was set, or this ring's notice was given.
		if(_written && !_told) _dspWrote(address, ringStart, ringBytes, program);
	}

private:
	struct Byte
	{
		uint32_t record = 0;    // the record it was written in: another number than _record's is no writer
		Writer writer;
	};
	void _dspWrote(uint32_t address, uint32_t ringStart, uint32_t ringBytes, const uint8_t* program);

	std::vector<Byte> _bytes;
	uint32_t _record = 1;
	bool _written = false;      // a byte was written in this record
	bool _told = false;         // the DSP's program and ring as they stand had their notice
	std::vector<Notice> _notices;
};

}
