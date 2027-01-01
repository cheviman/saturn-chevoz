/**
 *    Name:         machine.cpp
 *    Description:  The emulated console as one machine (machine.h), moved out of headless.cpp as it was (#88).
 *    Version:      0.4.32
 *    Created:      29-11-2026
 *    Modified:     30-12-2026 (0.4.32: #388, a running slave gets its turn though the master makes no access), 28-12-2026 (0.4.31: #372, a counted wait taken in one go, and its slave spared the turns; 0.4.30: #378, the two SH-2s take turns inside the segment), 26-12-2026 (0.4.29: #348, a SYSRES keeps the SCI's lines; 0.4.28: #304, FBCR taken at the change; 0.4.27: #307, no average shares to clear for a stopped slave; 0.4.26: #93, insertDisc, insideFolder for the libretro core's .m3u, a disc taken out stays out over a SYSRES, and an image with no sector refused), 22-12-2026 (0.4.25: #328, which SH-2 runs, and the ring's watch over a SYSRES), 21-12-2026 (0.4.22: #299, the drive's second disc, kept across a SYSRES; readDisc out of loadDiscFromCue; 0.4.17: #256, a SYSRES hands the SCSP's samples not yet drained to the new engine;
 *                  0.4.18: #266, a state loaded where it is, uncopied, and saved into a stream reserved once; 0.4.19: #267, the doorbell burst's cycles come off the slave's part of the segment; 0.4.20: #269, a SYSRES keeps SETTIME's day of the week; 0.4.21: #171, EV_SMPC dispatched, a SYSRES's power-on at its cycle; 0.4.23: #295, the Action Replay's DRAM cleared and its flash's modes left at power-on; 0.4.24: #261, biosHash and fnv1a are machine.h's, a recording names the BIOS by them),
 *                  18-12-2026 (0.4.16: #297, V-Blank-OUT's interrupt before its line 0), 13-12-2026 (#232: a SYSRES keeps OREG31, its code, for the boot ROM it starts; #251: and the SCSP's and SCU DSP's hooks;
 *                  0.4.12: #233, a path that is neither a disc nor a folder is refused, not taken as its folder;
 *                  0.4.13: #164, the debugging core's frame hooks; 0.4.14: cheviman/saturn-fullset#688, the doorbell burst's slave steps
 *                  through them; 0.4.15: #212, the VDP1 change past V-Blank-OUT)
 *    Author:       Sebastian Toyos
 */

#include "machine/machine.h"
#include "machine/host_text.h"
#include "machine/state_io.h"
#include "scsp/ring_watch.h"
#include "system_bus/write_record.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "headless/disc_folder.h"
#include "headless/mcp_files.h"
#include "machine/chd_disc.h"

#include <iostream>
#include <fstream>
#include <sstream>
#include <map>
#include <filesystem>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <new>

namespace fs = std::filesystem;

namespace saturn
{
namespace machine
{
	// ============================================================================
	//   GLOBAL STATE AND TIMING CONSTANTS (ported from index.html as is).
	//   Every variable of the machine's state here goes back to its start in powerOff() (#130): one added here is
	//   added there.
	// ============================================================================
	SystemBus bus;
	Scheduler plan;
	std::unique_ptr<Sh2> cpu;
	std::unique_ptr<Sh2> cpuSlave;
	Vdp2* vdp2 = nullptr;
	// The thread the frames are composed on (#162); it starts at the first frame composed apart and ends in powerOff().
	static vdp2_worker::FrameComposer composer;
	Vdp1* vdp1 = nullptr;
	bool biosLoaded = false;
	std::unique_ptr<M68k> m68k;
	std::unique_ptr<CdReader> reader;     // the disc must outlive the run
	std::unique_ptr<CdReader> driveDisc;  // the drive's second disc (#299), as long
	std::unique_ptr<Cartridge> cart;      // same for the cartridge (bus.putCartridge keeps a pointer)
	int64_t framesEmulated = 0;
	FrameHooks* frameHooks = nullptr;
	FrameHooks* frameObserver = nullptr;

	static const int32_t HISTORY_PC_SIZE = 64;
	static std::vector<int32_t> pcHistory(HISTORY_PC_SIZE, 0);
	// Counts every master step and wraps: a multiple of the ring's size, so the next slot stays right. Signed, it
	// passed 2^31 before Daytona USA's frame 7800 and the state's own load refused it (#159).
	static uint32_t historyPcWritten = 0;

	static const int32_t HZ_AUDIO = 44100;
	static const int32_t HZ_M68K = HZ_AUDIO * SystemBus::SCSP_M68K_CYCLES_PER_SAMPLE;


	// The field in progress (#60): its lines and its SH-2 cycles, from the bus (latchFieldTiming) as the frame
	// starts, by region and HRESO. They used to be a constant per region (447,443 and 537,482 cycles), agreeing
	// with neither the bus's lines nor the console.
	static int32_t fieldLines = 0;
	static int64_t fieldCycles = 0;
	// What each SH-2 ran past the last segment's end, charged to the next segment (#60). An instruction, or a dry
	// jump, can end past the segment; that overshoot was never charged, so the CPU ran more cycles a field than
	// the field has: 447,522.99 against the 447,443 it was given, measured with sdk/tests/field_length.
	static int64_t masterAhead = 0;
	static int64_t slaveAhead = 0;
	// Inside a segment only: where the master stood at the last of the turns the slave was spared (stepsBlock, #372), 0
	// for none, and the slave's cycles as the master's turn started.
	static int64_t slaveOwes = 0;
	static int64_t slaveTurnFrom = 0;

	RegionInfo REGIONS_ntsc;
	RegionInfo REGIONS_pal;

	const RegionInfo& currentRegion()
	{
		return bus.isPal() ? REGIONS_pal : REGIONS_ntsc;
	}

	static const int32_t CD_SECTORS_PER_SEC = 150;
	static double remainder68k = 0;
	bool m68kDied = false;

	// The SH-2s see the SCSP at sample grain (#201): every segment ends at the next sample, so the chip steps between
	// the CPUs' cycles. False cuts the segments at the scheduler's events only, as before #201: the tests' control.
	bool scspSampleGrain = true;

	// A wait that counts its looks is taken in one go, and the slave in one is spared the turns that would only count
	// (#372). False runs every pass of it: the tests' control.
	bool countedWaits = true;

	// The most the master runs ahead of a running slave while it makes no access on the bus, in SH-2 cycles (#388).
	// The two run at once on the chip, and what one does to the other needs no bus cycle of the reader: a doorbell
	// raises FTCSR's ICF, which the master reads on the chip. With turns given after the master's accesses only, a
	// master in a cached loop read that flag before the slave had run at all: in saturn-fullset's notify_lost none of
	// 2,048 doorbells fell before the read, and all but one after the window. At 48, 16 fall before the read and 137
	// inside the window there; with turns an instruction apart, 22 and 154; at 64, 9 and 139. It costs 1 to 8 % more
	// turns in six games. A large value leaves the turns by accesses alone: the tests' control.
	int64_t slaveLeadMost = 48;

	// The SH-2 cycles from the clock's position to the SCSP's next sample: the cycle at which advancePeripherals's
	// count of the 68000's clock reaches the sample's end (the chip's samples are on that clock since #195). At least 1,
	// so a remainder the doubles left a hair short of a whole sample ends in a 1-cycle segment and not in an empty one.
	static int64_t cyclesToNextSample()
	{
		const double hz = static_cast<double>(bus.clockHz());
		const double left68k = static_cast<double>(SystemBus::SCSP_M68K_CYCLES_PER_SAMPLE - bus.scsp.phase68k) - remainder68k;
		const double cycles = std::ceil(left68k * hz / HZ_M68K);
		return std::max<int64_t>(1, static_cast<int64_t>(cycles));
	}

	// ============================================================================
	//   ORCHESTRATION PORTED FROM index.html (without the UI). Faithful copies of:
	//   stepsBlock / correrInterleaved / runFrame / reset.
	// ============================================================================
	// One step() of the slave with the debugging hooks around it (#164): stepsBlock's slave loop and the doorbell's burst
	// (system_bus.cpp, bus.slaveBurstStep, cheviman/saturn-fullset#688) both step it here, so a debugger sees every instruction the slave runs.
	// Returns the cycles the step took.
	static int64_t slaveStep(Sh2& slave)
	{
		if(frameObserver) frameObserver->sh2Before(slave);
		if(frameHooks) frameHooks->sh2Before(slave);
		const int64_t before = slave.cycles;
		const uint32_t pcBefore = slave.pc;
		// step() returns 1 for a cycle spent asleep or in a proven idle loop too: an instruction ran when the PC
		// moved, or when the CPU wasn't resting both before and after the step.
		const bool resting = slave.sleeping || slave.idle;
		const int32_t ran = slave.step();
		if(frameHooks) frameHooks->sh2After(slave, slave.pc != pcBefore || (ran == 1 && !(resting && (slave.sleeping || slave.idle))));
		return slave.cycles - before;
	}

	static void slaveBurstStep(Sh2& slave)
	{
		slaveStep(slave);
	}

	// The turns the slave was spared (stepsBlock), run before the master's write reaches it: a doorbell, or the SMPC
	// turning it on or off. It makes no access in them, so the bus knows nothing of it.
	static void slaveCatchUp()
	{
		if(slaveOwes == 0) return;
		const Initiator writer = bus.initiator;
		bus.initiator = Initiator::SLAVE;
		while(slaveAhead < slaveOwes && !cpuSlave->halted)
		{
			const int64_t before = cpuSlave->cycles;
			if(!cpuSlave->counted || cpuSlave->runCounted(static_cast<int32_t>(slaveOwes - slaveAhead)) == 0) cpuSlave->step();
			slaveAhead += cpuSlave->cycles - before;
		}
		bus.initiator = writer;
		slaveOwes = 0;
		slaveTurnFrom = cpuSlave->cycles;
	}

