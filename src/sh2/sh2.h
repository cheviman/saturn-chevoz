/**
 *    Name:         sh2.h
 *    Description:  The Hitachi SH-2 (SH7604), master or slave: the interpreter, the on-chip
 *                  modules (DIVU, DMAC, FRT, WDT, SCI, BSC, INTC, UBC) and the cache, instructions and data (#22).
 *                  A line-for-line port of htmlsaturn's sh2.js: the comments there carry the
 *                  hardware facts and are kept in sh2.cpp. The user break controller is not in
 *                  sh2.js: it is written from section 6 of the SH7604 hardware manual (#67).
 *    Version:      0.1.25
 *    Created:      16-11-2026
 *    Modified:     28-12-2026 (0.1.25: #372, the wait that counts its looks; 0.1.24: #378, the two SH-2s' turns on the bus), 26-12-2026 (0.1.23: #348, the SCI's receiver and its line; 0.1.22: #347, the CCR writes that wait; 0.1.21: #307, the bus record the two SH-2s share); 21-12-2026 (0.1.20: #229 and #292, counters); 16-12-2026 (0.1.18: #164, accessHook; 0.1.19: #280,
 *                  interruptWaiting)
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "bus.h"
#include "sh2/sh2_counters.h"
#include "sh2/sci_line.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace saturn
{

class StateIo;   // machine/state_io.h: the save state's walk (#91)

enum class LogLevel
{
	Info,
	Warn,
	Error
};

class Sh2
{
public:
	// The save state's walk (#91): every member that changes while the machine runs, saved and loaded in one order.
	void serialize(StateIo& s);
	Sh2(Bus& bus, const char* name);
	~Sh2();   // writes the counts of the folded warnings still pending (warnFlush)

	// --- Execution ---
	int32_t step();

	// --- step() in its three parts, for a translated instruction (sh2-block.h, cheviman/saturn-recomp#4): it runs them with its handler
	// between, where step() runs execute() ---
	struct StepFrame
	{
		int64_t cyclesStart;   // the counter after the timers' first cycle: the instruction's cost is counted from it
		bool aeWaits;          // an address error was waiting when the step began (_aeCount)
		uint32_t pcBefore;     // the instruction's address
	};
	int32_t stepBegin(StepFrame& frame);
	uint16_t stepFetch();
	void stepEnd(const StepFrame& frame, uint16_t op);
	void execute(uint16_t op);

	int32_t runDry(int32_t cyclesMax);
	/// The whole passes of a counted wait (counted) that fit in cyclesMax, in one go: the cycles gone by, or 0. With
	/// quietMax, countedQuiet is set too, looking that far ahead.
	int32_t runCounted(int32_t cyclesMax, int32_t quietMax = 0);
	/// The first cycle at `at` or past it, up to countedQuiet, where an instruction of the wait ends.
	int64_t countedStop(int64_t at) const;
	/// A ring of addresses, one an instruction and `next` the slot of the one to come (masked here), as `passes` more
	/// passes of the wait leave it: its last countedPass entries are a pass's. Returns the slot after them.
	template<class Ring> uint32_t countedTrail(Ring& ring, uint32_t next, int64_t passes) const
	{
		const uint32_t size = static_cast<uint32_t>(ring.size()), len = this->countedPass;
		const int64_t added = passes * len;
		std::array<int32_t, 16> pass{};

		for(uint32_t i = 0; i < len; i++) pass[i] = ring[(next - len + i) & (size - 1)];
		for(int64_t i = std::max<int64_t>(0, added - size); i < added; i++) ring[(next + static_cast<uint32_t>(i)) & (size - 1)] = pass[i % len];
		return next + static_cast<uint32_t>(added);
	}
	/// What was known of a counted wait is no longer: something outside the CPU's own program reached it.
	void countedForget() { this->counted = this->countedWatch = false; this->countedQuiet = 0; }
	void reset();
	void turnOn();
	void requestInterrupt(int32_t level, int32_t vector);
	bool withdrawInterrupt(int32_t vector);
	bool interruptWaiting(int32_t vector) const;
	void requestNmi();
	void inputCapture();

	// --- Memory as the CPU sees it (on-chip registers, cache data array, then the bus) ---
	// The debugging core's watchpoints (#164): every data access the six calls below make, before it is made, with
	// the address as the CPU gives it, its size in bytes and, for a write, the value. A fetch is not one (readInstr).
	// Null when nobody watches; one for both CPUs (`c` tells them apart), so it outlives a SYSRES's new Sh2s. It
	// observes: it mustn't touch the CPU or the bus.
	static void (*accessHook)(Sh2& c, uint32_t addr, uint32_t size, bool write, uint32_t value);
	uint8_t readByte(uint32_t addr);
	uint16_t readWord(uint32_t addr);
	uint32_t readLong(uint32_t addr);
	void writeByte(uint32_t addr, uint32_t value);
	void writeWord(uint32_t addr, uint32_t value);
	void writeLong(uint32_t addr, uint32_t value);
	uint16_t readInstr(uint32_t addr);
	void invalidateFetch();

	// The headless's counts (#292) and profile (#229): the master's counters at [0], the slave's at [1], null when
	// nobody counts. Static, as accessHook, so they outlive the new Sh2s a reset or a SYSRES builds. They observe: the
	// CPU writes them and never reads them (sh2_counters.h).
	static Sh2Counters* counters[2];

	// --- The instructions, one handler each (sh2-ops.def, defined in sh2-ops.h): execute() and the code the
	// translator emits (cheviman/saturn-recomp#4) call them, so the two are one model of the CPU ---
#define SH2_OP(handler, code, states, mnemonic) void handler(uint16_t op);
#include "sh2/sh2-ops.def"
#undef SH2_OP

	// The debugging core's illegal-opcode event (#8, debug/event_watch.h): each undefined instruction, whatever
	// alertIllegal says. Null when nobody looks. Static and observing, as accessHook.
	static void (*illegalHook)(Sh2& c, uint16_t op, uint32_t address, uint32_t vector);
	// The same for each address error of the CPU's (table 4.6), and for a watchdog overflow that resets the chip,
	// before it does (#92's alerts).
	static void (*addressErrorHook)(Sh2& c, uint32_t address, uint32_t size);
	static void (*watchdogHook)(Sh2& c);

	// --- SR flags ---
	bool flagT() const;
	void setFlagT(bool v);
	bool flagS() const;
	void setFlagS(bool v);
	bool flagQ() const;
	void setFlagQ(bool v);
	bool flagM() const;
	void setFlagM(bool v);

	// --- Architectural state ---
	Bus& bus;
	std::string name;
	bool slave;
	uint32_t bcr1;
	std::array<int32_t, 16> r;
	uint32_t pc;
	uint32_t pr;
	uint32_t gbr;
	uint32_t vbr;
	uint32_t sr;
	int32_t mach;
	int32_t macl;

	//? JS numbers don't wrap: 64 bits here so a long run can't overflow where the JS wouldn't.
	int64_t cycles;
	// The bus's hold on this CPU (#23), in hundredths of a cycle. busWait: the instruction running's, from its
	// accesses that reach the bus by the bus's table (Bus::waits); _stepEnd charges the whole cycles with the
	// instruction's states and carries the rest (busCarry). busFree: when the external bus lets go of this CPU's last
	// write, on the scale cycles * 100; a read or a fetch before then waits for it.
	uint32_t busWait = 0;
	uint32_t busCarry = 0;
	int64_t busFree = 0;
	// The bus state controller's write buffer, one level (SH7604 manual 7.11.2, p. 211, #125): when it is free for
	// the next write, on busFree's scale: as the bus starts an SDRAM write, as any other write ends (_busWaitAdd).
	int64_t writeBufFree = 0;
	// The other SH-2 on the same bus (#23, #307). The two take turns inside a scheduler segment, the
	// master first: it records when each of its accesses has the bus (busHolds, hundredths on the system clock), and
	// the slave then takes each of its own against that record. A slave asks for the bus (busArbitration) while the
	// master's cycle may still be running, gets it as that cycle ends even when the master wants it again (SH7604
	// manual 7.10, pp. 201-202: the bus is granted at the end of the bus cycle, an external request before the CPU),
	// and what it holds it pushes the master's later cycles back. The cycles the slave has not reached yet stay in the
	// record, at their new times. A master that waited has it back SH2_BUS_HAND_BACK after the slave's access, and the
	// next cycle is its own.
	// The push of a read or a fetch is the master's wait, charged to it as the slave's turn ends; the push of a write
	// moves the write in its buffer, and the master waits for that only when it needs the buffer or the bus again
	// (7.11.2, p. 211). The slave's turn comes after each of the master's accesses (machine.cpp, #378), so the master
	// never pays at once more than the accesses it made wait.
	//? The wait is charged with the master's next instruction, not with the one that waited. The slave's turn ends with
	//? the instruction it is in, so an access of its last instruction may take the bus before one the master asked for
	//? a few cycles sooner. In the doorbell's burst the slave runs ahead of the master and its accesses meet no bus
	//? time of the master's: the master waits for them, never the slave.
	enum BusBuffer : uint32_t
	{
		BUS_READ = 0,           // a read or a fetch: the CPU stalls for it
		BUS_WRITE = 1,          // a write in the buffer, which is free again as the write ends
		BUS_WRITE_SDRAM = 2     // and to SDRAM, as it starts (_busWaitAdd)
	};
	struct BusHold
	{
		int64_t start, end;
		uint32_t absorb;     // idle bus before it that takes up a push: a buffered write's CPU went on meanwhile
		uint16_t buffer;     // a BusBuffer
		uint16_t owed;       // the master waited out a slave's access for it: the next cycle on the bus is this one
	};
	static constexpr size_t BUS_HOLDS_MOST = 1 << 20;   // a state's limit
	std::vector<BusHold> busHolds;   // the master's
	bool busRecords = false;         // the master's: a slave runs after this segment
	Sh2* busOther = nullptr;         // the slave's, set while it runs its segment
	size_t busCursor = 0;            // the slave's place in busOther's record
	int64_t busPush = 0;             // how far the slave has pushed what follows busCursor
	int64_t busStall = 0;            // and how much of it the master's CPU stalled for
	int64_t busDone = 0;             // when the master can have the bus after the slave's last access
	int64_t busTaken = 0;            // the master's: that time as of the slave's last turn, on the system clock
	void _busRecord(int64_t start, uint32_t hold, int64_t request, BusBuffer buffer);
	int64_t _busGrant(int64_t want, uint32_t hold);
	std::vector<BusHold> busRan;     // the slave's accesses made ahead of the master (_busSlave)
	size_t busRanDone = 0;           // those already met: dropped half a list at a time
	int64_t _busSlave(int64_t want, uint32_t hold);
	void _busPass();
	// And what a slave's fetch that reaches the bus pays for asking (#124).
	uint32_t busArbitration = 0;
	uint32_t busFetchArbitration = 0;
	// The system clock less this CPU's cycles (#76), set as each segment starts: an access's time on the clock
	// the beam runs on is cycles + busClock, which a chip that grants its accesses by slots needs (Bus::slotWait).
	int64_t busClock = 0;
	// clock: the system cycle this CPU stands at as its segment starts (the segment's start plus what it already
	// ran of it).
	void busSegmentBegin(Sh2* other, int64_t clock);
	void busSegmentEnd();
	// The whole cycles from where this CPU stands to where its write in the buffer lets go of the bus.
	int64_t busAhead() const
	{
		const int64_t left = this->busFree - this->cycles * 100 - this->busWait;
		return left > 0 ? left / 100 : 0;
	}
	bool halted;
	bool sleeping;
	bool nmiPending;

	// --- Idle-loop detection ---
	bool idle;
	// --events (#29): print each interrupt this CPU takes, with the PC it leaves and its cycles
	bool traceEvents = false;
	int32_t idleBackPC;
	bool writeOnWrap;
	bool readInternalReg;
	std::array<int32_t, 22> idleSnap;
	/// A wait that counts its looks: a short loop that polls FTCSR and whose pass changes nothing but one register, which
	/// DT takes down by 1. Proven by two passes in a row of the same cost and only instructions _countedAllowed knows;
	/// runCounted then takes its passes in one go. It never outlives a segment (stepsBlock), so it isn't in a state.
	bool counted = false;
	bool countedWatch = false;		// a pass is being watched
	bool countedClean = false;		// and so far has only allowed instructions
	int32_t countedReg = -1;		// the register it counts in
	uint32_t countedDts = 0;		// the DTs of the pass
	uint32_t countedSteps = 0;		// its instructions
	uint32_t countedPass = 0;		// and the ones of the pass before
	int64_t countedFrom = 0;		// the cycle the pass began on
	int64_t countedCost = 0;		// what the pass before took
	uint32_t countedCarry = 0;		// and the bus's hundredths it left
	std::array<int32_t, 16> countedEnds{};	// the cycle of the pass each of its instructions ends on
	// What the scheduler asks of a slave that waits (#378's turns): up to the cycle countedQuiet, 0 for none, it goes on
	// with the wait whose pass began on countedHead, with no access to the bus.
	int64_t countedHead = 0;
	int64_t countedQuiet = 0;

	// --- PC history ---
	bool tracing;
	std::array<int32_t, 16> histPc;
	int32_t histIdx;

	// --- Exceptions of a program's error (#16): SH7604 hardware manual, section 4 ---
	// What an alert does before the exception is taken (docs/debug-contract.md, section 5.1): Off says
	// nothing, Log writes the dump to stderr and takes it, Stop writes the dump and halts the CPU instead
	// of taking it. Off and Log leave the machine as the console leaves it.
	enum class Alert : uint8_t
	{
		Off,
		Log,
		Stop
	};
	Alert alertIllegal = Alert::Log;        // illegal-opcode: undefined code (vectors 4 and 6)
	Alert alertAddressError = Alert::Log;   // address-error: table 4.6 (vectors 9 and 10)
	bool aeCpu;       // a CPU address error waits to be taken (vector 9)
	uint32_t aeLate;  // the instructions that still complete before it is taken (#44, _aeLate)
	uint32_t aePc;    // the address of the instruction whose access raised the waiting one (cheviman/saturn-fullset#364, _addressError)
	bool aeNext;      // the next instruction's data access makes it wait one more (cheviman/saturn-fullset#364, _aeNextAccess)
	bool executing;   // an instruction is running (step's execute): its accesses' errors come late
	bool aeDma;       // a DMAC address error waits for it (vector 10)
	bool aeMuted;     // an address error's own exception is stacking: none is accepted (4.8.3, p. 77)
	bool inSlot;      // a delay slot is running (jumpDelayed)
	bool slotIllegal; // the slot was undefined code: jumpDelayed takes vector 6 once the branch is done

	// --- Interrupts ---
	// Who asks for an interrupt, in the default priority of table 5.4 (SH7604 hardware manual, pp. 87-88), which
	// orders the requests of one level: the user break, an external (IRL) request, then the on-chip modules' (#94).
	enum IrqSource : int32_t
	{
		IRQ_BREAK = 0,
		IRQ_EXTERNAL,
		IRQ_DIVU,
		IRQ_DMAC0,
		IRQ_DMAC1,
		IRQ_WDT_ITI,
		IRQ_BSC_CMI,
		IRQ_SCI_ERI,
		IRQ_SCI_RXI,
		IRQ_SCI_TXI,
		IRQ_SCI_TEI,
		IRQ_FRT_ICI,
		IRQ_FRT_OCI,
		IRQ_FRT_OVI,
		IRQ_SOURCES
	};
	// An entry of the queue. An external request leaves it when the CPU takes it; an on-chip module's is its line,
	// held while the module's flag and enable bit are 1 and taken again after RTE while it holds (#94).
	struct Irq
	{
		int32_t level;
		int32_t vector;
		int32_t source;   // an IrqSource
	};
	std::vector<Irq> irqPending;
	int32_t irqLevelMax;
	// An LDC, STC, LDS or STS just ran, in line or in a delay slot, so no interrupt is accepted at the next
	// boundary (SH7604 hardware manual 4.6.2 and table 4.10, p. 75; #149). _stepBegin takes it.
	bool irqHold = false;
	void holdInterrupts() { irqHold = true; }

	// --- Cache (SH7604 hardware manual, section 8, pp. 213-229): instructions and data in one, its own per CPU ---
	std::array<uint8_t, 0x1000> cacheData;   // the data array as 8.4.8 maps it (p. 224): way << 10 | entry << 4 | byte
	std::array<uint32_t, 256> cacheTags;     // by entry << 2 | way: the line's A28-A10, and CACHE_TAG_VALID
	std::array<uint8_t, 64> cacheLru;        // each entry's six bits of LRU information (8.4.5, p. 222)
	bool cacheOn;                            // CCR's CE as the last write to CCR landed
	uint8_t cacheCcr;                        // CCR as it landed: W1-W0, TW, OD, ID, CE
	// The CCR writes that haven't landed yet (cheviman/saturn-fullset#242, #154), oldest first: each lands at its own
	// time (CCR_LAND_HIT_LONGWORDS), none is dropped because another came (#347).
	struct CcrPending
	{
		uint8_t value = 0;	// what was written
		uint8_t hits = 0;	// the cache hits of another longword since (#154)
		uint8_t left = 0;	// at most the instructions left before it lands
	};
	static constexpr uint32_t CCR_PENDING = 16;	// CCR_LAND_CAP: no more can wait with one write an instruction
	std::array<CcrPending, CCR_PENDING> ccrQueue{};
	uint32_t ccrPending = 0;                 // how many of them wait
	uint32_t ccrLong = 0;                    // the longword of the last fetch since a CCR write waits (#154)
	bool cacheThroughRead = false;           // TAS.B's read: cache-through whatever its partition (8.4.4, p. 221)
	int32_t icLastLine;                      // the fetch shortcut: the last line a fetch hit (addr >> 4), -1 for none
	// #75: what the last instructions' accesses owe a fetch three on (8 bits each, the last one fetched before
	// lowest) and the running one's, in hundredths of a cycle, and the last fetch's address (a sequential fetch
	// follows it by 2).
	uint32_t cacheOwedHistory = 0;
	uint32_t cacheOwedThis = 0;
	uint32_t lastFetchAddr = 0;
	uint32_t icLastOff;                      // and where it is in cacheData, its entry and its way
	uint32_t icLastEntry;
	uint32_t icLastWay;

	// --- Fetch shortcut through the bus's page table ---
	int32_t _fetchPage;
	const uint8_t* _fetchBuf;
	uint32_t _fetchMask;

	// --- On-chip modules ---
	struct Divu
	{
		uint32_t dvsr, dvdnth, dvdntl, dvdntuh, dvdntul, dvcr, vcrdiv;
	} divu;
	struct Dmac
	{
		uint32_t sar[2], dar[2], tcr[2], chcr[2], vcrdma[2], drcr[2];
		uint32_t dmaor;
		bool teRead[2];      // CHCR's TE read while it was 1: a 0 written to it now clears it (9.2.4, p. 240; #140)
		uint8_t dmaorRead;   // DMAOR's AE and NMIF read while they were 1: the same rule (table 9.2, p. 235; #140)
	} dmac;
	struct Frt
	{
		uint32_t ocra, ocrb, remainder, shift, period;
		bool active;
		uint8_t flagsRead;   // FTCSR's flags read while they were 1: a 0 written to one of these clears it (cheviman/saturn-fullset#327)
		uint8_t temp;        // TEMP, the 8-bit register FRC's, OCRA's, OCRB's and FICR's bytes go through (11.3, p. 304; #120)
	} frt;
	struct Wdt
	{
		uint32_t remainder, shift, period;
		bool active;
		bool ovfRead;    // WTCSR's OVF read while it was 1: a 0 written to it now clears it (12.2.2, p. 322; #140)
		bool wovfRead;   // RSTCSR's WOVF read while it was 1: H'A500 now clears it (12.2.3, p. 324; #140)
	} wdt;
	// The bus state controller's refresh timer (#77, SH7604 hardware manual 7.2.5-7.2.7, pp. 146-148): RTCSR,
	// RTCNT and RTCOR live in internalRegs; this is the prescaler, cached from RTCSR's CKS2-CKS0 as the FRT's.
	struct Rtc
	{
		uint32_t remainder, shift, period;
		bool active;    // CKS2-CKS0 not 000, "count-up disabled"
		bool cmfRead;   // RTCSR was read with CMF at 1: a 0 written to CMF now clears it (7.2.5)
	} rtc;
	// The timers' cycles until their next event, and what they were when it was worked out (_timersRun): their difference is owed
	// to the counters. 0 and 0: to be worked out.
	uint32_t timersLeft = 0, timersSpan = 0;
	static constexpr uint32_t TIMERS_NO_EVENT = 1u << 30;
	struct Sci
	{
		int64_t tsrUntil;
		int64_t cyclesChar;
		uint8_t tsr;   // the character in TSR, taken from TDR when it was loaded (#31)
		uint8_t flagsRead;   // SSR's TDRE, RDRF, ORER, FER and PER read while they were 1: a 0 clears them (13.2.7; #140)
		// The receiver (#348): the character it is receiving, or the next one it will find on the line. rxStart, the
		// cycle of its start bit's edge; rxDue, of the sample that ends it, 0 when there is none.
		int64_t rxStart;
		int64_t rxDue;
	} sci;
	// The earliest of sci.tsrUntil and sci.rxDue, INT64_MAX with neither: step()'s one comparison. Not saved.
	int64_t sciDue = INT64_MAX;
	// What drives RxD (#348): null, nothing connected, and the line stays at mark. It survives reset().
	SciLineIn* sciIn = nullptr;
	// Looks at sciIn again: called when the front end has put something new on the line (debug/sci_serial.h).
	void sciRxRefresh();
	// The format SMR and BRR set now.
	SciFormat sciFormat() const;
	// The other end of TxD (#348): called with each character as TSR starts to shift it out. It only records, as
	// sciOut. Empty: nothing is called. It survives reset().
	std::function<void(const Sh2& cpu, const SciChar& c)> sciLine;
	// --sci-out (#31): called with each character the SCI finished shifting out of TxD and the cycle of
	// this CPU's counter at which its last stop bit ended. Empty: nothing is called. It survives reset().
	// It only records: it is called in the middle of _sciPutToDay, so it must not touch the CPU's registers.
	std::function<void(const Sh2& cpu, int64_t cycle, uint8_t byte)> sciOut;
	// Gives sciOut the characters that have finished by this CPU's cycle, each one once, and changes nothing the
	// CPU or its save state has (#144): the next step takes their end, as it does without sciOut.
	void sciFlush();
	// The debugging core's reads of the CPU's own areas (#166): whether `addr` is the cache's address or data array or
	// an on-chip register, and the byte a program's read of it would give, with nothing changed. `temp` is TEMP (11.3)
	// along a run of bytes: start it from frt.temp.
	bool peekable(uint32_t addr) const;
	uint8_t peekByte(uint32_t addr, uint8_t& temp) const;
	// How many of the characters _sciPutToDay is about to take sciOut already has, 0 to 2. Not the machine's, so
	// not in the save state: a loaded one counts them again (sh2_state.cpp).
	uint8_t sciFlushed = 0;
	std::array<uint8_t, 0x200> internalRegs;

	// --- User break controller (#67): SH7604 hardware manual, section 6 (pp. 107-127) ---
	// The registers stay in internalRegs, where the program reads them back; these are the same values put
	// together when one is written (_ubcRecalc), and what a bus cycle is compared against (_ubcCycle).
	struct Ubc
	{
		uint32_t bara, bamra;   // channel A: address and its mask (6.2.1, 6.2.2)
		uint32_t barb, bamrb;   // channel B's (6.2.4, 6.2.5)
		uint32_t bdrb, bdmrb;   // channel B: data and its mask (6.2.6, 6.2.7)
		uint16_t bbra, bbrb;    // the bus cycles each channel breaks on (6.2.3, 6.2.8)
		uint16_t brcr;          // the control register and its four flags (6.2.9)
		// What the accessors look at before comparing anything: with the three false, as a reset leaves
		// them and as every game measured so far keeps them, a bus cycle costs one test more and no call.
		bool data;              // a channel can match a data access of the CPU
		bool fetch;             // a channel can match an instruction fetch
		bool dma;               // a channel can match a cycle of the on-chip DMAC
		bool seqA;              // sequential condition: channel A matched in an earlier bus cycle (6.3.7 item 2)
		// Janus guards the end of its stack with channel A (cpu_ubc.c), so data is true all along in every program made on
		// it, and each access went through _ubcChannel twice. An address that is neither channel's, whatever the access's
		// size (6.2.2, table 6.3), can't match: this looks at that alone (#372).
		bool mayMatch(uint32_t addr) const { return ((addr ^ bara) & ~(bamra | 3u)) == 0 || ((addr ^ barb) & ~(bamrb | 3u)) == 0; }
	} ubc;

	// --- Folded warnings (#59) ---
	// A program in an exception loop meets the same undefined code at the same PC every few instructions,
	// and each alert's dump is 8 lines: cJSON's misc_tests (cheviman/saturn-fullset#194) wrote without limit until a run of 3,000
	// frames was stopped at 11 GB. So a warning whose head and PC were already written is counted instead of
	// written again, and its count is written when a warning not seen before is (the program moved on), at
	// the end of the run (the front end calls warnFlush) and when this CPU goes away (the destructor).
	// What is written is bounded (#122): a crashed program can meet a different head on every instruction
	// (a misaligned stack pointer: an address error 16 bytes lower each time), which no fold of equal heads
	// catches: 4.6 MB of log a frame, and a runner that captured it took longer for every frame (106 ms to
	// 588 ms in 400 frames, 2.2 GB). So at one PC and for one kind of alert only the first WARN_FAMILY_MAX
	// heads are written and the rest counted, and past WARN_FOLD_MAX heads in all, new ones are counted.
	void warnFlush();

private:
	void log(LogLevel level, const std::string& msg);
	struct WarnFolded
	{
		std::string head;   // the alert's first line, as written
		uint32_t pc;        // the PC it was met at
		uint64_t count;     // the times it came again since it, or its last count, was written
	};
	std::vector<WarnFolded> warnFolded;                   // in the order they were first written
	std::unordered_map<std::string, size_t> warnIndex;    // head and PC -> warnFolded
	// _warn's answer: the warning's entry in warnFolded, or WARN_NOT_KEPT when the fold was full and it wasn't kept.
	static constexpr size_t WARN_NOT_KEPT = static_cast<size_t>(-1);
	size_t _warn(const std::string& head, const std::string& note = std::string());
	void _warnCount(size_t index);                        // one more of warnFolded[index]
	std::vector<size_t> warnPending;                      // the entries with a count to write, so a flush reads no others
	uint64_t warnUnkept = 0;                              // new heads past WARN_FOLD_MAX, since the last flush
	bool warnFullSaid = false;                            // that new heads are no longer written has been said

	// The heads of one kind of alert at one PC (#122): `kind` is the caller's literal, as WarnLast's.
	struct WarnFamily
	{
		std::string head;     // the first one written, which names the family in its count
		uint32_t written = 0; // heads of it written, up to WARN_FAMILY_MAX
		uint64_t more = 0;    // alerts of it counted without a head since the last flush
	};
	std::map<std::pair<const char*, uint32_t>, WarnFamily> warnFamilies;
	std::vector<WarnFamily*> warnFamiliesPending;         // the ones with `more` to write
	// True when `kind` at this PC has had its heads: the alert is counted and its head is not formatted.
	bool _warnCapped(const char* kind);
	void _warnInFamily(const char* kind, const std::string& head, size_t keptBefore);

	// The last alert counted (#71). A program in an exception loop raises the same alert at the same PC tens of
	// millions of times (cJSON's misc_tests on the default stack: 121 million instruction fetch address errors in
	// 3,000 frames), and formatting its head and its key each time to find it folded was most of the run's time
	// (the profile is in docs/decisions.md). An alert whose fields and PC are the last one's is counted at once in
	// the entry _warn gave it, which is what _warn would do after formatting: the output and the CPU are the same.
	struct WarnLast
	{
		const char* kind;   // the format or the access its head is written from (a literal of the caller)
		uint32_t a, b, c;   // the values its head is formatted from
		uint32_t pc;        // the PC it was met at (the key's PC in _warn)
		size_t index;       // its entry in warnFolded, WARN_NOT_KEPT when there is none to count in
	};
	WarnLast warnLast{ nullptr, 0, 0, 0, 0, WARN_NOT_KEPT };
	bool _warnAgain(const char* kind, uint32_t a, uint32_t b, uint32_t c);
	void _warnKeep(const char* kind, uint32_t a, uint32_t b, uint32_t c, size_t index);

#include "sh2-private.inc"
};

}
