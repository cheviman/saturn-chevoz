/**
 *    Name:         sh2_state.cpp
 *    Description:  The SH-2's part of the save state (#91): the registers, the bus timing, the interrupts, the cache
 *                  and the on-chip modules, walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.2.8
 *    Created:      29-11-2026
 *    Modified:     28-12-2026 (0.2.8: #378, when the slave last let go of the bus), 26-12-2026 (0.2.7: #348, the SCI receiver's character; 0.2.6: #347, the CCR writes that wait; 0.2.5: #307, the bus record), 08-12-2026
 *    Author:       Sebastian Toyos
 */

#include "sh2/sh2.h"
#include "machine/state_io.h"

// A cache line's bytes (SH7604 Hardware Manual, 8.1, p. 213): what a fetch reads from cacheData at icLastOff (#131).
#define STATE_CACHE_LINE_BYTES	16

namespace saturn
{
	namespace
	{
		// A prescaled timer's cached period: its shift fits a 32-bit count and the period is that shift's, as the
		// _xxxRecalc functions leave the pair (#131).
		template<class Timer>
		void requirePrescaler(const StateIo& s, const Timer& t, const char* field)
		{
			s.require(static_cast<uint32_t>(t.shift) < 32 && static_cast<uint32_t>(t.period) == (1u << (t.shift & 31)), field);
		}
	}

	void Sh2::serialize(StateIo& s)
	{
		s.tag("sh2");
		_timersSync();
		if(s.loading) timersLeft = timersSpan = 0;
		s.io(bcr1);
		s.io(r);
		s.io(pc);
		s.io(pr);
		s.io(gbr);
		s.io(vbr);
		s.io(sr);
		s.io(mach);
		s.io(macl);
		s.io(cycles);
		s.io(busWait);
		s.io(busCarry);
		s.io(busFree);
		s.io(writeBufFree);
		s.ioMax(busHolds, BUS_HOLDS_MOST, "bus record");
		s.ioMax(busRan, BUS_HOLDS_MOST, "slave's accesses ahead");
		s.ioCount(busRanDone, busRan.size(), "slave's accesses met");
		s.io(busTaken);
		s.io(busArbitration);
		s.io(busClock);
		s.io(halted);
		s.io(sleeping);
		s.io(nmiPending);
		s.io(idle);
		s.io(idleBackPC);
		s.io(writeOnWrap);
		s.io(readInternalReg);
		s.io(idleSnap);
		s.io(histPc);
		s.ioIndex(histIdx, histPc.size(), "SH-2 PC history position");
		s.io(aeCpu);
		s.io(aeLate);
		s.io(aePc);
		s.io(aeNext);
		s.io(executing);
		s.io(aeDma);
		s.io(aeMuted);
		s.io(inSlot);
		s.io(slotIllegal);
		s.io(irqPending);
		s.io(irqLevelMax);
		s.io(irqHold);
		s.io(cacheData);
		s.io(cacheTags);
		s.io(cacheLru);
		s.io(cacheOn);
		s.io(cacheCcr);
		s.ioCount(ccrPending, CCR_PENDING, "SH-2 CCR writes waiting");
		for(CcrPending& w : ccrQueue)
		{
			s.io(w.value);
			s.io(w.hits);
			s.io(w.left);
		}
		s.io(ccrLong);
		s.io(cacheThroughRead);
		s.io(icLastLine);
		s.io(cacheOwedHistory);
		s.io(cacheOwedThis);
		s.io(lastFetchAddr);
		s.ioCount(icLastOff, cacheData.size() - STATE_CACHE_LINE_BYTES, "SH-2 fetch shortcut offset");
		s.ioIndex(icLastEntry, cacheLru.size(), "SH-2 fetch shortcut entry");
		s.ioIndex(icLastWay, cacheTags.size() / cacheLru.size(), "SH-2 fetch shortcut way");
		// The on-chip modules' registers: walked by their fields, so a field added to one fails the walk's review instead of riding along unseen.
		s.io(divu.dvsr);
		s.io(divu.dvdnth);
		s.io(divu.dvdntl);
		s.io(divu.dvdntuh);
		s.io(divu.dvdntul);
		s.io(divu.dvcr);
		s.io(divu.vcrdiv);
		s.io(dmac.sar);
		s.io(dmac.dar);
		s.io(dmac.tcr);
		s.io(dmac.chcr);
		s.io(dmac.vcrdma);
		s.io(dmac.drcr);
		s.io(dmac.dmaor);
		s.io(dmac.teRead);
		s.io(dmac.dmaorRead);
		s.io(frt.ocra);
		s.io(frt.ocrb);
		s.io(frt.remainder);
		s.io(frt.shift);
		s.io(frt.period);
		s.io(frt.active);
		s.io(frt.flagsRead);
		s.io(frt.temp);
		s.io(wdt.remainder);
		s.io(wdt.shift);
		s.io(wdt.period);
		s.io(wdt.active);
		s.io(wdt.ovfRead);
		s.io(wdt.wovfRead);
		s.io(rtc.remainder);
		s.io(rtc.shift);
		s.io(rtc.period);
		s.io(rtc.active);
		s.io(rtc.cmfRead);
		requirePrescaler(s, frt, "SH-2 FRT prescaler");
		requirePrescaler(s, wdt, "SH-2 WDT prescaler");
		requirePrescaler(s, rtc, "SH-2 refresh timer prescaler");
		s.io(sci.tsrUntil);
		s.io(sci.cyclesChar);
		s.io(sci.tsr);
		s.io(sci.flagsRead);
		s.io(sci.rxStart);
		s.io(sci.rxDue);
		s.io(internalRegs);
		s.io(ubc.bara);
		s.io(ubc.bamra);
		s.io(ubc.barb);
		s.io(ubc.bamrb);
		s.io(ubc.bdrb);
		s.io(ubc.bdmrb);
		s.io(ubc.bbra);
		s.io(ubc.bbrb);
		s.io(ubc.brcr);
		s.io(ubc.data);
		s.io(ubc.fetch);
		s.io(ubc.dma);
		s.io(ubc.seqA);
		// bus, name, slave, traceEvents, tracing, alertIllegal, alertAddressError: config and wiring
		// _fetchPage, _fetchBuf, _fetchMask: cache, rebuilt from the bus's page table
		// sciOut: wiring, the front end's callback
		// sciFlushed: what sciOut has had, and not the machine's. A character that had ended when the state was
		// saved is the saved run's, whose sciFlush gave it at that frame's end, so this run doesn't give it again
		// (#144).
		if(s.loading) sciFlushed = _sciEnded(nullptr);
		if(s.loading) _sciDueRecalc();
		// bus.refreshEvery, bus.refreshTakes: worked out again from MCR, RTCSR and RTCOR (#125)
		if(s.loading) _refreshRecalc();
		// warnFolded, warnIndex, warnLast: diagnostic, the folded warnings' counts
	}
}
