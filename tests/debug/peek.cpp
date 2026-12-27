/**
 *    Name:         peek.cpp
 *    Description:  The debugging core's reads of what it used to refuse (#166): the SH-2s' on-chip modules and cache
 *                  arrays, the CD block's registers and the registers computed at the read (VDP2's TVSTAT among them).
 *                  A boot ROM written here sets the chips up, waits for the test, then reads each register as a program
 *                  does and stores it in work RAM; the core's reads of the same addresses, taken before the program's,
 *                  must give the same. At several instants the core's read must equal the SH-2's own read of the same
 *                  address on the machine saved before it and put back after. A session that reads everything at every
 *                  frame must end in the state of one nobody looked at, byte for byte, and its controls (a real read,
 *                  which has an effect) must not.
 *    Version:      0.1.0
 *    Created:      09-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/debugger.h"
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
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
	constexpr uint32_t SETUP_AT = 0x1000;       // the setup's table in the ROM
	constexpr uint32_t READS_AT = 0x4000;       // the reads' table in the ROM
	constexpr uint32_t RESULTS_AT = 0x06010000; // where the program puts what it reads
	constexpr uint32_t READY_AT = 0x06008000;   // the program writes 1 when the setup is done
	constexpr uint32_t GO_AT = 0x06008004;      // the test writes non-zero to let it read
	constexpr uint32_t DONE_AT = 0x06008008;    // the program writes 1 when the reads are stored
	constexpr size_t ISO_SECTORS = 32, ISO_SECTOR_BYTES = 2048;
	constexpr int SETUP_FRAMES = 300, READ_FRAMES = 4;

	// A setup entry: {address, kind, value}. Kind 1, 2 and 4 write a byte, word or longword; POLL waits until the
	// word at address has any of value's bits; TOUCH reads the word and keeps nothing.
	constexpr uint32_t KIND_POLL = 0, KIND_TOUCH = 3;
	struct Setup { uint32_t at, kind, value; };
	// A read the program makes and the core makes too: `size` bytes at `at`.
	struct Read { uint32_t at, size; const char* what; };

	const Setup SETUP[] = {
		// The FRT on its external clock (TCR CKS 11), which nothing drives: FRC holds what is written (11.2.6).
		{0xFFFFFE16, 1, 0x03},
		{0xFFFFFE12, 1, 0x12}, {0xFFFFFE13, 1, 0x34},                       // FRC
		{0xFFFFFE14, 1, 0x56}, {0xFFFFFE15, 1, 0x78},                       // OCRA
		{0xFFFFFF00, 4, 7}, {0xFFFFFF04, 4, 1000},                          // DVSR, DVDNT: 32/32
		{0xFFFFFF80, 4, 0x06001000}, {0xFFFFFF84, 4, 0x06002000}, {0xFFFFFF88, 4, 0x123},   // SAR0, DAR0, TCR0
		{0xFFFFFEE2, 2, 0x5600},                                            // IPRA
		{0xFFFFFFE8, 4, 0xA55A0055},                                        // WCR, with the BSC's write key
		{0xFFFFFE92, 1, 0x08},                                              // CCR: two-way mode, so C0000000 is RAM
		{0xC0000100, 4, 0x89ABCDEF},                                        // the data array
		{0x60000100, 4, 0x00001234},                                        // the address array, entry 10H of way 0
		{0x25C00000, 2, 0x8000},                                            // VDP1: a list of the draw end command
		{0x25D00004, 2, 0x0001},                                            // PTMR: draw it now
		{0x25B00400, 2, 0x000F},                                            // SCSP MVOL
		{0x25B00412, 2, 0x1234},                                            // DMEA, write-only: it reads 0, the store keeps it
		{0x25B00002, 2, 0x1234},                                            // slot 0's SA low
		{0x25FE0088, 4, 0}, {0x25FE008C, 4, 0x13572468}, {0x25FE0088, 4, 0},   // the SCU DSP's data RAM, address 0
		{0x25890008, 2, 0xFFFC},                                            // HIRQ: clear CMOK and DRDY
		// The drive reads the disc first: 02 answers WAIT until it holds the TOC (spec/cdblock/play.md section 5). CR4's
		// read lets the reports replace the signature, and CR1 then reads status 1, PAUSE.
		{0x25890024, KIND_TOUCH, 0}, {0x25890018, KIND_POLL, 0x0100},
		{0x25890018, 2, 0x0200}, {0x2589001C, 2, 0}, {0x25890020, 2, 0}, {0x25890024, 2, 0},   // Get TOC
		{0x25890008, KIND_POLL, 0x0002},                                    // DRDY: the TOC waits at the data port
		{0x25F80002, KIND_TOUCH, 0},                                        // EXTEN: latches HCNT and VCNT
	};

	// Stable once the setup is done: what the program stores and what the core read before must be the same.
	const Read STABLE[] = {
		{0xFFFFFE12, 2, "FRC"},
		{0xFFFFFE14, 2, "OCRA"},
		{0xFFFFFE16, 1, "TCR"},
		{0xFFFFFE92, 1, "CCR"},
		{0xFFFFFE04, 1, "SSR"},
		{0xFFFFFE80, 1, "WTCSR"},
		{0xFFFFFF00, 4, "DVSR"},
		{0xFFFFFF04, 4, "DVDNT"},
		{0xFFFFFF10, 4, "DVDNTH"},
		{0xFFFFFF80, 4, "SAR0"},
		{0xFFFFFF88, 4, "TCR0"},
		{0xFFFFFEE0, 2, "ICR"},
		{0xFFFFFEE2, 2, "IPRA"},
		{0xFFFFFFE0, 4, "BCR1"},
		{0xFFFFFFE8, 4, "WCR"},
		{0xC0000100, 4, "data array"},
		{0x60000100, 4, "address array"},
		{0x25890008, 2, "CD HIRQ"},
		{0x2589000C, 2, "CD HIRQ mask"},
		{0x25890018, 2, "CD CR1"},
		{0x2589001C, 2, "CD CR2"},
		{0x25890020, 2, "CD CR3"},
		{0x25890024, 2, "CD CR4"},
		{0x25890000, 4, "CD data port, two words"},   // the program's longword takes the same two words the core saw
		{0x25F80008, 2, "VDP2 HCNT"},
		{0x25F8000A, 2, "VDP2 VCNT"},
		{0x25F80006, 2, "VDP2 VRSIZE"},
		{0x25D00010, 2, "VDP1 EDSR"},
		{0x25D00014, 2, "VDP1 COPR"},
		{0x25B00000, 2, "SCSP slot 0"},
		{0x25B00002, 2, "SCSP SA"},
		{0x25B00400, 2, "SCSP $400"},
		{0x25B00412, 2, "SCSP DMEA"},
		{0x25B00404, 2, "SCSP MIDI"},
		{0x25B00408, 2, "SCSP CA"},
		{0x25FE008C, 4, "SCU DSP data port"},
		{0x25FE007C, 4, "SCU DSTA"},
		{0x20100063, 1, "SMPC SF"},
		{0x20100075, 1, "SMPC PDR1"},
	};

	// Compared with the SH-2's own read at the same instant: TVSTAT moves with the beam.
	const Read POINT[] = {
		{0x25F80004, 2, "VDP2 TVSTAT"},
		{0x25F80004, 1, "VDP2 TVSTAT high byte"},
		{0x25F80008, 2, "VDP2 HCNT"},
		{0x25890024, 2, "CD CR4"},
		{0x25890000, 2, "CD data port"},
		{0x25818000, 4, "CD data port on the A-bus"},
		{0x25FE008C, 4, "SCU DSP data port"},
		{0x25FE0080, 4, "SCU DSP PCP"},
		{0x25B00408, 2, "SCSP CA"},
		{0x20100063, 1, "SMPC SF"},
		{0xFFFFFE12, 2, "FRC"},
		{0xFFFFFE04, 1, "SSR"},
		{0xC0000100, 4, "data array"},
		{0x60000100, 4, "address array"},
		{0x25D00014, 2, "VDP1 COPR"},
	};

	int failures = 0;
	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	// A two-pass assembler of the SH-2 instructions the test program needs (SH-1/SH-2 software manual, section 6).
	struct Asm
	{
		std::vector<uint16_t> code;
		std::map<std::string, size_t> labels;
		struct Fix { size_t at; std::string label; uint16_t base; int bits; };
		std::vector<Fix> fixes;
		std::vector<std::pair<size_t, uint32_t>> literals;     // {instruction, value}

		void op(uint16_t w) { code.push_back(w); }
		void label(const std::string& name) { labels[name] = code.size(); }
		void branch(uint16_t base, int bits, const std::string& to) { fixes.push_back({code.size(), to, base, bits}); op(0); }
		void bt(const std::string& to) { branch(0x8900, 8, to); }
		void bra(const std::string& to) { branch(0xA000, 12, to); op(0x0009); }
		void loadLong(int n, uint32_t value) { literals.push_back({code.size(), value}); op(static_cast<uint16_t>(0xD000 | (n << 8))); }

		std::vector<uint8_t> link(std::vector<uint8_t>& rom)
		{
			const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(code.size()) + 3) & ~3u;
			for(size_t i = 0; i < literals.size(); i++)
			{
				const uint32_t at = CODE_AT + 2 * static_cast<uint32_t>(literals[i].first);
				const uint32_t lit = poolAt + 4 * static_cast<uint32_t>(i);
				code[literals[i].first] |= static_cast<uint16_t>((lit - ((at & ~3u) + 4)) / 4);
				for(int b = 0; b < 4; b++) rom[lit + b] = static_cast<uint8_t>(literals[i].second >> (24 - 8 * b));
			}
			for(const Fix& f : fixes)
			{
				const int disp = static_cast<int>(labels.at(f.label)) - static_cast<int>(f.at) - 2;
				code[f.at] = static_cast<uint16_t>(f.base | (disp & ((1 << f.bits) - 1)));
			}
			for(size_t i = 0; i < code.size(); i++)
			{
				rom[CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
				rom[CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i]);
			}
			return rom;
		}
	};

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		for(int b = 0; b < 4; b++) rom[at + b] = static_cast<uint8_t>(v >> (24 - 8 * b));
	}

	// MOV.L @Rm+,Rn; TST Rm,Rn; CMP/EQ #imm,R0; the stores and loads of the three sizes; EXTU; ADD #imm,Rn.
	uint16_t movlPost(int n, int m) { return static_cast<uint16_t>(0x6006 | (n << 8) | (m << 4)); }
	uint16_t movLoad(int size, int n, int m) { return static_cast<uint16_t>((size == 1 ? 0x6000 : size == 2 ? 0x6001 : 0x6002) | (n << 8) | (m << 4)); }
	uint16_t movStore(int size, int n, int m) { return static_cast<uint16_t>((size == 1 ? 0x2000 : size == 2 ? 0x2001 : 0x2002) | (n << 8) | (m << 4)); }
	uint16_t tst(int n, int m) { return static_cast<uint16_t>(0x2008 | (n << 8) | (m << 4)); }
	uint16_t cmpEqImm(uint32_t imm) { return static_cast<uint16_t>(0x8800 | (imm & 0xFF)); }
	uint16_t extu(int size, int n, int m) { return static_cast<uint16_t>((size == 1 ? 0x600C : 0x600D) | (n << 8) | (m << 4)); }

	// R8 walks the tables, R9 the results. Setup, ready, wait for GO, read and store, done, loop.
	std::vector<uint8_t> makeRom()
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);

		uint32_t at = SETUP_AT;
		for(const Setup& s : SETUP) { putLong(rom, at, s.at); putLong(rom, at + 4, s.kind); putLong(rom, at + 8, s.value); at += 12; }
		putLong(rom, at, 0);
		at = READS_AT;
		for(const Read& r : STABLE) { putLong(rom, at, r.at); putLong(rom, at + 4, r.size); at += 8; }
		putLong(rom, at, 0);

		Asm a;
		a.loadLong(8, SETUP_AT);
		a.label("setup");
		a.op(movlPost(1, 8));                    // address
		a.op(tst(1, 1));
		a.bt("ready");
		a.op(movlPost(0, 8));                    // kind
		a.op(movlPost(4, 8));                    // value
		a.op(cmpEqImm(KIND_POLL)); a.bt("poll");
		a.op(cmpEqImm(1)); a.bt("wb");
		a.op(cmpEqImm(2)); a.bt("ww");
		a.op(cmpEqImm(KIND_TOUCH)); a.bt("touch");
		a.op(movStore(4, 1, 4)); a.bra("setup");
		a.label("wb"); a.op(movStore(1, 1, 4)); a.bra("setup");
		a.label("ww"); a.op(movStore(2, 1, 4)); a.bra("setup");
		a.label("touch"); a.op(movLoad(2, 0, 1)); a.bra("setup");
		a.label("poll"); a.op(movLoad(2, 0, 1)); a.op(tst(0, 4)); a.bt("poll"); a.bra("setup");
		a.label("ready");
		a.loadLong(1, READY_AT | 0x20000000);
		a.loadLong(0, 1);
		a.op(movStore(4, 1, 0));
		a.loadLong(1, GO_AT | 0x20000000);
		a.label("wait");
		a.op(movLoad(4, 0, 1));
		a.op(tst(0, 0));
		a.bt("wait");
		a.loadLong(8, READS_AT);
		a.loadLong(9, RESULTS_AT | 0x20000000);
		a.label("read");
		a.op(movlPost(1, 8));
		a.op(tst(1, 1));
		a.bt("done");
		a.op(movlPost(0, 8));
		a.op(cmpEqImm(1)); a.bt("rb");
		a.op(cmpEqImm(2)); a.bt("rw");
		a.op(movLoad(4, 4, 1)); a.bra("store");
		a.label("rb"); a.op(movLoad(1, 4, 1)); a.op(extu(1, 4, 4)); a.bra("store");
		a.label("rw"); a.op(movLoad(2, 4, 1)); a.op(extu(2, 4, 4)); a.bra("store");
		a.label("store");
		a.op(movStore(4, 9, 4));
		a.op(static_cast<uint16_t>(0x7000 | (9 << 8) | 4));    // ADD #4,R9
		a.bra("read");
		a.label("done");
		a.loadLong(1, DONE_AT | 0x20000000);
		a.loadLong(0, 1);
		a.op(movStore(4, 1, 0));
		a.label("end");
		a.bra("end");
		return a.link(rom);
	}

	uint32_t readLongCore(uint32_t at)
	{
		const std::vector<uint8_t> b = readMemory(at, 4);
		return static_cast<uint32_t>(b[0]) << 24 | b[1] << 16 | b[2] << 8 | b[3];
	}

	uint32_t value(const std::vector<uint8_t>& b)
	{
		uint32_t v = 0;
		for(uint8_t x : b) v = (v << 8) | x;
		return v;
	}

	// Runs frames until the work RAM word at `flag` is non-zero; false past `limit` frames.
	bool runUntil(Session& s, uint32_t flag, int limit)
	{
		for(int i = 0; i < limit; i++)
		{
			s.run(1);
			if(readLongCore(flag) != 0) return true;
		}
		return false;
	}

	// The SH-2's own read of the address, on the machine kept and put back: what a program's read would give now.
	uint32_t programRead(const Read& r, Cpu which)
	{
		const std::vector<uint8_t> before = saveState();
		saturn::Sh2& c = which == Cpu::Master ? *cpu : *cpuSlave;
		const uint32_t v = r.size == 1 ? c.readByte(r.at) : r.size == 2 ? c.readWord(r.at) : c.readLong(r.at);
		loadState(before);
		return v;
	}

	// Where the read named `what` is in STABLE.
	size_t stableAt(const std::string& what)
	{
		for(size_t i = 0; i < sizeof STABLE / sizeof STABLE[0]; i++)
			if(what == STABLE[i].what) return i;
		return 0;
	}

	void checkPoint(const std::string& when)
	{
		const int before = failures;
		for(const Read& r : POINT)
		{
			for(Cpu which : {Cpu::Master, Cpu::Slave})
			{
				// The slave's own areas only: the bus's registers are the same for both.
				if(which == Cpu::Slave && r.at < 0x60000000) continue;
				const uint32_t core = value(readMemory(r.at, r.size, which));
				const uint32_t program = programRead(r, which);
				if(core != program)
				{
					char text[160];
					std::snprintf(text, sizeof text, "%s, %s (%s): core %08X, program %08X", when.c_str(), r.what,
						which == Cpu::Master ? "master" : "slave", core, program);
					check(false, text);
				}
			}
		}
		check(failures == before, when + ": the core and the SH-2 read the same");
	}

	void readEverything()
	{
		for(const Read& r : STABLE) readMemory(r.at, r.size);
		for(const Read& r : POINT)
		{
			readMemory(r.at, r.size, Cpu::Master);
			if(r.at >= 0x60000000) readMemory(r.at, r.size, Cpu::Slave);
		}
		for(const Region& r : memoryMap())
		{
			const size_t len = r.size < r.store ? r.size : r.store;
			readMemory(r.start, len, Cpu::Master);
			if(r.perCpu) readMemory(r.start, len, Cpu::Slave);
		}
	}

	// One session from power-on: the setup, then READ_FRAMES more, the state at the end. `go` lets the program read
	// from the second of them; `look` reads everything at every frame boundary; `effect` makes one real read (the
	// controls).
	std::vector<uint8_t> session(Session& s, const LoadOptions& opts, bool go, bool look, int effect)
	{
		s.load(opts);
		runUntil(s, READY_AT, SETUP_FRAMES);
		for(int f = 0; f < READ_FRAMES; f++)
		{
			if(look) readEverything();
			if(go && f == 1) writeMemory(GO_AT, {0, 0, 0, 1});
			if(f == 1 && effect == 1) bus.readWord(0x05890000);   // a word off the CD block's data port
			if(f == 1 && effect == 2) bus.readWord(0x05890024);   // CR4 read: the response is read
			if(f == 1 && effect == 3) bus.readLong(0x05FE008C);   // the DSP's data port moves its address on
			s.run(1);
		}
		return saveState();
	}
}

int main(int argc, char* argv[])
{
	if(argc < 2)
	{
		std::printf("usage: peek <workdir>\n");
		return 1;
	}
	const std::string work = argv[1];
	std::filesystem::create_directories(work);
	const std::string romPath = work + "/peek-rom.bin", isoPath = work + "/peek-disc.iso";
	{
		const std::vector<uint8_t> rom = makeRom(), iso(ISO_SECTORS * ISO_SECTOR_BYTES, 0);
		std::ofstream r(romPath, std::ios::binary), d(isoPath, std::ios::binary);
		r.write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
		d.write(reinterpret_cast<const char*>(iso.data()), static_cast<std::streamsize>(iso.size()));
		if(!r || !d) { std::printf("cannot write in %s\n", work.c_str()); return 1; }
	}
	LoadOptions opts;
	opts.bios = romPath;
	opts.disc = isoPath;

	Session s;
	s.load(opts);
	check(runUntil(s, READY_AT, SETUP_FRAMES), "the test program set the chips up");
	checkPoint("after the setup");

	// The core reads before the program does; both look at the same instant, as the program reads nothing until GO.
	std::vector<uint32_t> core;
	for(const Read& r : STABLE) core.push_back(value(readMemory(r.at, r.size)));
	std::vector<uint32_t> twice;
	for(const Read& r : STABLE) twice.push_back(value(readMemory(r.at, r.size)));
	check(core == twice, "a second read gives what the first gave: nothing was taken");
	writeMemory(GO_AT, {0, 0, 0, 1});
	check(runUntil(s, DONE_AT, READ_FRAMES), "the test program read and stored every register");
	for(size_t i = 0; i < core.size(); i++)
	{
		const uint32_t stored = readLongCore(RESULTS_AT + static_cast<uint32_t>(4 * i));
		char text[160];
		std::snprintf(text, sizeof text, "%s at %08X: core %08X, the program stored %08X", STABLE[i].what, STABLE[i].at, core[i], stored);
		check(stored == core[i], text);
	}
	checkPoint("after the program's reads");

	// Control of the old rule (the register store, #7): it disagrees where the chip computes the bit at the read.
	const uint32_t hcnt = core[stableAt("VDP2 HCNT")];
	check(bus.vdp2Regs[0x08] != static_cast<uint8_t>(hcnt >> 8) || bus.vdp2Regs[0x09] != static_cast<uint8_t>(hcnt),
		"control: HCNT's store is not what a program reads");
	check(bus.scspRam[0x412] != static_cast<uint8_t>(programRead({0x25B00412, 1, ""}, Cpu::Master)),
		"control: the SCSP's store keeps DMEA, which reads 0");

	// A run read at every frame ends as one nobody looked at, byte for byte.
	const std::vector<uint8_t> plain = session(s, opts, true, false, 0);
	check(session(s, opts, true, true, 0) == plain, "a run read at every frame ends in the state of one nobody looked at");
	// The controls: the program waits, so what a real read takes stays in the state.
	const std::vector<uint8_t> waiting = session(s, opts, false, false, 0);
	check(session(s, opts, false, true, 0) == waiting, "the same with the program waiting");
	const char* effects[] = { "", "the CD data port's real read", "CR4's real read", "the DSP data port's real read" };
	for(int e = 1; e <= 3; e++)
		check(session(s, opts, false, true, e) != waiting, std::string("control: ") + effects[e] + " is found");

	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
