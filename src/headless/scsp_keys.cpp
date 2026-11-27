/**
 *    Name:         scsp_keys.cpp
 *    Description:  saturn_headless --scsp-keys <file> (#200): every key on and key off the SCSP's slots take, and
 *                  every write of a sounding slot's pitch, level or place (#203), and every release's end (#208),
 *                  with the frame, the sample it took effect at and the slot's registers, one text line each.
 *    Version:      0.3.0
 *    Created:      25-11-2026
 *    Modified:     27-11-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/scsp_keys.h"

#include "scsp/scsp.h"

#include <cstdio>

namespace saturn
{

// A slot's registers: 0x20 bytes from slot * 0x20, 16 words (ST-077-R2 p. 25, Figure 4.2).
static constexpr int SLOT_BYTES = 0x20;
static constexpr int SLOT_WORDS = SLOT_BYTES / 2;

bool ScspKeysWriter::open(const std::string& path)
{
	_file.open(path, std::ios::binary | std::ios::trunc);   // binary: "\n" on every platform, so files compare byte for byte
	return _file.is_open();
}

void ScspKeysWriter::attach(ScspEngine& engine)
{
	engine.keyHook = [this, &engine](int slot, bool on) { _line(engine, slot, on ? "on" : "off"); };
	engine.setHook = [this, &engine](int slot) { _line(engine, slot, "set"); };
	engine.endHook = [this, &engine](int slot) { _line(engine, slot, "end"); };
}

void ScspKeysWriter::_line(const ScspEngine& engine, int slot, const char* kind)
{
	_file << _frame << ' ' << engine.pushed << ' ' << kind << ' ' << slot;
	const uint8_t* regs = engine.reg + slot * SLOT_BYTES;
	for(int i = 0; i < SLOT_WORDS; i++)
	{
		char hex[5];
		std::snprintf(hex, sizeof(hex), "%04x", (regs[2 * i] << 8) | regs[2 * i + 1]);
		_file << ' ' << hex;
	}
	_file << '\n';
}

bool ScspKeysWriter::close()
{
	if(!_file.is_open()) return true;
	_file.close();
	return !_file.fail();
}

}
