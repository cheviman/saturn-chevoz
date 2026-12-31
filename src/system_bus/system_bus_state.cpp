/**
 *    Name:         system_bus_state.cpp
 *    Description:  The System Bus's part of the save state (#91): the memory, the MMIO registers, the CD block,
 *                  the SMPC, the SCSP, the input ports and the video timing, walked in one order for saving and
 *                  loading (machine/state_io.h).
 *    Version:      0.3.17
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (0.3.17: #391, SmpcPending's emplace with clang), 31-12-2026 (0.3.16: #390, the sections' names for a test), 27-12-2026 (0.3.15: #351, the direct-mode handshake), 22-12-2026 (0.3.14: #284, the seek's report), 21-12-2026 (0.3.10: #161, vdp1EraseDisplayManual; 0.3.11: #269, rtcWeekdayOffset; 0.3.12: #171, SmpcPending's at; 0.3.13: #314, scuDmaEndKept), 17-12-2026 (0.3.8: #280, scuRisePassed; 0.3.9: main's 0.3.7 merged, the late PEND's wait, #285), 16-12-2026 (0.3.7: #280, scuHeld; 0.3.6: the drive's first Play lock and the auth's wait, #235,
 *                  #254), 09-12-2026
 *    Author:       Sebastian Toyos
 */

#include "system_bus/system_bus.h"
#include "machine/state_io.h"
#include "vdp2/vdp2.h"

#include <optional>

// The bus's buffers, as SystemBus's constructor sizes them: the VDP1's 512 KB of VRAM and 256 KB frame buffer, the
// VDP2's 512 KB of VRAM, 4 KB of color RAM and 512 bytes of registers, and the VDP1's 32 bytes of registers. The
// chips index them with their address masks, unchecked (#131).
#define STATE_VDP1_VRAM_BYTES	0x80000
#define STATE_VDP1_FB_BYTES	0x40000
#define STATE_VDP2_VRAM_BYTES	0x80000
#define STATE_CRAM_BYTES	0x1000
#define STATE_VDP2_REG_BYTES	0x200
#define STATE_VDP1_REG_BYTES	0x20
// The sprite window's mask, a byte a dot of the widest and tallest picture (publishSpriteWindow).
#define STATE_SPRITE_WINDOW_BYTES	(VDP2_MAX_WIDTH * VDP2_MAX_HEIGHT)
// The CD block: the code of no filter or partition, the table of contents' entries (tracks 0 to 100, _cdBuildToc),
// and the transfer's virtual buffers (_cdDtReadWord's codes), whose words are their arrays' bytes in pairs.
#define STATE_CD_NONE		0xFF
#define STATE_CD_TOC_ENTRIES	101
#define STATE_CD_VIRT_TOC	0xFF
#define STATE_CD_VIRT_SUBQ	0xFE
#define STATE_CD_VIRT_SUBRW	0xFD
// The file table's entries past "." and "..": _cdFlsReadDir stops there, and Get File Info gives 6 words of each.
#define STATE_CD_FILE_ENTRIES	0xFE
// SCU DMA's levels (SCU User's Manual), the interrupt status register's bits and the MIDI-OUT FIFO's bytes (ST-077-R2
// p. 98); the VDP2 write buffer's bound is VDP2_WRITE_BUFFER_WORDS (system_bus.h).
#define STATE_SCU_DMA_LEVELS	3
#define STATE_SCU_IST_BITS	32
#define STATE_MIDI_FIFO_BYTES	4

namespace saturn
{
	static void walkCdPos(StateIo& s, SystemBus::CdPos& v)
	{
		s.io(v.status);
		s.io(v.fad);
		s.io(v.relFad);
		s.io(v.tno);
		s.io(v.idx);
		s.io(v.ctrlAdr);
		s.io(v.isCdrom);
		s.io(v.repcount);
	}

	static void walkCdTrack(StateIo& s, SystemBus::CdTrack& v)
	{
		s.io(v.valid);
		s.io(v.lba);
		s.io(v.control);
		s.io(v.adr);
	}

