/**
 *    Name:         ring_watch.cpp
 *    Description:  Says when the SCSP's DSP writes, in its ring buffer, over sound RAM the program filled (#328).
 *    Version:      0.1.0
 *    Created:      22-12-2026
 *    Modified:     22-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scsp/ring_watch.h"

#include <algorithm>
#include <cstdio>

namespace saturn
{

// The DSP's address is 19 bits of words, 1 MB: twice the sound RAM there is. A ring that passes its end goes on from 0.
static constexpr uint32_t DSP_ADDRESS_MASK = 0xFFFFF;

RingWatch::RingWatch() : _bytes(SOUND_RAM_BYTES)
{
}

void RingWatch::wrote(uint32_t address, int size, const Writer& writer)
{
	for(int i = 0; i < size; i++) _bytes[(address + i) % SOUND_RAM_BYTES] = { _record, writer };
	_written = true;
}

void RingWatch::forget(uint32_t address, int size)
{
	for(int i = 0; i < size; i++) _bytes[(address + i) % SOUND_RAM_BYTES] = Byte();
}

void RingWatch::restart()
{
	// A number for each record with something in it, so a program loaded word by word takes one.
	if(_written) _record++;
	_written = false;
	_told = false;
}

void RingWatch::_dspWrote(uint32_t address, uint32_t ringStart, uint32_t ringBytes, const uint8_t* program)
{
	// A TABLE access goes anywhere in sound RAM: only the ring is the DSP's to write over and over.
	if(((address - ringStart) & DSP_ADDRESS_MASK) >= ringBytes) return;
	const uint32_t at = _bytes[address].record == _record ? address : address + 1;
	if(_bytes[at].record != _record) return;
	_told = true;
	const uint32_t ringEnd = (ringStart + ringBytes - 1) & DSP_ADDRESS_MASK;
	// The same program set again with the same ring, as a driver does at each song, had its notice.
	for(const Notice& n : _notices)
		if(n.ringStart == ringStart && n.ringEnd == ringEnd && std::equal(n.program.begin(), n.program.end(), program)) return;
	Notice found;
	found.frame = frame;
	found.address = at;
	found.ringStart = ringStart;
	found.ringEnd = ringEnd;
	found.writer = _bytes[at].writer;
	std::copy_n(program, PROGRAM_BYTES, found.program.begin());
	_notices.push_back(found);
	if(onNotice) onNotice(found);
}

std::string RingWatch::Notice::text() const
{
	char by[64] = "";
	switch(writer.who)
	{
		case Initiator::MASTER: std::snprintf(by, sizeof by, "the master SH-2 at PC 0x%08X", writer.pc); break;
		case Initiator::SLAVE: std::snprintf(by, sizeof by, "the slave SH-2 at PC 0x%08X", writer.pc); break;
		case Initiator::M68K: std::snprintf(by, sizeof by, "the 68000 at PC 0x%05X", writer.pc); break;
		case Initiator::SCU_DMA: std::snprintf(by, sizeof by, "the SCU's DMA level %d", writer.level); break;
		case Initiator::SCU_DSP: std::snprintf(by, sizeof by, "the SCU DSP's DMA"); break;
		case Initiator::NONE: break;   // never kept: the bus calls forget
	}
	char line[256];
	std::snprintf(line, sizeof line, "frame %lld: the SCSP's DSP wrote its ring buffer over sound RAM 0x%05X, written by %s "
		"(ring 0x%05X-0x%05X)", static_cast<long long>(frame), address, by, ringStart, ringEnd);
	return line;
}

}