	// Returns the cycles the segment ran: n, or less when the bus put an event inside it (an SCU DMA's end, #126),
	// which the master stops at so the event lands on its cycle and not at the end of the line.
	static int32_t stepsBlock(int32_t n)
	{
		bus.segmentCut = false;   // the segment's end was read from the queue just now
		cpu->idle = false; if(cpuSlave) cpuSlave->idle = false;   // re-evaluate idle every chunk: the other CPU/DMA may have touched the polled memory
		// And re-prove it inside the chunk (#201): the idle loop's proof is two passes with the same state, and the pass
		// that straddles the chunk's start read the polled memory before the chips stepped. Compared against the
		// snapshot taken before the cut, that pass proved the loop idle with the read it made before the SCSP's sample,
		// and the CPU jumped the whole chunk without reading again: tests/machine/scsp_sample_grain's master missed 8
		// of 7,371 bit 10 edges, each where an event cut the chunk a cycle before a sample. The next back-branch now
		// takes a fresh snapshot, and only a pass made wholly inside the chunk proves the loop idle.
		cpu->idleBackPC = -1; if(cpuSlave) cpuSlave->idleBackPC = -1;
		// A counted wait's proof (Sh2::counted) is the chunk's too
		cpu->countedForget(); if(cpuSlave) cpuSlave->countedForget();
		// By CYCLES, not by steps (faithful copy of index.html: see the long comment there).
		// It is counted RELATIVE: the cycle counter goes back to zero on cpu.reset(), and against an
		// absolute target that reset left the while spinning. The `d <= 0` covers the CPU
		// asleep (SLEEP, it consumes no cycles) and the reset.
		// Each CPU runs the segment less what it already ran of it (#60): its cycles and the clock's stay one count.
		// masterAhead and slaveAhead are where each stands past plan.cycle, from here to the segment's end.
		// The bus the two SH-2 share (#23, #307): the master records its cycles, the slave takes its own against them
		// and what it holds the master waits for (Sh2::busSegmentBegin).
		// They take turns inside the segment (#378): once the master has had the bus, the slave runs up to where the
		// master stands, so the master pays what that one access waited before its next instruction. With the whole
		// segment run first, the slave's pushes over it were charged to a single instruction of the master's, up to
		// 3,095 cycles with no interrupt taken; on the chip the bus goes to the other CPU as each cycle ends (SH7604
		// manual 7.10, pp. 201-202), so an access waits for one of the other's. Paying the same total later in pieces
		// of an access was measured and dropped: with both CPUs writing, each access brings as much as it can pay, and
		// the master was 16,800 cycles in debt after six frames.
		// A master that makes no access for slaveLeadMost cycles gives the slave its turn too (#388).
		// A slave asleep or in a proven idle loop has no access to make, so the master runs on.
		//? One in a proven idle loop that reads a word the master writes sees it from the next segment on, not when it is
		//? written: in notify_lost its doorbell then answers within the window 137 times of 2,048, and woken at the
		//? master's writes, 685. Waking it at every write gives back most of what the idle skip saves.
		//? One that its own timer wakes inside that stretch meets the master's accesses of it all at once: up to a
		//? segment, once per wake.
		//? A dry jump (runDry) charges no bus time: a CPU spinning on a cache-through flag takes the bus from the
		//? other on the console, and not here.
		const bool slaveRuns = bus.smpcSlaveOn && cpuSlave;
		// A debugger sees every pass of a counted wait
		const bool jumps = countedWaits && !frameObserver && !frameHooks;
		// An event put inside the segment cuts it there (#126).
		const auto cut = [&n]()
		{
			bus.segmentCut = false;
			const int64_t next = plan.nextCycle() - plan.cycle;
			if(next > 0 && next < n) n = static_cast<int32_t>(next);
		};
		bool more = true;
		while(more)
		{
			more = false;
			// The slave's counter as the master's turn starts: what it has grown by when the slave's starts, the
			// doorbell's burst ran (#267).
			slaveTurnFrom = cpuSlave ? cpuSlave->cycles : 0;
			// Where the slave would stand, the turns it was spared run
			int64_t slaveStands = slaveAhead;
			// The beam's clock (#76): the segment starts at plan.cycle, and each CPU stands past it by what it already ran.
			cpu->busSegmentBegin(slaveRuns ? cpuSlave.get() : nullptr, plan.cycle + masterAhead);
			size_t met = cpu->busHolds.size();
			bus.initiator = Initiator::MASTER;
			while(masterAhead < n && !cpu->halted)
			{
				// Dry jump (see SH2.runDry): 58-74% of the steps are idle-skip, i.e.
				// iterations that only make time pass. They are charged in one go up to the cycle before
				// the next timer event, without changing anything of what happens.
				if(cpu->idle || cpu->sleeping)
				{
					const int32_t jump = cpu->runDry(static_cast<int32_t>(n - masterAhead));
					if(jump > 0){ masterAhead += jump; continue; }
				}
				else if(cpu->counted && jumps)
				{
					// Its passes stop where the slave's turn comes (#388), as they would be run one by one; a slave that only
					// counts has no turn to take until its own count ends.
					int64_t reach = n;
					if(slaveRuns && !cpuSlave->idle && !cpuSlave->sleeping)
						reach = std::min<int64_t>(n, std::max(slaveStands + slaveLeadMost, cpuSlave->countedQuiet - cpuSlave->cycles + slaveAhead));
					const int32_t jump = cpu->runCounted(static_cast<int32_t>(std::max<int64_t>(0, reach - masterAhead)));
					if(jump > 0)
					{
						historyPcWritten = cpu->countedTrail(pcHistory, historyPcWritten, jump / cpu->countedCost);
						masterAhead += jump;
						continue;
					}
				}
				if(frameObserver) frameObserver->sh2Before(*cpu);
				if(frameHooks) frameHooks->sh2Before(*cpu);
				pcHistory[historyPcWritten++ & (HISTORY_PC_SIZE - 1)] = static_cast<int32_t>(cpu->pc);
				int64_t before = cpu->cycles;
				const uint32_t pcBefore = cpu->pc;
				// step() returns 1 for a cycle spent asleep or in a proven idle loop too: an instruction ran when the PC
				// moved, or when the CPU wasn't resting both before and after the step.
				const bool resting = cpu->sleeping || cpu->idle;
				const int32_t ran = cpu->step();
				int64_t d = cpu->cycles - before;
				masterAhead += d > 0 ? d : 1;
				if(frameHooks) frameHooks->sh2After(*cpu, cpu->pc != pcBefore || (ran == 1 && !(resting && (cpu->sleeping || cpu->idle))));
				// The slave and the chips run the same cut.
				if(bus.segmentCut)
				{
					cut();
					if(masterAhead >= n) break;
				}
				// The slave's turn: not before the master is past where the slave's next access can have the bus, and, with
				// no access of the master's, not before the master is slaveLeadMost cycles ahead (#388).
				if(slaveRuns && masterAhead < n && ((cpu->busHolds.size() > met && masterAhead > slaveStands + cpuSlave->busAhead())
					|| masterAhead - slaveStands > slaveLeadMost) && !cpuSlave->idle && !cpuSlave->sleeping)
				{
					// Janus's slave waits for work counting its looks (#372): until its count or a timer ends it makes no
					// access, and all its turns would do is count. The master runs on and the slave makes them up in one go,
					// before a doorbell reaches it (slaveCatchUp) or in its next turn, and stands where they would have left it.
					const int64_t at = cpuSlave->cycles + masterAhead - slaveAhead;
					if(jumps && at <= cpuSlave->countedQuiet)
					{
						slaveOwes = masterAhead;
						slaveStands = slaveAhead + cpuSlave->countedStop(at) - cpuSlave->cycles;
						met = cpu->busHolds.size();
						continue;
					}
					more = true;
					break;
				}
			}
			cpu->busSegmentEnd();
			if(!slaveRuns) break;
			// The doorbell's burst (system_bus.cpp, cheviman/saturn-fullset#688) ran the slave inside the master's write,
			// from where the slave stood: those cycles are its own time, gone by as they were for the master, and its
			// part of the segment is that much shorter (#267). Counted beside its time instead, the slave ran each
			// frame the clock's cycles plus the burst's (7,529-8,400 more in a frame of mic3d_dual's with a burst),
			// and the next busSegmentBegin put its busClock back by as much, so its cycles + busClock went backwards
			// inside a frame: --zones' slave slices overlapped. Not below 0: a SSHON's reset of the slave in the
			// master's part (Sh2::reset, cycles 0) is no burst.
			slaveAhead += std::max<int64_t>(0, cpuSlave->cycles - slaveTurnFrom);
			cpuSlave->busSegmentBegin(cpu.get(), plan.cycle + slaveAhead);
			bus.initiator = Initiator::SLAVE;
			// A cut can leave the segment's end behind a turn it was spared
			const int64_t until = std::max<int64_t>(more ? masterAhead : n, slaveOwes);
			slaveOwes = 0;
			while(slaveAhead < until && !cpuSlave->halted)
			{
				// A write in its buffer keeps the bus past the instruction (7.11.2), and the next access would take it
				// from there: that is the master's to ask for first when it hasn't run up to there. Both writing, a turn
				// that went on by the slave's own cycles gave the master 10.31 cycles a write, the console's 8.89.
				if(more && slaveAhead + cpuSlave->busAhead() >= until) break;
				if(cpuSlave->idle || cpuSlave->sleeping)
				{
					const int32_t jump = cpuSlave->runDry(static_cast<int32_t>(until - slaveAhead));
					if(jump > 0){ slaveAhead += jump; continue; }
				}
				else if(cpuSlave->counted && jumps)
				{
					const int32_t jump = cpuSlave->runCounted(static_cast<int32_t>(until - slaveAhead), static_cast<int32_t>(std::max<int64_t>(0, n - slaveAhead)));
					if(jump > 0){ slaveAhead += jump; continue; }
				}
				const int64_t d = slaveStep(*cpuSlave);
				slaveAhead += d > 0 ? d : 1;
			}
			cpuSlave->busSegmentEnd();
			// The slave's SMPC command and SCU DMA are timed from its own write (#305, SystemBus::_writerCycle). An
			// event of it that falls inside this segment, a short DMA's end, cuts what is left of it.
			//? In the segment's last turn the master has run to the end already: the event is dispatched there, and its
			//? interrupt reaches the master up to that turn late; DSTA reads right before it.
			if(more && bus.segmentCut)
			{
				cut();
				more = masterAhead < n;
			}
		}
		// A halted CPU owes nothing: time goes on without it.
		masterAhead = std::max<int64_t>(0, masterAhead - n);
		slaveAhead = slaveRuns ? std::max<int64_t>(0, slaveAhead - n) : 0;
		bus.segmentCut = false;
		bus.initiator = Initiator::NONE;
		return n;
	}