	static void walkCdFilter(StateIo& s, SystemBus::CdFilter& v)
	{
		s.io(v.mode);
		s.io(v.fad);
		s.io(v.range);
		s.io(v.file);
		s.io(v.channel);
		s.io(v.submode);
		s.io(v.submodeMask);
		s.io(v.cinfo);
		s.io(v.cinfoMask);
		s.io(v.connTrue);
		s.io(v.connFalse);
		// _cdFilterBuffer takes part[connTrue] and filters[connFalse].
		for(int32_t to : { v.connTrue, v.connFalse })
			s.require(to == STATE_CD_NONE || (to >= 0 && to < static_cast<int32_t>(SystemBus::CD_PARTITIONS)), "CD filter connection");
	}

	static void walkScuDspInt(StateIo& s, SystemBus::ScuDspInt& v)
	{
		s.ioIndex(v.bit, STATE_SCU_IST_BITS, "SCU interrupt's bit");	// shifted by it
		s.io(v.level);
		s.io(v.vec);
	}

	static void walkScuDmaRun(StateIo& s, SystemBus::ScuDmaRun& v)
	{
		s.io(v.at);
		s.ioIndex(v.level, STATE_SCU_DMA_LEVELS, "SCU DMA transfer's level");
		s.io(v.begun);
		s.io(v.lastEntry);
		s.io(v.bBus);
		s.io(v.step);
		s.io(v.held);
		s.io(v.mode);
		s.io(v.readAdd);
		s.io(v.writeAdd);
		s.io(v.srcStart);
		s.io(v.table);
		s.io(v.src);
		s.io(v.dst);
		s.io(v.cnt);
		s.io(v.done);
	}

	static void walkCdToc(StateIo& s, SystemBus::CdToc& v)
	{
		s.ioEachMax(v.tracks, walkCdTrack, STATE_CD_TOC_ENTRIES, "CD table of contents");
		s.require(v.tracks.size() == STATE_CD_TOC_ENTRIES, "CD table of contents");
		s.ioIndex(v.last, STATE_CD_TOC_ENTRIES, "CD last track");
		s.ioIndex(v.first, STATE_CD_TOC_ENTRIES, "CD first track");
		s.io(v.discType);
	}

	static void walkCdDt(StateIo& s, SystemBus::CdDt& v)
	{
		s.io(v.active);
		s.io(v.writing);
		s.ioMax(v.list, SystemBus::CD_BUFFERS, "CD transfer's buffer list");
		s.io(v.currentIdx);
		s.io(v.total);
		s.io(v.freeAtEnd);
		s.io(v.fnum);
		s.io(v.offWord);
		s.io(v.remaining);
		s.io(v.cutAt);
	}

	// The words of a transfer's buffer `b`: a sector buffer's, or one of the virtual ones a read takes; 0 for a code
	// that names none. A write goes into sector buffers only.
	static uint64_t cdBufferWords(const SystemBus::CdState& cd, int32_t b, bool writing)
	{
		if(b >= 0 && b < static_cast<int32_t>(SystemBus::CD_BUFFERS)) return SystemBus::CD_SECTOR_SIZE / 2;
		if(writing) return 0;
		if(b == STATE_CD_VIRT_TOC) return cd.tocBuf.size() / 2;
		if(b == STATE_CD_VIRT_SUBQ) return cd.subQ.size() / 2;
		if(b == STATE_CD_VIRT_SUBRW) return cd.subRW.size() / 2;
		if(b == static_cast<int32_t>(SystemBus::CD_FI_BUFVIRT)) return cd.fileInfo.size() / 2;
		return 0;
	}

	// The transfer's list and position against the buffers they index (_cdDtReadWord, _cdDtWriteWord, End Data
	// Transfer) (#131).
	static void requireCdDt(const StateIo& s, const SystemBus::CdState& cd)
	{
		const auto& dt = cd.dt;
		for(int32_t b : dt.list) s.require(cdBufferWords(cd, b, dt.writing) > 0, "CD transfer's buffer");
		s.require(dt.currentIdx >= 0 && static_cast<size_t>(dt.currentIdx) <= dt.list.size(), "CD transfer's list position");
		s.require(dt.fnum == STATE_CD_NONE || (dt.fnum >= 0 && dt.fnum < static_cast<int32_t>(SystemBus::CD_PARTITIONS)), "CD transfer's filter");
		if(!dt.active || dt.remaining == 0) return;
		s.require(static_cast<size_t>(dt.currentIdx) < dt.list.size(), "CD transfer's list position");
		if(static_cast<size_t>(dt.currentIdx) >= dt.list.size()) return;
		const uint64_t end = static_cast<uint64_t>(dt.offWord) + dt.remaining;
		s.require(end <= cdBufferWords(cd, dt.list[dt.currentIdx], dt.writing), "CD transfer's words");
	}

