/**
 *    Name:         scsp_keys.h
 *    Description:  chevoz_headless --scsp-keys <file> (#61): every key on and key off the SCSP's slots take, with
 *                  the frame, the sample it took effect at and the slot's registers, one text line each.
 *    Version:      0.3.0
 *    Created:      25-11-2026
 *    Modified:     27-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>
#include <fstream>
#include <string>

namespace saturn
{

class ScspEngine;

// One line per slot that keys on or off, whose pitch, level or place is written while it sounds (cheviman/saturn-fullset#203), or whose
// release ends (cheviman/saturn-fullset#208), in the order the engine executes them:
//     <frame> <sample> <on|off|set|end> <slot> <w0> <w1> ... <w15>
// frame: the frame being run; sample: the index, in --audio's WAV, of the first sample generated after the key
// on or off (ScspEngine::pushed), so a slot keyed on there sounds from that sample; slot: 0 to 31; w0 to w15: the
// slot's 16 register words ($00 to $1E, ST-077-R2 p. 25) as they were written, four hex digits each, $00's KYONEX
// included when it was this slot's write that fired it. The words and not the fields: a test decodes them from the
// manual, not from the engine's own decode. Only what the circuit does is written: a key on while the slot is on
// and a key off while it is released are ignored by the SCSP (ST-077-R2 p. 35, Figure 4.8) and write nothing.
// "set": the slot's $0C (TL), $10 (OCT, FNS) or $16 (DISDL, DIPAN) word was written while it sounds, the words as
// they are after the write. A slot sounds while it is keyed on, and released until its release ends (cheviman/saturn-fullset#208: a song's
// changes reach a note in its release). A key on's own writes come before its KYONEX, while the slot is released:
// they write none on a slot whose release has ended, and one each on a slot still in its release.
// "end": a released slot stops sounding (cheviman/saturn-fullset#208): its release reaches 3FFH, its one-pass sample passes LEA, or it is
// keyed off with its sample already past LEA (then right after its "off").
// Text and not binary, as --sci-out: read with a grep as well as by a test (docs/decisions.md).
class ScspKeysWriter
{
public:
	bool open(const std::string& path);
	// Connects the engine's key hook to this file.
	void attach(ScspEngine& engine);
	// The frame about to run: the lines written until the next call carry it.
	void setFrame(int frame) { _frame = frame; }
	bool close();

private:
	void _line(const ScspEngine& engine, int slot, const char* kind);
	std::ofstream _file;
	int _frame = 0;
};

}