	// Advances the chips that do NOT need cycle precision -the sound 68k, the SCSP and the
	// CD reader- by their share of the SH-2's `cycles`. It is "catch-up": they are brought up to
	// date every time the CPU stops at an event, instead of running them on their own
	// event. One event per audio sample would be 735 per frame, more cuts than the 281
	// chunks we came here precisely to remove; and audio does not depend on the exact cycle.
	//
	// The fractional accumulators (remainder68k, and the internal cd.accum) make sure nothing is lost between segments:
	// it is the same reason they existed before. The chip's samples are counted on the 68000's clock (#195), not apart.
	// SNDON's reset of the sound CPU (#53). The SMPC's manual: the 68000 is held in reset at power on and
	// begins execution via a power-on vector from the SNDON command (ST-169-R1 p. 3, Table 1.1), when the command ends
	// (30 us at least, p. 25). It used to be applied only at the start of the next frame, and until then the
	// 68000 ran on from the PC and registers it was stopped with, over the memory the SH-2 had just loaded:
	// with Janus's sound driver (cheviman/saturn-fullset#106) the BIOS driver's stale context wrote 0x501-0x551, 0x700 and 0x770 of
	// the new image between SNDON and the frame's end, and the driver refused or never took its commands.
	static void reset68kIfPending()
	{
		if(!bus.reset68k) return;
		bus.reset68k = false;
		try{ if(!m68k) m68k = std::make_unique<M68k>(&bus); m68k->reset(); }
		catch(const M68kCore::FatalError& e){ std::cerr << "HEADLESS: the sound 68k failed to start: " << e.message << std::endl; m68k.reset(); m68kDied = true; }
		catch(const std::exception& e){ std::cerr << "HEADLESS: the sound 68k failed to start: " << e.what() << std::endl; m68k.reset(); m68kDied = true; }
		catch(...){ std::cerr << "HEADLESS: the sound 68k failed to start" << std::endl; m68k.reset(); m68kDied = true; }
	}

	// The chips wired as a console on the bus and the scheduler as they are.
	static void wireChips()
	{
		// The state block of headless.mjs: the system clock on the bus, both SH-2 connected, the VDPs.
		bus.connectScheduler(&plan);
		cpu = std::make_unique<Sh2>(bus, "master");
		bus.connectCpu(cpu.get());
		plan.connectCpu(cpu.get());   // its progress interpolates the clock within each segment
		cpuSlave = std::make_unique<Sh2>(bus, "slave");
		bus.connectCpuSlave(cpuSlave.get());
		bus.slaveCatchUp = slaveCatchUp;   // the turns a waiting slave was spared, before a write of the master's reaches it (#372)
		bus.slaveBurstStep = slaveBurstStep;   // the doorbell's burst steps the slave as stepsBlock does (cheviman/saturn-fullset#688)
		vdp2 = new Vdp2(&bus);
		bus.connectVdp2(vdp2);   // its cycle patterns grant the CPU's VRAM accesses (#76)
		vdp1 = new Vdp1(&bus);
		bus.connectVdp1(vdp1);   // a PTMR write starts its drawing on the system clock (#146)
	}

	// The clock change's VDP1 and VDP2 (ST-169-R1 p.30-31, #102): built anew, as at power on, the displayed frame
	// buffer kept (#153). The VDP2's debug and rasterizer settings are the caller's and stay.
	static void vdpPowerOn()
	{
		const auto layersOff = vdp2->layersOff;
		const bool ignorePriority = vdp2->ignorePriority;
		const int bandStart = vdp2->bandStart, bandStep = vdp2->bandStep, fieldForced = vdp2->fieldForced;
		// A drawing in progress goes with the old VDP1, and its draw end with it (#146).
		plan.cancel(EV_VDP1_END);
		composer.invalidate();   // a frame in hand is composed to its end; the old VDPs' buffers go with them (#162)
		// The displayed bank is the Vdp1 object's, and the clock change keeps both frame buffers (#153).
		std::vector<uint8_t> displayed = std::move(vdp1->_fbDisplay);
		delete vdp1;
		delete vdp2;
		vdp2 = new Vdp2(&bus);
		bus.connectVdp2(vdp2);
		vdp1 = new Vdp1(&bus);
		bus.connectVdp1(vdp1);
		if(displayed.size() == vdp1->_fbDisplay.size()) vdp1->_fbDisplay = std::move(displayed);
		vdp2->layersOff = layersOff;
		vdp2->ignorePriority = ignorePriority;
		vdp2->bandStart = bandStart;
		vdp2->bandStep = bandStep;
		vdp2->fieldForced = fieldForced;
	}

	template<typename T> static void buildAnew(T& object);

	// SYSRES clears and initializes every function, sends the SH-2 to the power-on vector and brings the boot ROM up
	// ROM; nothing is kept in memory apart from the 256 Kbit battery backup RAM (ST-169-R1 p.29, #101). The console
	// is taken apart and built as power-on does it (#130's powerOff and build), and what a SYSRES doesn't
	// reach goes over: the backup RAM; the SMPC's SMEM and clock, which its battery holds and only a cold reset
	// clears (p.44); the boot ROM, the region, the disc, the cartridge and the controllers, which are the board and
	// what is plugged into it; and the harness's own switches.
	// OREG31 goes over too, holding the command's code, 0DH (#232). It is SYSRES's result parameter (p.29), and SYSRES
	// is a type A command, whose flow ends with the master in an endless loop waiting for the exception (Table 2.4,
	// p.13; Figure 2.1, p.14): the result is read by what the exception starts, here the boot ROM at the power-on
	// vector. The SMPC gives the reset and doesn't take it: SYSRES is one of its outputs (Figure 1.1, p.2). The
	// Japanese boot ROM 1.003 counts on it: at its reset vector it issues SYSRES and waits in that loop unless OREG31
	// reads 0DH or F0H, so a SYSRES that cleared OREG31 reset the console every 100 ms for good.
	//? Whether the SMPC's other registers (OREG0-30, the IREGs, the parallel I/O's settings) keep what they held is
	//? not stated: they are built as power-on builds them. What OREG31 reads at a cold power-on, and what F0H stands
	//? for, is not stated either: 0 here, so that ROM resets the console once, 100 ms after power-on, and goes on.
	//? A RAM cartridge loses its contents ("None of the memory"); a backup cartridge keeps them, its memory being
	//? the cartridge's own and non-volatile, which p.29 doesn't speak of.
	//? What the console's RAMs read after it is not measured: zeros, the native's power on.
	static void systemReset()
	{
		const auto bootRom = std::make_unique<decltype(bus.bootRom)>(bus.bootRom);
		// The disc in the drive stays there (#299): the second disc once the first CDOFF put it in, `reader` until then,
		// and the second disc still waiting for that CDOFF if it hasn't come.
		CdReader* const inDrive = driveDisc && bus.cdReader == driveDisc.get() ? driveDisc.get() : reader.get();
		CdReader* const driveNext = bus.cdDriveNext;
		const bool noDisc = !bus.cdReader;   // taken out (SystemBus::ejectDisc, #93): it stays out
		const auto backupRam = std::make_unique<decltype(bus.backupRam)>(bus.backupRam);
		const bool backupDirty = bus.backupDirty;
		const auto smem = bus.smpcSmem;
		const uint8_t oreg31 = bus.smpc[SystemBus::SMPC_OREG31_AT];
		const int64_t rtcMs = bus.rtcMs;
		const double rtcRemainderMs = bus.rtcRemainderMs;
		const uint8_t rtcWeekdayOffset = bus.rtcWeekdayOffset;
		const uint8_t areaCode = bus.areaCode;
		const auto ports = bus.ports;
		const auto tapConnectors = bus.tapConnectors;
		const auto mednafenDebugOut = bus.mednafenDebugOut;
		const bool logging = bus.logging, busTrace = bus.traceEvents, soundTrace = bus.tracingSoundRam();
		const uint32_t soundFirst = bus.traceSoundFirst, soundLast = bus.traceSoundLast;
		const auto unknown = bus.mmioUnknown();
		const bool cpuTrace = cpu->traceEvents, cpuTracing = cpu->tracing;
		const bool slaveTrace = cpuSlave->traceEvents, slaveTracing = cpuSlave->tracing;
		const auto sciOut = cpu->sciOut;
		const auto slaveSciOut = cpuSlave->sciOut;
		// And what is wired to their SCI (#348).
		SciLineIn* const sciIn = cpu->sciIn;
		SciLineIn* const slaveSciIn = cpuSlave->sciIn;
		const auto sciLine = cpu->sciLine;
		const auto slaveSciLine = cpuSlave->sciLine;
		// The SCSP's and the SCU DSP's hooks (--scsp-keys, --scu-dsp-trace, --scu-dsp-break) are the harness's too: the
		// bus is built anew with both engines, so they go over to the new ones. Each is given the engine that calls it,
		// so none reads the old one (#251: before, everything after 1.003's SYSRES at power-on went unlogged).
		const auto keyHook = bus.scspEngine->keyHook;
		const auto setHook = bus.scspEngine->setHook;
		const auto endHook = bus.scspEngine->endHook;
		const auto stepHook = bus.scuDsp->stepHook;
		RingWatch* const ringWatch = bus.ringWatch;   // --dsp-ring-notices, or a debugging session's (#328)
		WriteRecord* const writeRecord = bus.writeRecord;   // a debugging session's (#321)
		// The SCSP's samples made since the frame's last drain, and its count, the index of --audio's next sample
		// (#61) that --scsp-keys's lines carry: the new engine starts with them, after the reset() below that empties
		// its ring. Before #256 they went with the old engine, up to a frame's worth cut from the WAV, and the count
		// went on from what was drained; before #251 it started again at 0 (1.003's keys ~3,700 samples early).
		const ScspEngine::Output audioOut = bus.scspEngine->takeOutput();

		composer.invalidate();   // as vdpPowerOn: a frame in hand is composed to its end (#162)
		m68k.reset();
		cpuSlave.reset();
		cpu.reset();
		delete vdp1;
		vdp1 = nullptr;
		delete vdp2;
		vdp2 = nullptr;
		buildAnew(bus);
		buildAnew(plan);
		fieldLines = 0;
		fieldCycles = 0;
		masterAhead = 0;
		slaveAhead = 0;
		slaveOwes = 0;
		remainder68k = 0;
		m68kDied = false;

		bus.bootRom = *bootRom;
		bus.backupRam = *backupRam;
		bus.backupDirty = backupDirty;
		bus.smpcSmem = smem;
		bus.smpc[SystemBus::SMPC_OREG31_AT] = oreg31;
		bus.rtcMs = rtcMs;
		bus.rtcRemainderMs = rtcRemainderMs;
		bus.rtcWeekdayOffset = rtcWeekdayOffset;
		bus.areaCode = areaCode;
		bus._applyRegionTvstat();
		bus.ports = ports;
		bus.tapConnectors = tapConnectors;
		bus.mednafenDebugOut = mednafenDebugOut;
		bus.logging = logging;
		bus.traceEvents = busTrace;
		bus.traceSoundFirst = soundFirst;
		bus.traceSoundLast = soundLast;
		bus.traceSoundRam(soundTrace);
		bus._mmioUnknown = unknown;
		bus.scspEngine->keyHook = keyHook;
		bus.scspEngine->setHook = setHook;
		bus.scspEngine->endHook = endHook;
		bus.scuDsp->stepHook = stepHook;
		if(ringWatch) bus.watchRing(ringWatch);
		if(writeRecord) bus.recordWrites(writeRecord);

		wireChips();
		reset();
		bus.scspEngine->putOutput(audioOut);
		cpu->traceEvents = cpuTrace;
		cpu->tracing = cpuTracing;
		cpu->sciOut = sciOut;
		cpuSlave->traceEvents = slaveTrace;
		cpuSlave->tracing = slaveTracing;
		cpuSlave->sciOut = slaveSciOut;
		cpu->sciIn = sciIn;
		cpuSlave->sciIn = slaveSciIn;
		cpu->sciLine = sciLine;
		cpuSlave->sciLine = slaveSciLine;
		if(cart)
		{
			if(cart->type == Cartridge::RAM_1M || cart->type == Cartridge::RAM_4M || cart->type == Cartridge::RAM_4M_SAROO ||
				cart->type == Cartridge::ACTION_REPLAY)
				std::fill(cart->buf.begin(), cart->buf.end(), 0);
			cart->saroo.reset();
			cart->powerOn();   // the Action Replay's flash leaves its modes, keeps its array (#295)
			bus.putCartridge(cart.get());
		}
		if(inDrive && !noDisc) bus.mountDisc(inDrive);
		bus.cdDriveNext = driveNext;
	}