	static void walkCdLate(StateIo& s, SystemBus::CdLate& v)
	{
		s.io(v.rest);
		s.io(v.bits);
	}

	static void walkCdCopy(StateIo& s, SystemBus::CdCopy& v)
	{
		s.io(v.active);
		s.io(v.move);
		s.ioMax(v.list, SystemBus::CD_BUFFERS, "CD copy's buffers");
		for(int32_t b : v.list) s.require(b >= 0 && b < static_cast<int32_t>(SystemBus::CD_BUFFERS), "CD copy's buffer");
		s.io(v.next);
		s.require(!v.active || v.next < v.list.size(), "CD copy's place");
		s.io(v.src);
		s.io(v.dst);
		s.require(!v.active || (v.src < SystemBus::CD_PARTITIONS && v.dst < SystemBus::CD_PARTITIONS), "CD copy's partitions");
		s.io(v.error);
		s.io(v.rest);
	}

	static void walkCdFls(StateIo& s, SystemBus::CdFls& v)
	{
		s.io(v.active);
		s.io(v.doAuth);
		s.io(v.abort);
		s.io(v.authDelay);   // #254, version 38
		s.io(v.authHeld);    // #208, version 56
		s.ioIndex(v.pnum, SystemBus::CD_PARTITIONS, "CD filesystem's partition");
		s.io(v.pbuf);
		s.ioIndex(v.pbufOffs, v.pbuf.size(), "CD filesystem's buffer position");
		s.io(v.totalCount);
		s.io(v.totalMax);
		s.io(v.record);
		s.io(v.recordCount);
		s.io(v.fioffs);
		s.io(v.fiaoffs);
		s.io(v.genStep);
		s.io(v.readI);
		s.io(v.gen);
		s.io(v.takeRest);   // #180, version 64
	}

	static void walkCdState(StateIo& s, SystemBus::CdState& v)
	{
		s.io(v.repetitionsDone);
		// A CdState this load has just made is empty: the sizes are the block's, not the buffers' (#131).
		s.ioSized(v.data, static_cast<size_t>(SystemBus::CD_BUFFERS) * SystemBus::CD_SECTOR_SIZE, "CD sector buffers");
		s.ioMax(v.free, SystemBus::CD_BUFFERS, "CD free buffer list");
		s.ioSized(v.part, SystemBus::CD_PARTITIONS, "CD partitions");
		const auto isBuffer = [](int32_t b) { return b >= 0 && b < static_cast<int32_t>(SystemBus::CD_BUFFERS); };
		for(int32_t b : v.free) s.require(isBuffer(b), "CD free buffer");
		for(const auto& partition : v.part)
		{
			s.require(partition.size() <= SystemBus::CD_BUFFERS, "CD partition's length");
			for(int32_t b : partition) s.require(isBuffer(b), "CD partition's buffer");
		}
		s.ioEachMax(v.filters, walkCdFilter, SystemBus::CD_PARTITIONS, "CD filters");
		s.require(v.filters.size() == SystemBus::CD_PARTITIONS, "CD filters");
		s.io(v.driveConn);
		s.require(v.driveConn == STATE_CD_NONE || (v.driveConn >= 0 && v.driveConn < static_cast<int32_t>(SystemBus::CD_PARTITIONS)), "CD drive's filter");
		s.io(v.lastDest);
		walkCdPos(s, v.pos);
		s.io(v.phase);
		s.io(v.currentSector);
		s.io(v.accum);
		s.io(v.playStart);
		s.io(v.playEnd);
		s.io(v.playRepeat);
		s.io(v.playEndIrq);
		s.io(v.pendLateRest);   // #285, version 41 (39 on main before round sdk01-r9 merged)
		s.io(v.seekRemaining);
		s.io(v.seekReportRest);   // #284, version 49, with the two after it
		s.io(v.seekBusyRest);
		s.io(v.seekFromFad);
		s.io(v.reportRest);   // #331, version 54
		s.io(v.sectorsAfterSeek);
		s.io(v.playLockPending);   // #235, version 38
		s.io(v.trayReports);   // #208, version 57, with the three after it
		s.io(v.startReported);
		s.io(v.hasKept);
		s.io(v.kept);
		s.io(v.endShown);
		s.io(v.audioPend);
		s.io(v.readLeft);
		s.io(v.readPart);
		s.io(v.standbySeconds);
		s.io(v.pausedFor);
		s.io(v.playCmdStart);
		s.io(v.playCmdEnd);
		s.io(v.playCmdRep);
		s.io(v.scanMode);
		s.io(v.scanCount);
		s.io(v.scanBuf);
		s.io(v.fadSearch.fad);
		s.io(v.fadSearch.pnum);
		s.io(v.fadSearch.spos);
		s.io(v.authType);
		walkCdDt(s, v.dt);
		s.ioEachMax(v.late, walkCdLate, SystemBus::CD_LATE_MOST, "CD flags to come");   // #180, version 66
		s.io(v.settingRest);
		s.io(v.dataRest);   // #180, version 66
		s.io(v.requestFresh);
		walkCdCopy(s, v.copy);
		s.io(v.getSecLen);
		s.io(v.putSecLen);
		s.io(v.computedSize);
		s.io(v.resultsRead);
		walkCdToc(s, v.toc);
		s.io(v.tocBuf);
		s.io(v.subQ);
		s.io(v.subRW);
		s.io(v.fileInfo);
		s.io(v.fileInfoValid);
		s.ioCount(v.fileInfoCount, STATE_CD_FILE_ENTRIES, "CD file table's count");
		s.io(v.fileInfoOffs);
		s.io(v.fileInfoMore);
		s.io(v.rootDir);
		s.io(v.rootDirValid);
		walkCdFls(s, v.fls);
		requireCdDt(s, v);	// after the file table and the TOC: the virtual buffers it may name
	}

