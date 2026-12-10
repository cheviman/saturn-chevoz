/**
 *    Name:         observe.cpp
 *    Description:  The debugging core (#11) observes without changing the machine (docs/debug-contract.md, section 1):
 *                  a synthetic boot ROM runs 20 frames in three sessions (plain, observed, control) and the observed
 *                  session's records must equal the plain's frame by frame, while the control's differ. The reads and
 *                  writes of the debugger are checked against the machine's stores directly.
 *    Version:      0.1.0
 *    Created:      04-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/debugger.h"
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace
{
	using namespace saturn::machine;
	using namespace saturn::debug;

	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100;
	constexpr uint32_t RESET_SP = 0x06100000;
	constexpr int FRAMES = 20;

	constexpr uint32_t TVMD = 0x25F80000;
	constexpr uint32_t TVMD_DISP_ON = 0x8000;
	constexpr uint32_t WRAM_HIGH = 0x26000000;    // cache-through, as the other stores
	constexpr uint32_t VDP2_COUNT = 0x25E00100;
	constexpr uint32_t VDP2_BACK = 0x25E00000;     // the back screen's colour (BKTA 0)
	constexpr uint32_t SOUND_COUNT = 0x25A00100;

	uint16_t movlPc(int n, int disp) { return static_cast<uint16_t>(0xD000 | (n << 8) | (disp & 0xFF)); }
	uint16_t movlStore(int n, int m) { return static_cast<uint16_t>(0x2002 | (n << 8) | (m << 4)); }
	uint16_t movwStore(int n, int m) { return static_cast<uint16_t>(0x2001 | (n << 8) | (m << 4)); }
	uint16_t addImm8(int n, int imm) { return static_cast<uint16_t>(0x7000 | (n << 8) | (imm & 0xFF)); }
	uint16_t bra(int disp) { return static_cast<uint16_t>(0xA000 | (disp & 0xFFF)); }
	const uint16_t NOP = 0x0009;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}
	void putWord(std::vector<uint8_t>& rom, uint32_t at, uint16_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 8); rom[at + 1] = static_cast<uint8_t>(v);
	}

	std::vector<uint8_t> makeRom()
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);

		std::vector<uint16_t> insts;
		std::vector<uint32_t> litPool;
		std::vector<std::pair<size_t, int>> fixups; // {index in insts, reg}

		auto emitLoad = [&](int reg, uint32_t val) {
			fixups.push_back({insts.size(), reg});
			insts.push_back(0); // placeholder
			litPool.push_back(val);
		};

		emitLoad(1, TVMD);
		emitLoad(2, WRAM_HIGH);
		emitLoad(3, VDP2_COUNT);
		emitLoad(4, VDP2_BACK);
		emitLoad(5, SOUND_COUNT);
		emitLoad(0, TVMD_DISP_ON);
		insts.push_back(movwStore(1, 0));   // MOV.W R0,@R1

		const uint32_t loopStart = CODE_AT + 2 * static_cast<uint32_t>(insts.size());
		insts.push_back(addImm8(0, 1));
		insts.push_back(movlStore(2, 0));
		insts.push_back(movlStore(3, 0));
		insts.push_back(movwStore(4, 0));
		insts.push_back(movlStore(5, 0));
		const uint32_t braAt = CODE_AT + 2 * static_cast<uint32_t>(insts.size());
		const int braDisp = static_cast<int>((static_cast<int>(loopStart) - static_cast<int>(braAt + 4)) / 2);
		insts.push_back(bra(braDisp));
		insts.push_back(NOP);

		const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(insts.size()) + 3) & ~3u;
		for(size_t i = 0; i < litPool.size(); i++)
		{
			const uint32_t at = poolAt + 4 * static_cast<uint32_t>(i);
			putLong(rom, at, litPool[i]);
		}
		for(const auto& f : fixups)
		{
			const uint32_t instAddr = CODE_AT + 2 * static_cast<uint32_t>(f.first);
			const uint32_t base = (instAddr & ~3u) + 4;
			const uint32_t litAddr = poolAt + 4 * static_cast<uint32_t>(f.first);
			const int disp = static_cast<int>((litAddr - base) / 4);
			insts[f.first] = movlPc(f.second, disp);
		}
		for(size_t i = 0; i < insts.size(); i++)
		{
			putWord(rom, CODE_AT + 2 * static_cast<uint32_t>(i), insts[i]);
		}
		return rom;
	}

	uint32_t fnv1a32(const uint8_t* data, size_t len)
	{
		uint32_t h = 0x811c9dc5;
		for(size_t i = 0; i < len; i++)
		{
			h ^= data[i];
			h *= 0x01000193;
		}
		return h;
	}

	std::string recordFrame()
	{
		// Read from the chips' stores, not through the debugger: what is observed can't be judged by the observer.
		uint32_t h1 = fnv1a32(bus.wramLow.data(), bus.wramLow.size());
		uint32_t h2 = fnv1a32(bus.wramHigh.data(), bus.wramHigh.size());
		uint32_t h3 = fnv1a32(bus.vdp1Vram.data(), bus.vdp1Vram.size());
		uint32_t h4 = fnv1a32(bus.vdp2Vram.data(), bus.vdp2Vram.size());
		uint32_t h5 = fnv1a32(bus.cram.data(), bus.cram.size());
		uint32_t h6 = fnv1a32(bus.soundRam.data(), bus.soundRam.size());
		uint32_t h7 = fnv1a32(bus.vdp2Regs.data(), bus.vdp2Regs.size());
		
		char buf[512];
		std::snprintf(buf, sizeof(buf), "%08x %08x %08x %08x %08x %08x %08x %08x %016llx %08x %016llx",
			h1, h2, h3, h4, h5, h6, h7,
			cpu->pc, static_cast<unsigned long long>(cpu->cycles),
			cpuSlave->pc, static_cast<unsigned long long>(cpuSlave->cycles));
		return std::string(buf);
	}

	int failures = 0;
	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	std::vector<std::string> runSession(Session& s, bool observe, bool writeAt5)
	{
		std::vector<std::string> records;
		for(int f = 0; f < FRAMES; f++)
		{
			s.run(1);
			if(observe)
			{
				auto map = memoryMap();
				for(const auto& r : map)
				{
					size_t len = r.size < r.store ? r.size : r.store;
					readMemory(r.start, len);
				}
				readRegisters(Cpu::Master);
				readRegisters(Cpu::Slave);
				screenshot();
			}
			if(writeAt5 && f == 4)
			{
				writeMemory(0x06000800, {0x5A});
			}
			records.push_back(recordFrame());
		}
		return records;
	}
}

int main(int argc, char* argv[])
{
	if(argc < 2)
	{
		std::printf("usage: observe <workdir>\n");
		return 1;
	}
	const std::string work = argv[1];
	const std::string romPath = work + "/observe-rom.bin";

	std::vector<uint8_t> rom = makeRom();
	{
		std::filesystem::create_directories(work);
		std::ofstream f(romPath, std::ios::binary);
		f.write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
		if(!f)
		{
			std::printf("cannot write %s\n", romPath.c_str());
			return 1;
		}
	}

	Session plain, observed, control;
	LoadOptions opts;
	opts.bios = romPath;
	opts.disc = "";
	opts.cart = "";

	// Run 1: Plain
	plain.load(opts);
	auto pRecs = runSession(plain, false, false);
	auto pState = saveState();

	// Run 2: Observed
	observed.load(opts);
	auto oRecs = runSession(observed, true, false);
	auto oState = saveState();

	// Run 3: Control
	control.load(opts);
	auto cRecs = runSession(control, true, true);
	auto cState = saveState();

	// Checks
	bool oEqP = true;
	for(int i = 0; i < FRAMES; i++) if(oRecs[i] != pRecs[i]) { oEqP = false; break; }
	check(oEqP, "observed records equal plain's");

	bool stateEq = (oState == pState);
	check(stateEq, "observed final state equals plain's");

	bool cDiff = false;
	for(int i = 0; i < FRAMES; i++) if(cRecs[i] != pRecs[i]) { cDiff = true; break; }
	check(cDiff, "control records differ from plain's");
	check(cState != pState, "control final state differs from plain's");

	// Screenshot check on observed run
	observed.load(opts);
	std::vector<uint8_t> firstPng, lastPng;
	for(int f = 0; f < FRAMES; f++)
	{
		observed.run(1);
		auto map = memoryMap();
		for(const auto& r : map) { size_t len = r.size < r.store ? r.size : r.store; readMemory(r.start, len); }
		readRegisters(Cpu::Master);
		readRegisters(Cpu::Slave);
		auto shot = screenshot();
		if(f == 0) firstPng = shot.png;
		if(f == FRAMES - 1) lastPng = shot.png;
	}
	const uint8_t pngSig[] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
	check(firstPng.size() >= 8 && std::memcmp(firstPng.data(), pngSig, 8) == 0, "first screenshot is PNG");
	check(lastPng.size() >= 8 && std::memcmp(lastPng.data(), pngSig, 8) == 0, "last screenshot is PNG");
	check(firstPng != lastPng, "first and last screenshot differ");

	// A screenshot leaves the machine as it was. Its control: composing alone, as screenshot() did before it put the
	// machine back, changes what a save state keeps.
	const auto untouched = saveState();
	screenshot();
	check(saveState() == untouched, "a screenshot leaves the state as it was");
	bool displayOff = false;
	std::string error;
	check(composeFrame(displayOff, error) && saveState() != untouched, "control: composing alone changes the state");
	loadState(untouched);

	// Specific memory checks on the loaded machine (control is currently loaded)
	// readMemory(0x06000000,4) equals bus.wramHigh[0..3]
	auto rm1 = readMemory(0x06000000, 4);
	bool ok1 = true;
	for(int i = 0; i < 4; i++) if(rm1[i] != bus.wramHigh[i]) ok1 = false;
	check(ok1, "readMemory wramHigh via 0x06000000");

	auto rm2 = readMemory(0x26000000, 4);
	bool ok2 = true;
	for(int i = 0; i < 4; i++) if(rm2[i] != bus.wramHigh[i]) ok2 = false;
	check(ok2, "readMemory wramHigh via 0x26000000");

	auto rm3 = readMemory(0x25E00000, 2);
	bool ok3 = (rm3[0] == bus.vdp2Vram[0] && rm3[1] == bus.vdp2Vram[1]);
	check(ok3, "readMemory vdp2Vram");

	auto rm4 = readMemory(0x05F80000, 2);
	bool ok4 = (rm4[0] == bus.vdp2Regs[0] && rm4[1] == bus.vdp2Regs[1]);
	check(ok4, "readMemory vdp2Regs");

	uint64_t wmBefore = writesMade();
	writeMemory(0x06000900, {1, 2, 3, 4});
	auto rm5 = readMemory(0x06000900, 4);
	bool ok5 = (rm5[0] == 1 && rm5[1] == 2 && rm5[2] == 3 && rm5[3] == 4);
	check(ok5, "writeMemory and read back");
	check(writesMade() == wmBefore + 1, "writesMade grew by 1");

	// Exceptions
	bool threw = false;
	try { writeMemory(0x00000000, {0}); } catch(const DebugError&) { threw = true; }
	check(threw, "writeMemory BIOS throws");

	threw = false;
	try { readMemory(0x40000000, 1); } catch(const DebugError&) { threw = true; }
	check(threw, "readMemory of the purge area throws");

	// Check if 0x00300000 is in memoryMap
	bool inMap = false;
	for(const auto& r : memoryMap())
	{
		if(r.start <= 0x00300000 && 0x00300000 < r.start + r.size) inMap = true;
	}
	if(!inMap)
	{
		threw = false;
		try { readMemory(0x00300000, 1); } catch(const DebugError&) { threw = true; }
		check(threw, "readMemory 0x00300000 throws");
	}

	threw = false;
	try { readMemory(0x07FFFFFF, 2); } catch(const DebugError&) { threw = true; }
	check(threw, "readMemory 0x07FFFFFF throws");

	// Straddling write
	auto beforeStraddle = readMemory(0x05C7FFFF, 1);
	threw = false;
	try { writeMemory(0x05C7FFFF, {0xAA, 0xBB}); } catch(const DebugError&) { threw = true; }
	check(threw, "writeMemory straddle throws");
	auto afterStraddle = readMemory(0x05C7FFFF, 1);
	check(beforeStraddle == afterStraddle, "straddle write left memory unchanged");

	// Unloaded session
	Session empty;
	threw = false;
	try { empty.run(1); } catch(const DebugError&) { threw = true; }
	check(threw, "run on unloaded session throws");

	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