	// False when a SYSRES ended in these cycles: the console has been powered on again, and the frame is over.
	static bool advancePeripherals(int64_t cycles)
	{
		if(cycles <= 0) return true;
		// The SCSP, the sound CPU and the CD run on their own clocks: an SH-2 cycle is 1 / clockHz() of a second,
		// the clock CKCHG320/CKCHG352 set for the region (#60; before, a field's share at 60000/1001 or 50 Hz).
		const double hz = static_cast<double>(bus.clockHz());

		// The sound side's clock: the 68000's cycles these SH-2 cycles last, the chip's samples among them (#195).
		remainder68k += (double)cycles * HZ_M68K / hz;
		int32_t cycles68k = (int32_t)std::floor(remainder68k);
		remainder68k -= cycles68k;

		// The CD delivers SPREAD OUT over time (one sector every ~6.67 ms on the real HW), not in a
		// burst: in a burst, 2-3 sectors arrived TOGETHER at the frame edge and the games'
		// sequencer saw impossible states at the end of a stream.
		bus.cdTick((double)cycles * CD_SECTORS_PER_SEC / hz);
		bus.cdBoardRun(cycles);   // the CD block's SH-1 board, when there is one (#179)
		bus.rtcTick(cycles);   // the RTC counts the same emulated time (#215); before smpcTick, see rtcTick
		bus.smpcTick(cycles);   // the SMPC command takes time: see bus.smpcTick
		if(bus.smpcSystemResetDue) { systemReset(); return false; }
		if(bus.smpcVdpResetDue) { bus.smpcVdpResetDue = false; vdpPowerOn(); }
		// A SNDON that ended in this segment resets the 68000 now, before it runs its cycles of the segment.
		reset68kIfPending();

		// THE SCSP ALWAYS RUNS, whether or not the sound 68000 is on. On power-up
		// the SMPC first releases the reset of the SCSP -the sound system
		// operates once the SMPC has released the SCSP reset- and only afterwards, with
		// the driver already downloaded, it resets the 68000 so that it starts (once the download has finished,
		// the SMPC resets the sound CPU, which enables it to operate). That is, SNDON/
		// SNDOFF gate the CPU, not the chip.
		// Hanging it off the 68k left MUTE everything the SCSP does on its own: the envelopes in progress
		// froze and CD audio -which comes in through EXTS and does not go through the 68000- did not play.
		// The SCSP's internal DMA steals memory cycles from the 68000, which executes from the sound
		// RAM: while it runs, the sound CPU advances less (scspRun takes that share a sample at a time, #195).
		bool withSound = (m68k != nullptr) && bus.smpcSoundOn;

		auto run68k = [&](int32_t c) {
			if(!withSound || !m68k) return;
			try{ m68k->run(c); }
			catch(const M68kCore::FatalError& e){ std::cerr << "HEADLESS: the sound 68k failed, it is disabled: " << e.message << std::endl; m68k.reset(); m68kDied = true; }
			catch(const std::exception& e){ std::cerr << "HEADLESS: the sound 68k failed, it is disabled: " << e.what() << std::endl; m68k.reset(); m68kDied = true; }
			catch(...){ std::cerr << "HEADLESS: the sound 68k failed, it is disabled" << std::endl; m68k.reset(); m68kDied = true; }   // the JS catch(e) takes anything
		};

		// The chip and the sound CPU sample by sample (#112, SystemBus::scspRun): the 68000 sees the timers and SCIPD
		// bit 10 as they change, which the count from the TIMx write and bit 10 every sample need.
		// htmlsaturn's try of 27-07-2026 (interleaving per sample) dropped Sega Rally's health.mjs from 80% image and
		// 230 colours to 28% and 144 and was reverted without a cause found; the ten games' A/B of #112 says what
		// the native's does (the commit that brings it).
		// Each sample at the 68000's cycle its clock gives it (#195), not where this segment starts: the segment's
		// cuts are the SH-2 side's, and the sound side's state may not follow them.
		bus.scspRun(cycles68k, run68k);
		return true;
	}

	// Dispatches a scheduler event. It is the only place where WHAT happens at each
	// moment of the frame is decided; the WHEN belongs to the scheduler.
	static void dispatchEvent(int ev)
	{
		switch(ev)
		{
			case EV_HBLANK_IN:
			{
				const int32_t line = plan.nextLine();
				// #26: the VDP2 reads the rotation parameter tables on every display line; the
				// frame is drawn at its end, so each line's read is kept now. The frame starts at
				// VBlank-IN, so the display lines are the last linesVisibleTv() ones. It goes before
				// hblankIn(): what an HBlank-IN interrupt or DMA writes lands on the next line.
				const int32_t display = line - (fieldLines - static_cast<int32_t>(bus.linesVisibleTv()));
				vdp2->latchRotationLine(display);
				vdp2->latchRegisterLine(display);   // #339: and its registers, at the same point
				bus.beamLineBegins(display, plan.cycle);   // #359: and its VRAM and colour RAM
				bus.hblankIn(line);
				if(frameHooks) frameHooks->lineBegun(line);
				break;
			}
			case EV_VBLANK_OUT_IRQ:
				// V-Blank-OUT's interrupt, in the blank's last line (bootFrame, #297).
				bus.vblankOutInterrupt();
				break;
			case EV_VBLANK_OUT:
				// The vertical retrace ended: the active display comes back. The VDP1's change is a little into this line
				// (EV_VDP1_CHANGE), with what the interrupt's handler wrote in FBCR a line before (#297).
				bus.vblankOut();
				break;
			case EV_VDP1_CHANGE:
				// The VDP1 takes what FBCR asks for and changes its frame buffers (Vdp1::changeCycle, #212, #304).
				if(biosLoaded) { vdp1->latchChange(); vdp1->plot(); }
				break;
			case EV_SCU_DMA:
				// An SCU DMA transfer's time is up: its end interrupt (#126).
				bus.scuDmaEvent();
				break;
			case EV_NETLINK:
				// The NetLink modem's next character, byte on the line or timer (#355).
				bus.netlinkEvent();
				break;
			case EV_SCU_DSP:
				// The SCU DSP's program reaches a DMA command or its END, or its DMA ends (#224).
				bus.scuDspEvent();
				break;
			case EV_SCU_TIMER1:
				// Timer 1's count reached 0, on its dot (#110); the clock stands at it (runFrame, #150).
				bus.scuTimer1Zero();
				break;
			case EV_VDP1_END:
				// The VDP1 fetched its list's draw end command, at the cycle the list's time gives (#146).
				vdp1->drawEndEvent();
				break;
			case EV_SMPC:
				// An SMPC command's time ends at its own cycle (#171): SF, its interrupt, a clock change's chips. A
				// SYSRES's power-on is runFrame's, which stops the frame there.
				bus.smpcEvent();
				if(bus.smpcVdpResetDue) { bus.smpcVdpResetDue = false; vdpPowerOn(); }
				break;
		}
	}