	static void walkScspState(StateIo& s, SystemBus::ScspState& v)
	{
		s.io(v.sample);
		s.io(v.tCount);
		s.io(v.tReload);
		s.ioCount(v.midiOutCount, STATE_MIDI_FIFO_BYTES, "MIDI-OUT FIFO's count");
		s.io(v.midiOutLeft);
		s.io(v.dmaInProgress);
		s.io(v.dmaRemaining);
		s.io(v.dmaFrac);
		// The sound side's clock within a sample (#195): scspRun steps the chip when it reaches the sample's end.
		s.io(v.phase68k);
		s.require(v.phase68k >= 0 && v.phase68k < SystemBus::SCSP_M68K_CYCLES_PER_SAMPLE, "SCSP's 68000 clock in its sample");
		s.io(v.stealFrac);
		s.require(v.stealFrac >= 0.0 && v.stealFrac <= 1.0, "SCSP DMA's share of the 68000");
		// $408's slot shown after a change of MSLC (#332).
		s.io(v.caPrevSlot);
		s.require(v.caPrevSlot < 32, "SCSP's monitored slot");
		s.io(v.caChangeAt);
	}

	static void walkController(StateIo& s, Controller& v)
	{
		s.io(v.kind);
		s.require(v.kind <= CONTROLLER_6P, "controller's kind");
		s.io(v.a);
		s.io(v.b);
		s.io(v.ax);
		s.io(v.ay);
		s.io(v.az);
		s.io(v.ar);
		s.io(v.al);
		s.io(v.bx);
		s.io(v.by);
		s.io(v.bz);
		s.io(v.wheel);
		s.io(v.mouseButtons);
		s.io(v.mouseDx);
		s.io(v.mouseDy);
		s.io(v.key);
		s.io(v.keyMake);
		s.io(v.keyBreak);
		s.io(v.capsLock);
		s.io(v.numLock);
		s.io(v.scrollLock);
		s.io(v.gunX);
		s.io(v.gunY);
		s.io(v.gunTrigger);
		s.io(v.gunStart);
		s.io(v.gunLight);
	}

	static void walkSmpcPending(StateIo& s, SystemBus::SmpcPending& v)
	{
		s.io(v.remaining);
		s.io(v.irq);
		s.io(v.busyAfter);
		s.io(v.at);   // #171, version 44: EV_SMPC's cycle, the scheduler's queue holding the event
	}

