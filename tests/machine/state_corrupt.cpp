/**
 *    Name:         state_corrupt.cpp
 *    Description:  A save state as untrusted input (#131): a machine with a disc, a backup cartridge and the sound CPU,
 *                  and for every index, count, position and length a chip later takes from its state, a state with
 *                  that field out of range, its buffer one element short or its length made up. Each load must be
 *                  refused with StateError and leave the machine's state byte for byte as it was; the same machine's
 *                  own state loads, before and after them all. No Sega code or disc: the BIOS is a loop written here
 *                  and the disc is zeros.
 *                  The control is a build with StateIo::require made to check nothing: every case is then accepted
 *                  (the bad value is in the machine), and `--use NAME` runs a field on what it loaded, where an
 *                  AddressSanitizer build reports the access.
 *    Usage:        test_machine_state_corrupt DIR [--use NAME]
 *    Version:      0.1.4
 *    Created:      02-12-2026
 *    Modified:     26-12-2026 (#319: the SCSP slot's loop mode and envelope segment), 10-12-2026 (#195: the SCSP's sound clock and DMA share; #172: the VDP1 walk's count at its limit)
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"
#include "machine/state_io.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scsp/scsp.h"
#include "scu/scu.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace
{
	using namespace saturn;
	using namespace saturn::machine;

	// The boot ROM's size and where the loop sits, past the vectors; power-on takes the PC from vector 0 and the SP
	// from vector 1 (SH7604 manual, table 4.4). BRA to itself is AFFEH, NOP 0009H (tables 2.12-2.16).
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100;
	constexpr uint32_t RESET_SP = 0x06100000;
	constexpr uint16_t BRA_SELF = 0xAFFE;
	constexpr uint16_t NOP = 0x0009;
	// The disc: a loose image of this many 2048-byte sectors of zeros.
	constexpr size_t DISC_SECTORS = 300;
	constexpr int FRAMES = 3;
	// The master's PC history, as machine.cpp sizes it.
	constexpr size_t HISTORY_ENTRIES = 64;
	// A length no file holds.
	constexpr uint64_t MADE_UP_LENGTH = 0x4000000000000000ull;

	std::string discPath;

	void powerOn(int frames)
	{
		build();
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		const uint8_t vectors[8] = { 0, 0, CODE_AT >> 8, CODE_AT & 0xFF, RESET_SP >> 24, (RESET_SP >> 16) & 0xFF, 0, 0 };
		std::memcpy(rom.data(), vectors, sizeof vectors);
		rom[CODE_AT] = BRA_SELF >> 8; rom[CODE_AT + 1] = BRA_SELF & 0xFF;
		rom[CODE_AT + 2] = NOP >> 8; rom[CODE_AT + 3] = NOP & 0xFF;
		applyBios("state_corrupt.bin", rom.data(), rom.size());
		cartOverride = Cartridge::BACKUP_512K;
		reader = loadDiscFromCue(discPath);	// mounts the disc, and the cartridge with it
		for(int f = 0; f < frames; f++) runFrame();
		m68k = std::make_unique<M68k>(&bus);	// as SNDON leaves it
	}

	struct Case
	{
		std::string name;
		std::function<std::vector<uint8_t>()> bad;	// the corrupted state; the machine is left as it was
	};
	std::vector<Case> cases;

	// A state saved with `v` at `value`.
	template<class T, class V>
	std::vector<uint8_t> savedWith(T& v, V value)
	{
		const T old = v;
		v = static_cast<T>(value);
		std::vector<uint8_t> state = saveState();
		v = old;
		return state;
	}

	// A state saved with the container at `size` elements. Cutting and growing back keeps the vector's storage, so
	// the pointers into it (the cartridge's) stay good.
	template<class C>
	std::vector<uint8_t> savedSized(C& v, size_t size)
	{
		const C old = v;
		v.resize(size);
		std::vector<uint8_t> state = saveState();
		v.resize(old.size());
		std::copy(old.begin(), old.end(), v.begin());
		return state;
	}

	// The first byte where two states part.
	size_t firstDifference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
	{
		size_t i = 0;
		while(i < a.size() && i < b.size() && a[i] == b[i]) i++;
		return i;
	}

// A field out of range: `ref` read when the case runs, since the machine's objects are made by powerOn.
#define BAD(name, ref, value) cases.push_back({ name, [] { return savedWith(ref, value); } })
// A buffer one element short, and one long.
#define SHORT(name, ref) cases.push_back({ name " short", [] { return savedSized(ref, ref.size() - 1); } })
#define LONG(name, ref, size) cases.push_back({ name " long", [] { return savedSized(ref, size); } })
// Two fields, or a field and its setting, wrong together.
#define BOTH(name, ...) cases.push_back({ name, [] { __VA_ARGS__ } })

	void listSh2()
	{
		BAD("sh2 histIdx", cpu->histIdx, 16);
		BAD("sh2 histIdx negative", cpu->histIdx, -1);
		BAD("slave histIdx", cpuSlave->histIdx, 16);
		BAD("sh2 icLastOff", cpu->icLastOff, 4096 - 15);
		BAD("sh2 icLastEntry", cpu->icLastEntry, 64);
		BAD("sh2 icLastWay", cpu->icLastWay, 4);
		BAD("sh2 frt shift", cpu->frt.shift, 40);
		BAD("sh2 wdt period", cpu->wdt.period, 3);
		BAD("sh2 rtc period", cpu->rtc.period, 3);
	}

	void listScuAndScheduler()
	{
		BAD("dsp pc", bus.scuDsp->pc, 256);
		BAD("dsp top", bus.scuDsp->top, 256);
		BAD("dsp jmpaddr", bus.scuDsp->jmpaddr, 256);
		BAD("dsp jmpaddr negative", bus.scuDsp->jmpaddr, -2);
		BAD("dsp data page", bus.scuDsp->dataRamPage, 4);
		BAD("dsp read address", bus.scuDsp->dataRamReadAddress, 64);
		BAD("dsp ct3", bus.scuDsp->ct[3], 64);
		BAD("scheduler lines negative", plan.lines, -1);
		BAD("scheduler lines over PAL's", plan.lines, SystemBus::FIELD_LINES_PAL + 1);
		BAD("scheduler line", plan.line, 100000);
		BOTH("scheduler event type", const auto old = plan.queue; plan.queue = { { EV_TYPES, 0 } };
			auto state = saveState(); plan.queue = old; return state;);
		LONG("scheduler queue", plan.queue, EV_TYPES + 1);
	}

	void listBus()
	{
		SHORT("vdp1 vram", bus.vdp1Vram);
		SHORT("vdp1 fb", bus.vdp1Fb);
		SHORT("vdp2 vram", bus.vdp2Vram);
		LONG("vdp2 vram", bus.vdp2Vram, bus.vdp2Vram.size() + 1);
		SHORT("cram", bus.cram);
		SHORT("vdp2 regs", bus.vdp2Regs);
		SHORT("vdp1 regs", bus.vdp1Regs);
		LONG("sprite window", bus.vdp2SpriteWin, 704 * 512 + 1);
		SHORT("scu interrupts", bus.scuInts);
		BAD("scu interrupt bit", bus.scuInts[0].bit, 32);
		BOTH("scu dma level", bus.scuDmaRuns.push_back({ 0, 3 }); auto state = saveState(); bus.scuDmaRuns.pop_back(); return state;);
		BAD("port kind", bus.ports[0].kind, CONTROLLER_6P + 1);
		BAD("connector kind", bus.tapConnectors[1][5].kind, 200);
		BAD("intback sent", bus.intbackStreamSent, bus.intbackStream.size() + 1);
		BAD("line cycles", bus.cyclesPerLine, 1);
		BAD("field lines", bus.linesPerFrame, 0);
		BAD("vdp2 timings", bus.vdp2TimingsPerCycle, 64);
		LONG("vdp2 write buffer", bus.vdp2WriteDone, VDP2_WRITE_BUFFER_WORDS + 1);
		BAD("midi fifo", bus.scsp.midiOutCount, 5);
		BAD("scsp sound clock", bus.scsp.phase68k, SystemBus::SCSP_M68K_CYCLES_PER_SAMPLE);   // #195: scspRun never steps past it
		BAD("scsp dma share", bus.scsp.stealFrac, 2.0);
	}

	void listCd()
	{
		SHORT("cd data", bus.cd->data);
		SHORT("cd partitions", bus.cd->part);
		SHORT("cd filters", bus.cd->filters);
		SHORT("cd toc", bus.cd->toc.tracks);
		LONG("cd toc", bus.cd->toc.tracks, 102);
		LONG("cd free list", bus.cd->free, 201);
		BOTH("cd free buffer", const auto old = bus.cd->free; bus.cd->free = { 200 }; auto state = saveState(); bus.cd->free = old; return state;);
		BOTH("cd partition buffer", bus.cd->part[23] = { -1 }; auto state = saveState(); bus.cd->part[23].clear(); return state;);
		LONG("cd partition", bus.cd->part[0], 201);
		BAD("cd filter true", bus.cd->filters[0].connTrue, 24);
		BAD("cd filter false", bus.cd->filters[23].connFalse, -1);
		BAD("cd drive filter", bus.cd->driveConn, 24);
		BAD("cd first track", bus.cd->toc.first, 101);
		BAD("cd last track", bus.cd->toc.last, 101);
		BOTH("cd transfer buffer", const auto old = bus.cd->dt; bus.cd->dt.list = { 200 }; auto state = saveState(); bus.cd->dt = old; return state;);
		BOTH("cd transfer writing a virtual buffer", const auto old = bus.cd->dt; bus.cd->dt.list = { 0xFE }; bus.cd->dt.writing = true;
			auto state = saveState(); bus.cd->dt = old; return state;);
		LONG("cd transfer list", bus.cd->dt.list, 201);
		BAD("cd transfer position", bus.cd->dt.currentIdx, 5);
		BAD("cd transfer position negative", bus.cd->dt.currentIdx, -1);
		BOTH("cd transfer past its list", const auto old = bus.cd->dt; bus.cd->dt.active = true; bus.cd->dt.list.clear();
			bus.cd->dt.currentIdx = 0; bus.cd->dt.remaining = 1; auto state = saveState(); bus.cd->dt = old; return state;);
		BOTH("cd transfer past its sector", const auto old = bus.cd->dt; bus.cd->dt.active = true; bus.cd->dt.list = { 199 };
			bus.cd->dt.currentIdx = 0; bus.cd->dt.offWord = 1000; bus.cd->dt.remaining = 177; auto state = saveState(); bus.cd->dt = old; return state;);
		BOTH("cd transfer past the toc", const auto old = bus.cd->dt; bus.cd->dt.active = true; bus.cd->dt.list = { 0xFF };
			bus.cd->dt.currentIdx = 0; bus.cd->dt.offWord = 0xFFFFFFFF; bus.cd->dt.remaining = 2; auto state = saveState(); bus.cd->dt = old; return state;);
		BAD("cd transfer filter", bus.cd->dt.fnum, 24);
		BAD("cd fs partition", bus.cd->fls.pnum, 24);
		BAD("cd fs position", bus.cd->fls.pbufOffs, 2048);
		BAD("cd file count", bus.cd->fileInfoCount, 255);
	}

	void listVdp1()
	{
		BAD("vdp1 width", vdp1->width, 705);
		BAD("vdp1 width 0", vdp1->width, 0);
		BAD("vdp1 height", vdp1->height, 513);
		SHORT("vdp1 output", vdp1->fb);
		SHORT("vdp1 display bank", vdp1->_fbDisplay);
		LONG("vdp1 spare bank", vdp1->_fbTmp, vdp1->_fbTmp.size() + 1);
		BAD("vdp1 bank width", vdp1->_fbWidth, 4096);
		BAD("vdp1 bank height", vdp1->_fbHeight, 512);
		BAD("vdp1 interlace", vdp1->_interlaced, 0);
		BAD("vdp1 cram mode", vdp1->_cramMode, 4);
		BAD("vdp1 char width", vdp1->_charWidth, 505);
		BAD("vdp1 char height", vdp1->_charHeight, 256);
		BAD("vdp1 command count", vdp1->_drawGuard, VDP1_VRAM_TABLES + 1);   // the timed walk's limit (#172)
		// VRESO 11B in TVMD's low byte, and the VDP1 taller than the VDP2.
		BOTH("vdp1 over vdp2", const uint8_t tvmd = bus.vdp2Regs[1]; const auto fb = vdp1->fb; const auto height = vdp1->height;
			bus.vdp2Regs[1] = tvmd | 0x30; vdp1->height = 512; vdp1->fb.resize(vdp1->width * 512 * 4);
			auto state = saveState(); bus.vdp2Regs[1] = tvmd; vdp1->height = height; vdp1->fb = fb; return state;);
	}

	void listVdp2()
	{
		BAD("vdp2 width", vdp2->width, 705);
		BAD("vdp2 height", vdp2->height, 513);
		BAD("vdp2 height 0", vdp2->height, 0);
		SHORT("vdp2 frame", vdp2->fb);
		SHORT("vdp2 alpha", vdp2->_alpha);
		SHORT("vdp2 priorities", vdp2->priorities);
		SHORT("vdp2 shadow mask", vdp2->shadowOk);
		SHORT("vdp2 offsets", vdp2->_offsetTop);
		SHORT("vdp2 before offset", vdp2->fbBeforeOffset);
		SHORT("vdp2 images", vdp2->_images);
		BAD("vdp2 image screen", vdp2->_images[0].layer, 6);
		SHORT("vdp2 line colours", vdp2->_lncOfPixel);
		SHORT("vdp2 gradation dots", vdp2->_gradDots);
		SHORT("vdp2 gradation mask", vdp2->_gradOn);
		SHORT("vdp2 sprite mask", vdp2->spriteShown);
		SHORT("vdp2 sprite line colours", vdp2->spriteLineColor);
		BAD("vdp2 field", vdp2->_field, 2);
		BAD("vdp2 first line", vdp2->_fieldStart, -1);
		BAD("vdp2 line step", vdp2->_fieldStep, 0);
		BAD("vdp2 band count", vdp2->bandStep, 0);
		BAD("vdp2 band", vdp2->bandStart, 1);
		BAD("vdp2 forced field", vdp2->fieldForced, 2);
		LONG("vdp2 32-bit view", vdp2->_fb32, 704 * 512 + 1);
		LONG("vdp2 rotation latches", vdp2->_rotLatch, 513);
		BOTH("vdp2 rotation table", const auto old = vdp2->_rotLatch; vdp2->_rotLatch.assign(1, {}); vdp2->_rotLatch[0].p[1].which = 2;
			auto state = saveState(); vdp2->_rotLatch = old; return state;);
		BOTH("vdp2 rotation line colour", const auto old = vdp2->_rotLatch; vdp2->_rotLatch.assign(1, {}); vdp2->_rotLatch[0].p[0].lineColorCoef = 128;
			auto state = saveState(); vdp2->_rotLatch = old; return state;);
	}

	void listSoundAndCart()
	{
		BAD("scsp write position", bus.scspEngine->writePos, ScspEngine::CAP);
		BAD("scsp read position", bus.scspEngine->posRead, -1);
		BAD("scsp count", bus.scspEngine->count, ScspEngine::CAP + 1);
		BAD("scsp slot number", bus.scspEngine->slots[3].num, 40);
		BAD("scsp attenuation", bus.scspEngine->slots[0].att, 0x400);
		BAD("scsp attenuation negative", bus.scspEngine->slots[31].att, -1);
		BAD("scsp attack accumulator", bus.scspEngine->slots[0].attackAcc, 0x7FFFFFFF);
		BAD("scsp loop mode", bus.scspEngine->slots[0].lpctl, 4);
		BAD("scsp loop mode negative", bus.scspEngine->slots[31].lpctl, -1);
		BAD("scsp envelope segment", bus.scspEngine->slots[0].ecurp, 4);
		BAD("scsp mdl", bus.scspEngine->slots[0].mdl, 16);
		BAD("scsp isel", bus.scspEngine->slots[0].isel, 16);
		BAD("scsp imxl", bus.scspEngine->slots[0].imxl, 32);
		BAD("scsp fsft", bus.scspEngine->slots[0].fsft, 31);
		BAD("scsp lfo position", bus.scspEngine->slots[0].lfopos, 256);
		BAD("scsp vibrato wave", bus.scspEngine->slots[0].lfofmw, 4);
		BAD("scsp tremolo wave", bus.scspEngine->slots[0].lfoemw, 4);
		BAD("scsp vibrato sensitivity", bus.scspEngine->slots[0].lfofms, 0);
		BAD("scsp tremolo sensitivity", bus.scspEngine->slots[0].lfoems, -1);
		BAD("scsp iwa", bus.scspEngine->mpIwa[0], 32);
		BAD("scsp ewa", bus.scspEngine->mpEwa[127], 16);
		BAD("scsp masa", bus.scspEngine->mpMasa[0], 32);
		BAD("scsp cra", bus.scspEngine->mpCra[0], 64);
		BAD("scsp cdda write", bus.scspEngine->cddaNextEnt, static_cast<int>(sizeof(bus.scspEngine->cddaBuf)));
		BAD("scsp cdda write unaligned", bus.scspEngine->cddaNextEnt, 1);
		BAD("scsp cdda pending", bus.scspEngine->cddaRemaining, static_cast<int>(sizeof(bus.scspEngine->cddaBuf)) + 4);
		BAD("scsp cdda pending unaligned", bus.scspEngine->cddaRemaining, 2);
		BAD("scsp rbl", bus.scspEngine->dspRbl, 4);
		BAD("scsp rbp", bus.scspEngine->dspRbp, 0x80);
		BAD("68000 interrupt mask", m68k->cpu->regs.intmask, 8);
		SHORT("cartridge", cart->buf);
		LONG("cartridge", cart->buf, cart->buf.size() + 1);
	}

	// What has no name outside its file, or can't be written through its type: found in the state's bytes.
	void listBytes()
	{
		// walkMachine's statics: the tag "machine" (its length and its letters), framesEmulated, fieldLines.
		BOTH("machine field lines", auto state = saveState(); const std::string tag = "machine";
			const auto at = std::search(state.begin(), state.end(), tag.begin(), tag.end());
			const size_t lines = static_cast<size_t>(at - state.begin()) + tag.size() + sizeof(int64_t);
			const int32_t bad = 0x40000000; std::memcpy(&state[lines], &bad, sizeof bad); return state;);
		// Then fieldCycles, masterAhead, slaveAhead, remainder68k, m68kDied and pcHistory's length.
		BOTH("machine history length", auto state = saveState(); const std::string tag = "system_bus";
			const std::string machineTag = "machine";
			const auto at = std::search(state.begin(), state.end(), machineTag.begin(), machineTag.end());
			uint64_t length = 0; size_t i = static_cast<size_t>(at - state.begin());
			for(; i + sizeof length < state.size(); i++) { std::memcpy(&length, &state[i], sizeof length); if(length == HISTORY_ENTRIES) break; }
			length = HISTORY_ENTRIES - 1; std::memcpy(&state[i], &length, sizeof length); return state;);
		// A bool's byte: where two states part when only it changes.
		BOTH("bool as 2", const bool old = bus.backupDirty; bus.backupDirty = false; const auto off = saveState();
			bus.backupDirty = true; auto state = saveState(); bus.backupDirty = old; state[firstDifference(off, state)] = 2; return state;);
		// A length no file holds, where the sprite window's is.
		BOTH("made up length", const auto old = bus.vdp2SpriteWin; bus.vdp2SpriteWin.clear(); const auto none = saveState();
			bus.vdp2SpriteWin.assign(1, 0); auto state = saveState(); bus.vdp2SpriteWin = old;
			const uint64_t n = MADE_UP_LENGTH; std::memcpy(&state[firstDifference(none, state)], &n, sizeof n); return state;);
		BOTH("cut state", auto state = saveState(); state.resize(state.size() / 2); return state;);
	}

	// The opposite case (#159): the master's PC history count wraps, so a state with any value of it loads. It lies
	// after the history's length (64) and its entries.
	std::vector<uint8_t> savedWithHistoryCount(uint32_t count)
	{
		std::vector<uint8_t> state = saveState();
		const std::string tag = "machine";
		size_t i = static_cast<size_t>(std::search(state.begin(), state.end(), tag.begin(), tag.end()) - state.begin());
		uint64_t length = 0;
		for(; i + sizeof length < state.size(); i++) { std::memcpy(&length, &state[i], sizeof length); if(length == HISTORY_ENTRIES) break; }
		std::memcpy(&state[i + sizeof length + HISTORY_ENTRIES * sizeof(int32_t)], &count, sizeof count);
		return state;
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	void run(const Case& c)
	{
		const std::vector<uint8_t> bad = c.bad();
		const std::vector<uint8_t> before = saveState();
		if(bad == before) { check(false, c.name + ": the corrupted state is the good one, so the case tests nothing"); return; }
		try
		{
			loadState(bad);
			check(false, c.name + ": accepted");
			loadState(before);
		}
		catch(const StateError& e)
		{
			check(saveState() == before, c.name + ": refused (" + e.what() + "), the machine as it was");
		}
	}
}

int main(int argc, char** argv)
{
	if(argc < 2) { std::fprintf(stderr, "usage: %s DIR [--use NAME]\n", argv[0]); return 2; }
	discPath = std::string(argv[1]) + "/state_corrupt.iso";
	{
		std::ofstream disc(discPath, std::ios::binary);
		const std::vector<char> sector(2048, 0);
		for(size_t i = 0; i < DISC_SECTORS; i++) disc.write(sector.data(), static_cast<std::streamsize>(sector.size()));
		if(!disc) { std::fprintf(stderr, "can't write %s\n", discPath.c_str()); return 2; }
	}
	// The control a refusal needs: a state saved before the first frame, where the frame's counts are still 0, loads.
	powerOn(0);
	const std::vector<uint8_t> unrun = saveState();
	try { loadState(unrun); check(saveState() == unrun, "a state saved before the first frame loads"); }
	catch(const StateError& e) { check(false, std::string("a state saved before the first frame: refused (") + e.what() + ")"); }
	powerOff();
	powerOn(FRAMES);
	listSh2();
	listScuAndScheduler();
	listBus();
	listCd();
	listVdp1();
	listVdp2();
	listSoundAndCart();
	listBytes();

	if(argc > 3 && std::string(argv[2]) == "--use")
	{
		// The control's second half: the corrupted field loaded and then used.
		for(const Case& c : cases)
		{
			if(c.name != argv[3]) continue;
			loadState(c.bad());
			std::printf("loaded %s, running a frame\n", argv[3]);
			std::fflush(stdout);
			for(int f = 0; f < FRAMES; f++)
			{
				runFrame();
				bool displayOff = false;
				std::string error;
				composeFrame(displayOff, error);
			}
			std::printf("the frames ran\n");
			return 0;
		}
		std::fprintf(stderr, "no case named %s\n", argv[3]);
		return 2;
	}

	// The control of every case: the machine's own state loads, and loads to itself.
	const std::vector<uint8_t> good = saveState();
	loadState(good);
	check(saveState() == good, "the machine's own state loads");
	for(const Case& c : cases) run(c);
	loadState(good);
	check(saveState() == good, "and loads after every refusal");
	// A count past 2^31 and one about to wrap: loaded, saved back the same, and still so after a frame.
	for(const uint32_t count : { 0x80000005u, 0xFFFFFFF0u })
	{
		const std::string what = "a master PC history count of " + std::to_string(count);
		const std::vector<uint8_t> far = savedWithHistoryCount(count);
		try
		{
			loadState(far);
			check(far != good && saveState() == far, what + " loads");
			runFrame();
			const std::vector<uint8_t> on = saveState();
			loadState(on);
			check(saveState() == on, what + ", a frame later, loads too");
		}
		catch(const StateError& e) { check(false, what + ": refused (" + e.what() + ")"); }
		loadState(good);
	}
	runFrame();
	const std::vector<uint8_t> later = saveState();
	loadState(good);
	loadState(later);
	check(saveState() == later, "a state a frame later loads too");
	// A machine without the sound CPU and without a CD: the load makes both, and refuses a bad one of the new CD's.
	const std::vector<uint8_t> badNew = savedWith(bus.cd->driveConn, 24);
	m68k.reset();
	bus.cd.reset();
	const std::vector<uint8_t> bare = saveState();
	try { loadState(badNew); check(false, "a bad CD made by the load: accepted"); }
	catch(const StateError&) { check(saveState() == bare, "a bad CD made by the load: refused, the machine as it was"); }
	loadState(good);
	check(saveState() == good, "the CD and the sound CPU come back from a good state");

	std::printf("%zu cases\n", cases.size());
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