	// ONE FRAME, BY EVENTS.
	//
	// Replaces correrInterleaved and the two "phases" with their magic fractions
	// (FRAC_CICLOS_FASE_LARGA = 400000/446880). Now the CPU runs from event to event and each
	// event lands on ITS cycle, taken from the real geometry of the frame.
	//
	// Along the way it fixes something that was gross: with the phases, VBlank lasted 89.5% of the
	// frame (vblankIn started the frame and vblankOut only arrived after the long phase).
	// On the hardware it is 39 lines out of 263 = 14.8% (#60), and now it comes from there: the frame starts in
	// active display (VBlank-OUT) and enters VBlank on reaching line 224.
	void runFrame()
	{
		if(bus.ringWatch) bus.ringWatch->frame = framesEmulated;
		reset68kIfPending();
		// The field's lines and cycles, by region and HRESO (#60): a TVMD written in the frame takes effect at the
		// next one.
		bus.latchFieldTiming();
		bus.doorbellBurstCycles = 0;
		fieldLines = static_cast<int32_t>(bus.linesPerFrame);
		fieldCycles = static_cast<int64_t>(bus.linesPerFrame) * bus.cyclesPerLine;

		// Starts the frame: leaves VBlank and the video events of this frame are scheduled.
		// The frame STARTS at VBlank-IN (see Scheduler.bootFrame): it is the tick the games
		// sync to, and it leaves the whole frame ahead for their work.
		bus.vblankIn();
		vdp2->rotationFrameStart();   // #26: none of this frame's lines has read the rotation tables yet
		bus.beamClear();   // #359: nothing written under this frame's display yet
		// The VISIBLE lines come from the TVMD's VRESO, not from a per-region constant: with 240
		// or 256 the V blank lasts less and VBlank-OUT lands earlier. See bus.linesVisibleTv().
		plan.bootFrame(fieldCycles, fieldLines, bus.linesVisibleTv());
		plan.scheduleIn(EV_VDP1_CHANGE, vdp1->changeCycle());
		int64_t frameEnd = plan.cycle + fieldCycles;

		while(plan.cycle < frameEnd && !cpu->halted)
		{
			// The CPU runs in one go up to the next event. That segment is what used to be
			// a fixed chunk of 1700 cycles, but now its length is decided by the HARDWARE (when
			// the next line is due, the next VBlank...), not by a constant.
			int64_t until = std::min(plan.nextCycle(), frameEnd);
			// THE SH-2S SEE THE SCSP AT SAMPLE GRAIN (#201). The segment ends at the chip's next sample too (609.39
			// SH-2 cycles apart at 26.8741 MHz / 44.1 kHz, ST-077-R2's sampling rate, p. 92): both SH-2s run their share of
			// the line between two samples, and the chip steps (advancePeripherals) before they run on. A segment
			// to the next event held 2-3 samples, all stepped after the CPUs had run it: a master polling MCIPD and
			// clearing bit 10 through MCIRE ("one interrupt each sample", p. 98, Table 4.38) counted one edge a
			// segment, 366 in 1,024 samples on sdk/tests/scsp_timers, where the console counts 1,024 (06-12-2026,
			// SAROO); its first timer request spread over 253.69-258.01 samples after the TIMA write, the console's
			// over 255.28-255.98. A timer's or bit 10's request reaches the SCU (Sound Request) at its sample too.
			// The other way, bringing the chip up to an SH-2's cycle when it reads or writes it, was not taken: the
			// master runs its segment before the slave does, so a chip brought up to the master's cycle stands in
			// the slave's future, and the chip's catch-up runs the 68000 too (they share sound RAM and the
			// registers). The CD, the SMPC and the CD block's board step at the same cuts (advancePeripherals).
			if(scspSampleGrain) until = std::min(until, plan.cycle + cyclesToNextSample());
			int64_t segment = until - plan.cycle;
			if(segment > 0)
			{
				// markSegment: while the CPU runs, beam position queries
				// interpolate with its progress (see Scheduler.cycleAlive). Without this the clock
				// stays frozen at the edge during the whole line.
				plan.markSegment(masterAhead);
				// The master may stop short of `until` for an event the segment put inside it (#126).
				segment = stepsBlock((int32_t)segment);
				// A SYSRES powered the console on again: nothing of this frame is left, the next one is the new
				// scheduler's first.
				if(!advancePeripherals(segment)) { framesEmulated++; return; }
				plan.cycle += segment;
				// The events due now are dispatched at their own cycle (#150): the segment just run is in plan.cycle,
				// so the clock's progress inside it starts again from here. Without this, cycleAlive() counted the
				// segment twice and every handler stood a segment past its event (measured: 1709 cycles at H-Blank-IN
				// on Street Fighter Alpha, one line), so a DMA level an event starts (SCU User's Manual, the start
				// factors, p. 163) started that late. #110 did it for timer 1 alone.
				//? The master itself stands masterAhead cycles past the event, its last instruction's overshoot: what
				// it reads of the event (an interrupt, a flag) it reads after that instruction, as on the console.
				plan.markSegment();
			}
			int ev;
			while((ev = plan.takeExpired()) != -1)
			{
				dispatchEvent(ev);
				// A SYSRES's time ended (EV_SMPC, #171): the console has been powered on again, and the frame is over.
				if(bus.smpcSystemResetDue) { systemReset(); framesEmulated++; return; }
			}
		}
		// If the CPU ended up halted, the system clock carries on the same: time does not stop
		// because a chip hangs. That is exactly what did not happen when the clock was
		// cpuMaster.cycles.
		if(plan.cycle < frameEnd)
		{
			if(!advancePeripherals(frameEnd - plan.cycle)) { framesEmulated++; return; }
			plan.cycle = frameEnd;
		}
		// The frame's end is the next frame's V-Blank-IN (#150): the plot below and the next runFrame's vblankIn()
		// stand at it, not a segment past it.
		plan.markSegment();

		// THE VDP1'S FRAME CHANGE IS PAST V-BLANK-OUT (dispatchEvent's EV_VDP1_CHANGE, #212), with its drawing from the
		// PTMR write.
		// Until #146 the whole plot ran here, at the frame's end: a PTMR write was only a request then, and a plot at
		// the V-Blank-IN event ran before the game's handler could make it (25-07-2026: Street Fighter Alpha fell into
		// the BootROM at ~750 frames). Since the write starts the drawing itself, that reason is gone.
		if(biosLoaded) vdp2->configureResolution();   // cfgVideo is always null in the headless
		bus.beamStop();   // #359: the display is over; what was written under it stays for composing the frame

		bus.cdPeriodic();
		framesEmulated++;
	}

	// reset() from index.html, without setRunUI/refresh.
	void reset()
	{
		cpu = std::make_unique<Sh2>(bus, "master");
		bus.connectCpu(cpu.get());
		// The scheduler interpolates its clock with the progress of THIS CPU: if it is not reconnected,
		// it keeps the old object -which no longer runs- and the clock stops advancing within the
		// segment. It is the same trap the probes have documented ("do not destructure
		// cpu/cpuSlave: reset() reassigns them").
		plan.connectCpu(cpu.get());
		cpuSlave = std::make_unique<Sh2>(bus, "slave");
		bus.connectCpuSlave(cpuSlave.get());
		bus.smpcSlaveOn = false;
		bus.resetCdBlock();
		if(biosLoaded){ cpu->reset(); cpuSlave->reset(); }
		historyPcWritten = 0;
		if(bus.scspEngine) bus.scspEngine->reset();
	}

	std::atomic<void (*)(const std::string&)> loaderHook{ nullptr };

	// The disc's line: its IP.BIN's title and product, and the cartridge chosen for it.
	static void sayDisc(const char* where, CdReader* disc)
	{
		const auto heard = loaderHook.load();
		if(!heard) return;
		const auto* info = disc ? disc->info() : nullptr;
		const std::string title = info && !info->title.empty() ? info->title + " (" + info->productNumber + ")" : "no header";
		heard(std::string(where) + (disc ? title : "no disc") + (cart ? ", with a cartridge" : ", no cartridge"));
	}

	// applyBios() from index.html, without the UI.
	void applyBios(const std::string& name, const uint8_t* data, size_t size)
	{
		if(const auto heard = loaderHook.load()) heard("BIOS " + name + ", " + std::to_string(size) + " bytes");
		bus.loadBios(data, size, name);
		biosLoaded = true;
		reset();
	}