	void SystemBus::serialize(StateIo& s)
	{
		s.tag("system_bus");
		s.part("work RAM, backup RAM, sound RAM");
		s.io(wramLow);
		s.io(wramHigh);
		s.io(backupRam);
		s.io(backupDirty);
		s.io(cdBootRest);
		s.io(soundRam);
		s.part("VDP1 and VDP2 memory and registers");
		s.ioSized(vdp1Vram, STATE_VDP1_VRAM_BYTES, "VDP1 VRAM");
		s.ioSized(vdp1Fb, STATE_VDP1_FB_BYTES, "VDP1 frame buffer");
		s.ioSized(vdp2Vram, STATE_VDP2_VRAM_BYTES, "VDP2 VRAM");
		s.ioSized(cram, STATE_CRAM_BYTES, "color RAM");
		s.ioSized(vdp2Regs, STATE_VDP2_REG_BYTES, "VDP2 registers");
		s.ioMax(vdp2SpriteWin, STATE_SPRITE_WINDOW_BYTES, "sprite window mask");
		s.io(cramMirror);
		s.ioSized(vdp1Regs, STATE_VDP1_REG_BYTES, "VDP1 registers");
		s.io(vdp1ChangeManual);
		s.io(vdp1EraseManual);
		s.io(vdp1EraseDisplayManual);
		s.io(vdp1PlotRequest);
		s.io(_doorbellInBurst);
		s.part("SCU, SMPC and CD block registers");
		s.io(scuRegs);
		s.io(smpc);
		s.io(cdRegs);
		s.io(cdHostCr);
		s.io(cdHirq);
		s.io(cdSignaturePresent);
		bool hasCd = cd != nullptr;
		s.io(hasCd);
		if(s.loading && hasCd && !cd) cd = std::make_unique<CdState>();
		if(s.loading && !hasCd) cd.reset();
		if(hasCd) walkCdState(s, *cd);
		s.part("SCU interrupts, timers and DMA");
		s.ioEachFixed(scuInts, walkScuDspInt, "SCU interrupt table");
		s.io(scuTimer0);
		s.io(scuTimer1Count);
		s.io(scuTimer1Stopped);
		s.io(scuTimer1MatchT0);   // #110, version 5; its pending 0 is in the scheduler's queue
		s.io(scuHeld);   // #280, version 39: the sources taken since the last IMS write, in the masked ones' latch's place
		s.io(scuRisePassed);   // #280, version 40: the sources passed at their rise and not taken, their IST bit standing
		s.io(scuDmaEndKept);   // #314, version 48: the DMA ends that wait for their level's next transfer to stop
		// A transfer in flight between two frames (#126), with where it is (#145): without it its end interrupt never
		// comes in the loaded run, its data stops moving, and the engine would be free before it is.
		s.ioEach(scuDmaRuns, walkScuDmaRun);
		s.part("CD block command");
		s.io(cdHirqMask);
		s.io(cdCmdPending);
		s.io(cdCmdCr);
		s.io(cdCmdWaited);   // #180, version 64, with the one after it
		s.io(cdCmdAt);
		// The CD block's SH-1 board (#179, version 27). A state of one CD block does not load into the other: the
		// firmware is the caller's (--cdblock-firmware), not the state's.
		bool hasBoard = cdBoard != nullptr;
		s.io(hasBoard);
		if(s.loading && hasBoard != (cdBoard != nullptr))
			throw StateError(hasBoard ? "the state has the CD block's SH-1 board, this run the high-level CD block" : "the state has the high-level CD block, this run the SH-1 board");
		if(cdBoard) { s.part("CD block board"); cdBoard->serialize(s); s.part("after the board"); }
		s.part("controllers");
		for(auto& p : ports) walkController(s, p);
		for(auto& tap : tapConnectors)
			for(auto& connector : tap) walkController(s, connector);
		for(auto& h : portHandshakes)   // #351, version 62
		{
			s.io(h.selected);
			s.io(h.tr);
			s.io(h.changes);
		}
		s.part("SMPC and clock");
		s.io(intbackPeriphPending);
		s.io(intbackStream);
		s.ioCount(intbackStreamSent, intbackStream.size(), "INTBACK's position in its collection");
		bool hasSmpcPending = smpcPending.has_value();
		s.io(hasSmpcPending);
		if(s.loading && !hasSmpcPending) smpcPending.reset();
		if(hasSmpcPending)
		{
			// SmpcPending{} and not emplace() (#391): the struct is nested and its `at` has a default member initializer, which is
			// read only once SystemBus is complete (C++17 [class.mem], complete-class context). libstdc++'s optional asks inside
			// SystemBus whether it is default constructible, clang 18 answers no and keeps that answer, and emplace() is refused.
			if(s.loading) smpcPending.emplace(SmpcPending{});
			walkSmpcPending(s, *smpcPending);
		}
		s.io(intbackBit7);
		s.io(intbackIreg1);   // #104, version 20
		s.io(intbackAwaitVblankOut);
		s.io(intbackCollecting);
		s.io(intbackVblankOutLatency);   // #155, version 19
		s.io(intbackTimeOver);   // #287, version 50
		s.io(smpcSlaveOn);
		s.io(smpcDotsel);
		s.io(smpcResetHab);
		s.io(smpcSoundOn);
		s.io(smpcCdOn);
		s.io(netlinkDue);   // EV_NETLINK's cycle (#355)
		s.io(smpcCdHeld);
		s.io(cdBootFields);   // #103, version 19
		s.io(smpcAtEnd);
		s.io(smpcSmem);
		s.io(areaCode);
		s.io(rtcMs);
		s.io(rtcRemainderMs);
		s.io(rtcWeekdayOffset);   // #269, version 43
		s.part("SCSP");
		s.io(scspRam);
		walkScspState(s, scsp);
		s.part("video timing and writes");
		s.io(reset68k);
		s.io(tvstat);
		// latchFieldTiming's only values: the line's 427 or 455 dots; NTSC's field, its short one in interlace (#334)
		// or PAL's.
		s.io(cyclesPerLine);
		s.require(cyclesPerLine == CYCLES_PER_DOT * POINTS_PER_LINE || cyclesPerLine == CYCLES_PER_DOT * POINTS_PER_LINE_352, "line's cycles");
		s.io(cyclesHblank);
		s.io(linesPerFrame);
		s.require(linesPerFrame == FIELD_LINES_NTSC || linesPerFrame == FIELD_LINES_NTSC_SHORT
			|| linesPerFrame == FIELD_LINES_PAL, "field's lines");
		s.io(hblankLastLine);
		s.io(hcntLatch);
		s.io(vcntLatch);
		s.io(vdp2CpuGen);
		s.io(vdp2CpuSeen);
		s.io(vdp2CpuTimings);
		s.io(vdp2TimingsPerCycle);
		s.require(vdp2TimingsPerCycle == 4 || vdp2TimingsPerCycle == 8, "VDP2 access timings a cycle");
		s.ioMax(vdp2WriteDone, VDP2_WRITE_BUFFER_WORDS, "VDP2 write buffer");
		s.io(vdp2WriteLast);
		// #359, version 67: what the display lines had of VRAM and colour RAM. A frame's end keeps it for composing
		// that frame; a state saved under the display also goes on logging.
		s.ioMax(beamLog, BEAM_MAX, "VDP2 writes under the display");
		s.io(beamOn);
		s.io(beamLine);
		if(s.loading)
			for(const BeamWrite& w : beamLog)
				s.require((w.at & 1) == 0 && ((w.at & BEAM_CRAM) ? (w.at & ~BEAM_CRAM) < cram.size() : w.at < vdp2Vram.size()), "VDP2 write's address");
		// smpcSystemResetDue, smpcVdpResetDue: taken by the machine as smpcTick returns, false between two frames.
		// bootRom, logging, traceEvents: config (set at startup, not by the machine running).
		// cdReader, cpuMaster, cpuSlave, scuDsp, scspEngine, cart, mednafenDebugOut, plan, vdp2, slaveBurstStep, slaveCatchUp, ringWatch: wiring (connected by the machine's build,
		// or by who asked for it).
		// _mmioUnknown, _descAddr, _descType, _descN: diagnostics (--desc), not part of the run.
		// segmentCut, scuDmaAdvancing, initiator: scratch. The first is cleared as each segment starts and ends (stepsBlock),
		// the second is set only inside _scuDmaAdvance and the third (#328) while something runs, so none holds anything
		// between two frames.
		// pages, waitTable: cache, rebuilt by _buildPages and _buildWaits from the state above.
		if(s.loading) _buildPages();
	}
}