	// loadDisc() from index.html, adapted to files from the Node filesystem.
	// folder = the game's directory; the .cue lists the .bin files that are read from there.
	// the extension in lower case: the JS tests it with /\.cue$/i
	static std::string lowerExt(const fs::path& p)
	{
		std::string e = utf8Of(p.extension());
		for(auto& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return e;
	}

	DiscFile discFileOf(const fs::path& path)
	{
		const std::string ext = lowerExt(path);
		if(ext == ".cue") return DiscFile::CUE;
		if(ext == ".chd") return DiscFile::CHD;
		if(ext == ".iso" || ext == ".bin" || ext == ".img") return DiscFile::IMAGE;
		return DiscFile::NONE;
	}

	// The cartridge --cart puts in the slot instead of the one the disc's serial asks for (headless.mjs's choice).
	int cartOverride = CART_BY_SERIAL;
	// --unformatted (#32): the backup memories start as nothing has formatted them, so the format is the BIOS's own
	// work, instead of formatted as bus.js and cart.js leave them (an image loaded with --backup or --cart-backup wins).
	bool unformattedBackup = false;
	// --full-names (cheviman/saturn-fullset#248): a disc folder's image takes full ISO 9660 names in its primary volume, as satdisc iso
	// --full-names masters it (saturn_add_disc's ISO9660_FULL_NAMES); without it, Level 1. An image is read as it is.
	bool fullNamesDisc = false;
	std::vector<uint8_t> cdblockFirmware;
	bool cdDriveOde = false;
	bool cdDriveSaroo = false;

	// Reads a backup image (--backup, --cart-backup, #32) over `size` bytes at `dest`. A missing file is not an
	// error: the run starts with the memory as the console leaves it and the file is written at the end. A file of
	// another size is: half an image loaded would be a memory no run wrote. Returns false with the reason in `error`.
	bool readBackupImage(const fs::path& path, uint8_t* dest, size_t size, bool& loaded, std::string& error)
	{
		loaded = false;
		std::error_code ec;
		if(!fs::exists(path, ec)) return true;
		std::ifstream file(path, std::ios::binary);
		if(!file.is_open()) { error = "can't read " + utf8Of(path); return false; }
		std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		if(bytes.size() != size)
		{
			error = utf8Of(path) + " has " + std::to_string(bytes.size()) + " bytes, the memory " + std::to_string(size);
			return false;
		}
		std::copy(bytes.begin(), bytes.end(), dest);
		loaded = true;
		return true;
	}

	// Writes a backup memory back to its image at the end of the run (#32), the bytes as the bus holds them.
	bool writeBackupImage(const fs::path& path, const uint8_t* data, size_t size)
	{
		std::ofstream file(path, std::ios::binary);
		if(!file.is_open()) return false;
		file.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
		return static_cast<bool>(file);
	}

	// Where a FILE of a cue is: the path the cue writes, relative to its folder, folders included (libyaul's make-cue
	// and Janus's satdisc cue put the audio tracks in a folder beside the cue, #56); otherwise its base name in the
	// cue's folder, in any case, as htmlsaturn finds it. Empty when neither is there. `available` is the folder's
	// listing, name to name. Shared by the loader and peekDisc (#90), so the gallery finds the files the run mounts.
	// The path the cue writes is taken only inside the cue's folder: a rooted one (a drive, a UNC \\host\share, a
	// leading / or \) or one with ".." is not followed, only its base name is looked for. The gallery reads every cue
	// of a library by itself (#90), and a FILE naming \\host\share\x.bin would have Windows contact that host and
	// send it the user's credentials.
	bool insideFolder(const fs::path& n)
	{
		if(n.has_root_name() || n.has_root_directory()) return false;
		for(const fs::path& part : n)
			if(part == "..") return false;
		return true;
	}

	static std::string lowerAscii(std::string s)
	{
		for(auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return s;
	}

	// The folder's listing for resolveCueFile: utf8Of of each name, to the name itself (#356: a name the ANSI code page
	// can't write is listed like any other). False with the system's reason in `error`.
	static bool listFolder(const fs::path& folder, std::map<std::string, fs::path>& available, std::vector<fs::path>* order,
		std::error_code& error)
	{
		for(fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
		{
			const fs::path name = it->path().filename();
			available[utf8Of(name)] = name;
			if(order) order->push_back(name);
		}
		return !error;
	}

	static fs::path resolveCueFile(const fs::path& folder, const std::map<std::string, fs::path>& available, const std::string& n)
	{
		// The cue's bytes name the file in UTF-8, or else in the code page: the first that finds one.
		std::vector<fs::path> names;
		if(isUtf8(n)) names.push_back(pathFromUtf8(n));
#ifdef _WIN32
		try { names.push_back(fs::path(n)); }
		catch(const std::exception&) {}
#endif
		if(names.empty()) names.push_back(pathFromUtf8(n));
		std::error_code ec;
		for(const fs::path& name : names)
			if(insideFolder(name) && fs::is_regular_file(folder / name, ec)) return folder / name;
		for(const fs::path& name : names)
		{
			const std::string lowerN = lowerAscii(utf8Of(name.filename()));
			for(const auto& [k, v] : available)
				if(lowerAscii(k) == lowerN) return folder / v;
		}
		return {};
	}

	DiscPeek peekDisc(const fs::path& file)
	{
		DiscPeek peek;
		fs::path track = file;
		if(lowerExt(file) == ".chd")
		{
			// A CHD (#89) is peeked as the loader mounts it: the cue and bins it was made from. That decodes every
			// hunk, about 5 s for Daytona USA's 285 MB, once: the gallery caches what it read (#90). //? Reading only
			// track 1's first hunks would make a library's first scan of CHDs fast; readChdAsCue reads them all.
			ChdAsCue chd = readChdAsCue(file);
			peek.filesOpened++;
			peek.trackFile = utf8Of(file);   // an image: files stays empty, as for an .iso
			peek.reader = std::make_unique<CdReader>();
			if(!peek.reader->loadCue(chd.textCue, chd.bins)) throw DiscError("the CHD has no readable tracks: " + utf8Of(file));
			return peek;
		}
		if(lowerExt(file) == ".cue")
		{
			std::ifstream cueFile(file, std::ios::binary);
			if(!cueFile.is_open()) throw DiscError("failed to open cue file: " + utf8Of(file));
			peek.filesOpened++;
			std::stringstream buffer;
			buffer << cueFile.rdbuf();
			fs::path folder = file.parent_path();
			if(folder.empty()) folder = ".";
			std::map<std::string, fs::path> available;
			std::error_code listError;
			listFolder(folder, available, nullptr, listError);   // unlisted, the FILEs are found by their own names
			track.clear();
			for(const auto& n : CdReader::filesOfCue(buffer.str()))
			{
				const fs::path real = resolveCueFile(folder, available, n);
				if(real.empty()) throw DiscError("The .bin the cue asks for is missing: " + n);
				if(track.empty()) track = real;
				peek.files.push_back(utf8Of(real));
			}
			if(track.empty()) throw DiscError("the cue names no file: " + utf8Of(file));
		}
		peek.trackFile = utf8Of(track);
		// Track 1 from byte 0 of its file, as loadImage takes a loose image: a Saturn disc's first track is its data
		// track, INDEX 01 at 00:00:00 of its FILE.
		std::ifstream image(track, std::ios::binary);
		if(!image.is_open()) throw DiscError("failed to open image file: " + utf8Of(track));
		peek.filesOpened++;
		std::vector<uint8_t> head(PEEK_SECTORS * PEEK_SECTOR_MAX);
		image.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
		head.resize(static_cast<size_t>(image.gcount()));
		peek.reader = std::make_unique<CdReader>();
		peek.reader->loadImage(std::make_shared<const std::vector<uint8_t>>(std::move(head)), utf8Of(track.filename()));
		return peek;
	}

	void chooseCartridge(CdReader* disc)
	{
		const auto* info = disc ? disc->info() : nullptr;
		int cartType = Cartridge::NONE;
		if(cartOverride != CART_BY_SERIAL)
			cartType = cartOverride;   // --cart (#32), or the window's Expansion setting (#91)
		else if(info)
			cartType = Cartridge::typeForSerial(info->productNumber);
		cart = (cartType == Cartridge::NONE) ? nullptr : std::make_unique<Cartridge>(cartType);
		if(cart && unformattedBackup) cart->blankBackup();   // --unformatted (#32): only a backup cart has one
		bus.putCartridge(cart.get());
	}

	void insertDisc(CdReader* disc)
	{
		if(!bus.mountDisc(disc)) throw DiscError("Could not mount the disc (image without readable tracks)");
		chooseCartridge(disc);
		sayDisc("disc mounted: ", disc);
	}

	std::unique_ptr<CdReader> loadDiscFromCue(const fs::path& path, const fs::path& within)
	{
		std::unique_ptr<CdReader> disc = readDisc(path, within);
		insertDisc(disc.get());
		return disc;
	}

	void putDriveDisc(const fs::path& path)
	{
		std::unique_ptr<CdReader> disc = readDisc(path);
		sayDisc("disc put in the drive: ", disc.get());
		bus.cdDriveNext = disc.get();
		driveDisc = std::move(disc);
	}

	std::unique_ptr<CdReader> readDisc(const fs::path& path, const fs::path& within)
	{
		// #357: before each open of this disc's files.
		const auto held = [&within](const fs::path& file)
		{
			std::string why;
			if(!mcpAllows(within, file, why)) throw DiscError(why);
		};
		// ACCEPTS A FOLDER, A DISC FOLDER (#15) OR A LOOSE FILE (.cue/.chd/.iso/.bin/.img, CHD since #89). It used to be folders only:
		// a game saved as "X-Men vs. Street Fighter (Japan).cue" + its .bin next to it
		// threw "ENOTDIR: not a directory" and NO probe could mount it (26-07-2026,
		// Sebas asked for all the Japanese games to boot). With a file we work
		// on its containing folder, which is where the .bin files the cue references live.
		// A path that is neither a folder nor one of those files is refused with the reason (#233). Its folder used to be
		// taken as the disc's, so `--disc hello.elf` or a text file mounted the first .cue beside it and said nothing,
		// and so did a folder's name mistyped: its parent's first .cue.
		const DiscFile kind = discFileOf(path);
		std::error_code statusError;
		const fs::file_status status = fs::status(path, statusError);
		if(kind == DiscFile::NONE && !fs::is_directory(status))
		{
			if(status.type() == fs::file_type::not_found) throw DiscError(utf8Of(path) + ": no such file or folder");
			if(!fs::exists(status)) throw DiscError("can't read " + utf8Of(path) + ": " + systemText(statusError));
			throw DiscError(utf8Of(path) + ": neither a disc image (.cue, .chd, .iso, .bin or .img) nor a folder");
		}
		fs::path folder = path;
		std::error_code listError;
		// An error here (the path doesn't exist, no permission) reads as "not a folder": the listing below says it.
		if(!fs::is_directory(path, listError)) folder = path.parent_path();
		// A bare name ("X.cue", run from its folder) has an empty parent, and listing "" throws a filesystem_error
		// nothing caught: the run ended in a fail-fast (0xC0000409 on Windows) with no message (#85). Its folder is
		// the current one, as "./X.cue" gives and as headless.mjs's dirname() returns.
		if(folder.empty()) folder = ".";

		// Listed with error codes: a folder the emulator can't list is a message and exit 1, not an exception.
		std::vector<fs::path> files;
		std::map<std::string, fs::path> available;   // for resolveCueFile, each .bin relative to the game's folder
		if(!listFolder(folder, available, &files, listError))
			throw DiscError("can't list the disc's folder " + utf8Of(folder) + ": " + systemText(listError));

		// If we were given a specific .cue, .chd or loose image, IT IS THAT ONE. If we were given a folder, its first
		// .cue is, and without one its first .chd (#89): a folder holding both a game's .cue/.bin and its CHD mounts
		// the .cue/.bin, the image the CHD was made from.
		fs::path cueName;
		fs::path chdName;
		fs::path looseName;
		const bool givenFile = path.native() != folder.native();
		const DiscFile givenKind = givenFile ? kind : DiscFile::NONE;
		if(givenKind == DiscFile::CUE)
			cueName = path.filename();
		else if(givenKind == DiscFile::CHD)
			chdName = path.filename();
		else if(givenKind == DiscFile::IMAGE)
		{
			// The image given, not the folder's first cue or image, which ran another game than the one the gallery
			// was asked for (#90; tests/app/library.cpp). A track of a cue is that cue's disc, its audio included.
			looseName = path.filename();
			for(const auto& f : files)
			{
				if(discFileOf(f) != DiscFile::CUE) continue;
				held(folder / f);
				std::ifstream cueFile(folder / f, std::ios::binary);
				std::stringstream buffer;
				buffer << cueFile.rdbuf();
				for(const auto& n : CdReader::filesOfCue(buffer.str()))
				{
					std::error_code same;
					const fs::path real = resolveCueFile(folder, available, n);
					if(!real.empty() && fs::equivalent(real, path, same)) cueName = f;
				}
				if(!cueName.empty()) break;
			}
		}
		else
		{
			for(const auto& f : files)
				if(discFileOf(f) == DiscFile::CUE)
				{
					cueName = f;
					break;
				}
			if(cueName.empty())
				for(const auto& f : files)
					if(discFileOf(f) == DiscFile::CHD)
					{
						chdName = f;
						break;
					}
		}

		auto reader = std::make_unique<CdReader>();
		bool ok = false;

		// A DISC FOLDER (#15): a folder holding an IP.BIN is the SDK's <name>.cd before mastering. It is checked first:
		// its A.BIN is a .bin, which the loose-image search below would take as an image. The folder becomes the image
		// satdisc would write from it, in memory, and the CD block reads it sector by sector as any image: no file is
		// served above the sector.
		std::vector<std::string> names;
		for(const auto& f : files) names.push_back(utf8Of(f));
		if(fs::is_directory(path, listError) && isDiscFolder(names))
		{
			std::string error;
			if(!mcpAllowsTree(within, folder, error)) throw DiscError(error);   // satdisc walks it whole, links and all
			CdBin image = buildDiscFolderImage(folder, fullNamesDisc, error);
			if(!image)
			{
				{ std::ostringstream message; message << "the disc folder " << utf8Of(folder) << " can't be a disc: " << error; throw DiscError(message.str()); }
			}
			ok = reader->loadImage(image, utf8Of(folder.filename()));
		}
		else if(!cueName.empty())
		{
			held(folder / cueName);
			std::ifstream cueFile(folder / cueName);
			if(!cueFile.is_open())
			{
				{ std::ostringstream message; message << "failed to open cue file: " << utf8Of(cueName); throw DiscError(message.str()); }
			}
			std::stringstream buffer;
			buffer << cueFile.rdbuf();
			std::string text = buffer.str();

			auto requests = CdReader::filesOfCue(text);
			CdBinMap mapOfBins;
			for(const auto& n : requests)
			{
				const fs::path real = resolveCueFile(folder, available, n);
				if(real.empty())
				{
					{ std::ostringstream message; message << "The .bin the cue asks for is missing: " << n; throw DiscError(message.str()); }
				}
				held(real);
				std::ifstream binFile(real, std::ios::binary);
				if(!binFile.is_open())
				{
					{ std::ostringstream message; message << "failed to open bin file: " << utf8Of(real); throw DiscError(message.str()); }
				}
				std::vector<uint8_t> data((std::istreambuf_iterator<char>(binFile)), std::istreambuf_iterator<char>());
				mapOfBins[n] = std::make_shared<const std::vector<uint8_t>>(std::move(data)); // held once, the tracks share it (#42)
			}
			ok = reader->loadCue(text, mapOfBins);
		}
		else if(!chdName.empty())
		{
			// A CHD (#89) becomes the cue and the bins it was made from, and is mounted as they are: one loader of
			// tracks, the cue's, so the CD block gets from the CHD the sector the .bin gives. Every hunk is read
			// here, before the machine runs: a damaged one stops the load with its DiscError.
			held(folder / chdName);
			ChdAsCue chd = readChdAsCue(folder / chdName);
			ok = reader->loadCue(chd.textCue, chd.bins);
		}
		else
		{
			// No cue or CHD: the loose image given, or the folder's first .iso/.bin/.img.
			fs::path loose = looseName;
			if(loose.empty()) for(const auto& f : files)
			{
				if(discFileOf(f) == DiscFile::IMAGE)
				{
					loose = f;
					break;
				}
			}
			if(loose.empty())
			{
				{ std::ostringstream message; message << "The folder has no .cue or .iso/.bin/.img: " << utf8Of(folder); throw DiscError(message.str()); }
			}
			held(folder / loose);
			std::ifstream imgFile(folder / loose, std::ios::binary);
			if(!imgFile.is_open())
			{
				{ std::ostringstream message; message << "failed to open image file: " << utf8Of(loose); throw DiscError(message.str()); }
			}
			std::vector<uint8_t> data((std::istreambuf_iterator<char>(imgFile)), std::istreambuf_iterator<char>());
			ok = reader->loadImage(std::make_shared<const std::vector<uint8_t>>(std::move(data)), utf8Of(loose)); // no copy (#42)
		}

		// mountDisc's own refusal (SystemBus::mountDisc), said before the disc is mounted
		// An image with no whole sector has a track and nothing in it: no disc (#93, an empty .iso loaded and ran).
		bool sectors = false;
		for(const CdReader::Track& track : reader->tracks) sectors = sectors || track.sectorsCount > 0;
		if(!ok || !sectors)
		{
			{ std::ostringstream message; message << "Could not mount the disc (image without readable tracks)"; throw DiscError(message.str()); }
		}
		return reader;
	}

	// The frame (vdp2_worker's composeOn, moved from the headless's writeFramePng by #88 so the window shows the
	// frame --png writes) on the calling thread, after the composing thread's frames.
	bool composeFrame(bool& displayOff, std::string& error)
	{
		if(!composer.sync(bus, *vdp2, *vdp1, error)) return false;
		composer.invalidate();   // the machine's buffers become the newer ones
		return vdp2_worker::composeOn(*vdp2, *vdp1, displayOff, error);
	}

	bool composeFrameApart(vdp2_worker::FrameDone done, std::string& error)
	{
		return composer.submit(bus, *vdp2, *vdp1, framesEmulated, std::move(done), error);
	}

	void setFrameDrawer(vdp2_worker::FrameDrawer* drawer)
	{
		composer.setDrawer(drawer);
	}

	void abandonFrames()
	{
		composer.invalidate();
	}

	bool finishFrames(std::string& error)
	{
		if(!vdp2 || !vdp1) return true;
		return composer.sync(bus, *vdp2, *vdp1, error);
	}

	// Builds `object` anew where it is, as the program's start builds a static object: its storage zeroed first (the
	// static initialisation, C++17 [basic.start.static]), then its constructor (the dynamic one). A member a
	// constructor leaves alone is then 0 at every power-on, as in a fresh process, not what the last disc left. The
	// names keep naming it ([basic.life]/8: the same storage and type; SystemBus and Scheduler have no const or
	// reference members).
	//? The 0 is a fresh process's, not the console's: what its RAMs hold when it powers on is not measured.
	template<typename T> static void buildAnew(T& object)
	{
		object.~T();
		std::memset(static_cast<void*>(&object), 0, sizeof(T));
		new(&object) T();
	}

	// build() has run in this process: the next one powers the machine off first (#130).
	static bool built = false;

	void powerOff()
	{
		// What holds the bus goes first: the CPUs and the VDPs keep a pointer to it and the bus to them. The bus frees
		// only what it built itself (its SCU DSP and SCSP engine, ~SystemBus); the disc and the cartridge it points at
		// go after it, so a live bus never points at a freed one.
		composer.stop();   // the composing thread ends with the machine it composed (#162): the next frame starts it
		m68k.reset();
		cpuSlave.reset();
		cpu.reset();
		delete vdp1;
		vdp1 = nullptr;
		delete vdp2;
		vdp2 = nullptr;
		buildAnew(bus);
		buildAnew(plan);
		cart.reset();
		reader.reset();
		driveDisc.reset();
		biosLoaded = false;
		framesEmulated = 0;
		pcHistory.assign(HISTORY_PC_SIZE, 0);
		historyPcWritten = 0;
		fieldLines = 0;
		fieldCycles = 0;
		masterAhead = 0;
		slaveAhead = 0;
		slaveOwes = 0;
		REGIONS_ntsc = RegionInfo();
		REGIONS_pal = RegionInfo();
		remainder68k = 0;
		m68kDied = false;
		built = false;
	}

	// ============================================================================
	//   SAVE STATE (#91)
	// ============================================================================
	static const char* const STATE_MAGIC = "saturn-fullset state";
	static const uint32_t FNV_OFFSET = 0x811C9DC5u;   // FNV-1a 32's offset basis and prime, as --frame-hashes
	static const uint32_t FNV_PRIME = 0x01000193u;

	uint32_t fnv1a(const uint8_t* data, size_t size)
	{
		uint32_t h = FNV_OFFSET;
		for(size_t i = 0; i < size; i++) { h ^= data[i]; h *= FNV_PRIME; }
		return h;
	}

	uint32_t biosHash()
	{
		return fnv1a(bus.bootRom.data(), bus.bootRom.size());
	}

	static std::string discProduct()
	{
		const auto* info = reader ? reader->info() : nullptr;
		return info ? info->productNumber : std::string();
	}

	// saveState's last size: how much its next stream reserves (#266). Atomic: the history saves on the core thread.
	static std::atomic<size_t> stateBytesHint{ 0 };

	// What names the second disc (#312): an audio CD has no product number, so its tracks' table names it, with the
	// product number when it has one. "" without --drive-disc.
	//? Two discs with the same tracks, sector for sector in length, are not told apart: hashing the image's bytes would
	//? cost every save its size.
	static std::string driveDiscName()
	{
		if(!driveDisc) return std::string();
		std::vector<uint8_t> table;
		const auto put = [&table](uint64_t v)
		{
			for(int shift = 0; shift < 64; shift += 8) table.push_back(static_cast<uint8_t>(v >> shift));
		};
		for(const CdReader::Track& t : driveDisc->tracks)
		{
			put(t.number);
			put(t.type == "audio" ? 1 : 0);
			put(t.sectorSize);
			put(t.lbaStart);
			put(t.sectorsCount);
		}
		char hash[9];
		std::snprintf(hash, sizeof hash, "%08X", fnv1a(table.data(), table.size()));
		const auto* info = driveDisc->info();
		return (info ? info->productNumber + " " : std::string()) + std::to_string(driveDisc->tracks.size()) + " tracks " + hash;
	}

	// The header: what the state needs mounted to mean anything. Saving writes this machine's; loading compares.
	static void walkHeader(StateIo& s)
	{
		s.tag(STATE_MAGIC);
		uint32_t version = STATE_VERSION;
		std::string product = discProduct();
		uint32_t bios = biosHash();
		s.io(version);
		s.io(product);
		s.io(bios);
		std::string drive = driveDiscName();
		s.io(drive);
		if(!s.loading) return;
		if(version != STATE_VERSION)
			throw StateError("the state is version " + std::to_string(version) + ", this build reads " + std::to_string(STATE_VERSION));
		if(product != discProduct())
			throw StateError("the state is of the disc " + product + ", the disc mounted is " + discProduct());
		if(bios != biosHash())
			throw StateError("the state was saved with another BIOS");
		if(drive != driveDiscName())
			throw StateError("the state's second disc (--drive-disc) is " + (drive.empty() ? std::string("none") : drive)
				+ ", this run's is " + (driveDisc ? driveDiscName() : std::string("none")));
	}

	// This file's statics, then every chip. The order is the file's: a change to it is a new STATE_VERSION.
	static void walkMachine(StateIo& s)
	{
		s.tag("machine");
		s.io(framesEmulated);
		// 0 before the first frame, and at most PAL's lines: runFrame places each line's rotation latch by it (#131).
		s.ioCount(fieldLines, SystemBus::FIELD_LINES_PAL, "field's line count");
		s.io(fieldCycles);
		s.require(fieldCycles >= 0, "field's cycles");
		s.io(masterAhead);
		s.io(slaveAhead);
		s.io(remainder68k);
		s.io(m68kDied);
		s.ioFixed(pcHistory, "master PC history");
		s.io(historyPcWritten);   // any value: masked to the ring where it is used
		plan.serialize(s);
		// Which disc the drive holds (#312): wiring the bus keeps, so a load puts it back before the bus's part, the
		// CD block's board among it.
		bool swapped = driveDisc && !bus.cdDriveNext;
		s.io(swapped);
		if(s.loading)
		{
			s.require(!swapped || driveDisc, "second disc in the drive");
			if(driveDisc) bus.wireDrive(swapped ? driveDisc.get() : reader.get(), swapped ? nullptr : driveDisc.get());
		}
		bus.serialize(s);
		cpu->serialize(s);
		cpuSlave->serialize(s);
		bus.scuDsp->serialize(s);
		bus.scspEngine->serialize(s);
		vdp1->serialize(s);
		vdp2->serialize(s);
		// With VRESO at 11B (not allowed) each chip keeps the height it had, and the VDP1's composition reads the
		// VDP2's buffers over its own (#131). With any other VRESO both take TVMD's before composing.
		if(s.loading)
		{
			const auto g = bus.tvGeometry();
			s.require(!g || g.height >= 0 || vdp1->height <= static_cast<uint32_t>(vdp2->height), "VDP1 height over the VDP2's");
		}
		// The sound CPU exists from the first SNDON on (reset68kIfPending), and is gone after a fatal error.
		bool sound = m68k != nullptr;
		s.io(sound);
		if(s.loading)
		{
			if(sound && !m68k) m68k = std::make_unique<M68k>(&bus);
			if(!sound) m68k.reset();
		}
		if(m68k) m68k->serialize(s);
		// The cartridge comes with the disc (its serial, or --cart): the state's must be the one in the slot.
		int cartType = cart ? cart->type : static_cast<int>(Cartridge::NONE);
		const int slotType = cartType;
		s.io(cartType);
		if(s.loading && cartType != slotType)
			throw StateError("the state has another cartridge in the slot (type " + std::to_string(cartType) + ", the slot holds " + std::to_string(slotType) + ")");
		if(cart) cart->serialize(s);
		s.tag("end");
	}

	std::vector<uint8_t> saveState()
	{
		// The VDPs' output buffers are state: the composing thread's frames go back into them first (#162).
		std::string composeError;
		if(!finishFrames(composeError)) throw StateError("VDP1 compose: " + composeError);
		StateIo s;
		// The last state's size, so the stream is allocated once instead of grown by doubling (#266). Only a hint: the
		// bytes are the same either way.
		s.data.reserve(stateBytesHint.load(std::memory_order_relaxed));
		walkHeader(s);
		walkMachine(s);
		stateBytesHint.store(s.data.size(), std::memory_order_relaxed);
		return std::move(s.data);
	}

	void loadState(const std::vector<uint8_t>& bytes)
	{
		// Both walks read `bytes` where they are, uncopied (#266): the header's is the start of the machine's, read again
		// from 0.
		StateIo s(bytes.data(), bytes.size());
		walkHeader(s);   // throws before anything is touched
		s.pos = 0;
		const std::vector<uint8_t> before = saveState();
		composer.invalidate();   // the VDPs' buffers are the state's from here (#162)
		try
		{
			walkHeader(s);
			walkMachine(s);
			if(s.pos != s.size()) throw StateError("the state has bytes past its end");
		}
		catch(...)
		{
			// Half a load is a machine no run made: the one before it comes back whole.
			StateIo back(before);
			walkHeader(back);
			walkMachine(back);
			throw;
		}
		// The caches the walks leave out are built again from what they cache (the chips' own serialize does its
		// part: the bus's page table, the CPUs' fetch shortcut).
		cpu->invalidateFetch();
		cpuSlave->invalidateFetch();
	}

	std::string stateProduct(const std::vector<uint8_t>& bytes)
	{
		try
		{
			StateIo s(bytes);
			s.tag(STATE_MAGIC);
			uint32_t version = 0;
			std::string product;
			s.io(version);
			s.io(product);
			return product;
		}
		catch(const StateError&) { return std::string(); }
	}

	std::string applyRegion(const std::string& mode)
	{
		uint8_t area = bus.areaCode;
		if(mode == "japan") area = SystemBus::SMPC_AREA_JAPAN;
		else if(mode == "north-america") area = SystemBus::SMPC_AREA_NA;
		else if(mode == "europe") area = SystemBus::SMPC_AREA_EU_PAL;
		else if(mode == "disc")
		{
			// Only the three symbols whose area code is not in doubt: mapRegions names 'A' "Asia (NTSC)" where the
			// SMPC's table has Asia's PAL code 0x0A, so the others keep the BIOS's area. //? 'T', 'B', 'K', 'A', 'L'
			const auto* info = reader ? reader->info() : nullptr;
			for(const std::string& r : info ? info->regions : std::vector<std::string>())
			{
				if(r == "Japan") { area = SystemBus::SMPC_AREA_JAPAN; break; }
				if(r == "USA") { area = SystemBus::SMPC_AREA_NA; break; }
				if(r == "Europe") { area = SystemBus::SMPC_AREA_EU_PAL; break; }
			}
		}
		if(area != bus.areaCode)
		{
			bus.areaCode = area;
			bus._applyRegionTvstat();   // PAL or NTSC follows the area code's bit 3 (ST-169-R1's area code table)
		}
		if(bus.areaCode == SystemBus::SMPC_AREA_JAPAN) return "Japan";
		if(bus.areaCode == SystemBus::SMPC_AREA_NA) return "North America";
		if(bus.areaCode == SystemBus::SMPC_AREA_EU_PAL) return "Europe";
		return bus.isPal() ? "PAL" : "NTSC";
	}

	// The regions and the chips wired as a console, before the BIOS: headless.mjs's state block, moved from the
	// headless's main (#88) so the window wires the same machine. A second power-on in the process takes the first
	// machine apart before (#130): the first one is the process's own start, so the headless runs as it did.
	void build()
	{
		if(built) powerOff();
		built = true;
		// Initialize regions
		// The field's timing is the bus's (latchFieldTiming, #60).
		REGIONS_ntsc.name = "NTSC";
		REGIONS_ntsc.vertical = 224;

		REGIONS_pal.name = "PAL";
		REGIONS_pal.vertical = 240;

		wireChips();
		bus.cdDriveOde = cdDriveOde;
		bus.cdDriveSaroo = cdDriveSaroo;
		// The CD block (#179): the board with the caller's firmware, or the high-level one; the log says which.
		if(!cdblockFirmware.empty())
		{
			std::string error;
			if(bus.useCdBoard(cdblockFirmware, error)) std::clog << "CD block: the SH-1 board" << std::endl;
			else std::clog << "CD block: high level, the board refused the firmware: " << error << std::endl;
		}
	}
}
}
