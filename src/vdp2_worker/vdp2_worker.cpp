/**
 *    Name:         vdp2_worker.cpp
 *    Description:  The frame's composition on a thread apart from the core (#162). htmlsaturn's vdp2-worker.js split
 *                  the VDP2's lines among web workers; here one thread takes the whole composition: the sprite's dots
 *                  and the VDP2's frame over them.
 *    Version:      0.5.0
 *    Created:      17-11-2026
 *    Modified:     31-12-2026 (0.5.0: #383, the walk apart from who draws, and a frame drawn by another composer),
 *                  28-12-2026 (0.4.0: #360, double density's fields each with its lines' registers), 27-12-2026 (#359:
 *                  each line with the VDP2 memory it had)
 *    Author:       Sebastian Toyos
 */

#include "vdp2_worker/vdp2_worker.h"

#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"

#include <algorithm>
#include <exception>
#include <utility>
#include <vector>

namespace saturn
{
namespace vdp2_worker
{
	// TVMD (180000H, ST-058-R2 p.16): LSMD, bits 7-6, at 11B is double-density interlace.
	static const uint32_t TVMD_AT = 0x00;
	static const int TVMD_LSMD_SHIFT = 6;
	static const int TVMD_LSMD_MASK = 0x3;
	static const int TVMD_LSMD_DOUBLE = 0x3;
	// The frame (machine::composeFrame): the VDP1's display bank read as the sprite layer's dots (#117), then the
	// VDP2's frame, which composes those dots with its screens by priority and color calculation in one rule
	// (Vdp2::_spriteImages, _resolveImages).
	// The VDP1's display bank as the sprite's dots on the lines [first, end).
	static bool publishDots(Vdp2& vdp2, Vdp1& vdp1, bool doubleDensity, int first, int end, std::string& error)
	{
		// #68: in double-density interlace each field takes the VDP1 bank drawn for it
		vdp1.weaveFields = doubleDensity;
		try { vdp1.publishSpriteLayer(vdp2.spriteDots, first, end); }
		catch(const std::exception& e) { vdp1.weaveFields = false; error = e.what(); return false; }
		vdp1.weaveFields = false;
		return true;
	}

	// One run of display lines, [vdp2.lineFirst, vdp2.lineEnd), with the registers and memory the machine holds; in double
	// density the picture's lines of one field (y & 1), or of both at -1.
	static bool composeRange(Vdp2& vdp2, Vdp1& vdp1, bool doubleDensity, int field, bool& displayOff, std::string& error)
	{
		std::unique_ptr<Vdp2::Vdp2Config> cfg(vdp2.configFromRegisters());
		displayOff = cfg->displayOff;
		if(vdp2.lineFirst > 0 && vdp2.lineFirst >= vdp2.height) return true;
		if(!publishDots(vdp2, vdp1, doubleDensity, vdp2.lineFirst, vdp2.lineEnd, error)) return false;
		// Double-density interlace: render() draws one field a call (vdp2.cpp), so the picture gets both fields of
		// these registers and memory, as the TV weaves them (#65); otherwise one call, as before.
		if(doubleDensity)
		{
			const int forced = vdp2.fieldForced;
			for(int f = 0; f < 2; f++)
			{
				if(field >= 0 && f != field) continue;
				vdp2.fieldForced = f;
				vdp2.render(cfg.get());
			}
			vdp2.fieldForced = forced;
		}
		else
			vdp2.render(cfg.get());
		return true;
	}

	// The processor's drawing of the runs.
	class Composed : public LineRuns
	{
	public:
		void begin(Vdp2&, Vdp1& vdp1) override
		{
			vdp1.publishSpriteWindow();   // the VDP2 reads the sprite window from the VDP1's display bank (#27)
		}
		bool run(Vdp2& vdp2, Vdp1& vdp1, bool doubleDensity, int field, bool& displayOff, std::string& error) override
		{
			return composeRange(vdp2, vdp1, doubleDensity, field, displayOff, error);
		}
	};

	// #339 and #359: a frame in whose display the program wrote registers, VRAM or colour RAM: each run of lines is
	// composed with what its lines were given (Vdp2::latchRegisterLine, SystemBus::beamLineBegins). From the bottom up:
	// the machine holds the last lines' memory, and each run above takes back the writes its lines did not see. The
	// registers and the memory are left as they were found, and the log with them. `regs` are the runs' registers and
	// `field` the lines of double density drawn (composeRange).
	//? In double density the memory is taken by the display's field line, for both lines of the picture it becomes: the
	//? memory the other field's lines had, on a TV the last field's, is not kept.
	static bool walkByLines(Vdp2& vdp2, Vdp1& vdp1, LineRuns& lines, bool doubleDensity, int field,
		const std::vector<Vdp2::LineRegisters>& regs, bool& displayOff, std::string& error)
	{
		SystemBus& bus = *vdp2.bus;
		std::vector<uint8_t>& bank = bus.vdp2Regs;
		const std::vector<uint8_t> end = bank;
		std::vector<SystemBus::BeamWrite>& log = bus.beamLog;

		// The display lines a run starts at, in order.
		std::vector<int> starts(1, 0);
		for(const Vdp2::LineRegisters& r : regs) starts.push_back(r.line);
		for(const SystemBus::BeamWrite& w : log) starts.push_back(w.line);
		std::sort(starts.begin(), starts.end());
		starts.erase(std::unique(starts.begin(), starts.end()), starts.end());

		const int scale = doubleDensity ? 2 : 1;   // lines of the picture to a display line
		lines.begin(vdp2, vdp1);
		size_t taken = log.size();   // log[taken..] are taken back
		size_t r = regs.size();
		bool ok = true, first = true;
		int below = VDP2_MAX_HEIGHT;
		for(size_t k = starts.size(); ok && k-- > 0;)
		{
			const int line = starts[k];
			while(taken > 0 && log[taken - 1].line > line) bus.beamSwap(log[--taken]);
			const int top = line * scale;
			// A run wholly past the picture's last line draws nothing, but the bottom one still says what displayOff is.
			if(top >= vdp2.height && line > 0) continue;
			while(r > 0 && regs[r - 1].line > line) r--;
			if(r > 0) std::copy(regs[r - 1].regs.begin(), regs[r - 1].regs.end(), bank.begin() + VDP2_LINE_REGS_FIRST);
			vdp2.lineFirst = top;
			vdp2.lineEnd = below;
			bool off = false;
			ok = lines.run(vdp2, vdp1, doubleDensity, field, off, error);
			if(first) displayOff = off;
			first = false;
			below = top;
		}
		while(taken < log.size()) bus.beamSwap(log[taken++]);
		vdp2.lineFirst = 0;
		vdp2.lineEnd = VDP2_MAX_HEIGHT;
		bank = end;
		return ok;
	}

	bool composeOn(Vdp2& vdp2, Vdp1& vdp1, bool& displayOff, std::string& error)
	{
		// What a pixel leaves only where a rule needs it (its coefficient's line colour, the gradation's dot) and the
		// last pixel's own: from 0 each frame, so that what a save state holds of them is this frame's, whoever drew the
		// ones before it (#383). Nothing reads them but on a dot of this frame that wrote them.
		std::fill(vdp2._lncOfPixel.begin(), vdp2._lncOfPixel.end(), uint8_t(0));
		std::fill(vdp2._gradDots.begin(), vdp2._gradDots.end(), uint8_t(0));
		std::fill(vdp2.spriteLineColor.begin(), vdp2.spriteLineColor.end(), uint8_t(0));
		vdp2._pix = Vdp2::PixelInfo();
		vdp1._spi = Vdp1::SpriteInfo();
		Composed composed;
		return walkFrame(vdp2, vdp1, composed, displayOff, error);
	}

	bool walkFrame(Vdp2& vdp2, Vdp1& vdp1, LineRuns& lines, bool& displayOff, std::string& error)
	{
		const bool doubleDensity = ((vdp2._r(TVMD_AT) >> TVMD_LSMD_SHIFT) & TVMD_LSMD_MASK) == TVMD_LSMD_DOUBLE;
		// whether some line was drawn with other registers than the frame's end's
		const auto moved = [&vdp2](const std::vector<Vdp2::LineRegisters>& lines) {
			return !lines.empty() && (lines.size() > 1 ||
				!std::equal(lines[0].regs.begin(), lines[0].regs.end(), vdp2.bus->vdp2Regs.begin() + VDP2_LINE_REGS_FIRST));
		};
		// #360: double density's two fields have their lines' registers apart: the one this frame's display scanned, and
		// the other, the last frame's. Each is composed by itself when either differs from the end's.
		if(doubleDensity && (moved(vdp2.lineRegisters) || moved(vdp2.lineRegistersBefore)))
		{
			bool ok = true;
			for(int f = 0; ok && f < 2; f++)
			{
				const bool scanned = f == vdp2.lineField;
				bool off = false;
				ok = walkByLines(vdp2, vdp1, lines, doubleDensity, f, scanned ? vdp2.lineRegisters : vdp2.lineRegistersBefore,
					off, error);
				if(scanned) displayOff = off;
			}
			return ok;
		}
		static const std::vector<Vdp2::LineRegisters> none;
		const bool registersMoved = !doubleDensity && moved(vdp2.lineRegisters);
		if(registersMoved || !vdp2.bus->beamLog.empty())
			return walkByLines(vdp2, vdp1, lines, doubleDensity, -1, doubleDensity ? none : vdp2.lineRegisters, displayOff, error);

		lines.begin(vdp2, vdp1);
		return lines.run(vdp2, vdp1, doubleDensity, -1, displayOff, error);
	}

	FrameComposer::FrameComposer() = default;

	FrameComposer::~FrameComposer()
	{
		stop();
	}

	void FrameComposer::waitIdle(std::unique_lock<std::mutex>& guard)
	{
		finished.wait(guard, [this] { return !busy; });
	}

	bool FrameComposer::submit(SystemBus& bus, Vdp2& vdp2, Vdp1& vdp1, int64_t number, FrameDone done, std::string& error)
	{
		{
			std::unique_lock<std::mutex> guard(lock);
			waitIdle(guard);
			if(!failure.empty()) { error = failure; return false; }
		}
		// The thread waits for a job: the shadow is this thread's until busy is set.
		if(!shadowBus)
		{
			shadowBus = std::make_unique<SystemBus>();
			shadowVdp2 = std::make_unique<Vdp2>(shadowBus.get());
			shadowVdp1 = std::make_unique<Vdp1>(shadowBus.get());
		}
		if(!seeded)
		{
			shadowVdp2->copyOutput(vdp2);
			shadowVdp1->copyOutput(vdp1);
			seeded = true;
		}
		// Everything the composition reads. A source added to Vdp2::render or Vdp1::publishSpriteLayer goes here too.
		shadowBus->vdp2Vram = bus.vdp2Vram;
		shadowBus->cram = bus.cram;
		shadowBus->beamLog = bus.beamLog;   // #359: what each line had of those two
		shadowBus->vdp2Regs = bus.vdp2Regs;
		shadowBus->vdp1Regs = bus.vdp1Regs;
		shadowBus->vdp1Fb = bus.vdp1Fb;   // double-density interlace weaves the bank being drawn (#68)
		shadowVdp2->copyComposeInput(vdp2);
		shadowVdp1->copyComposeInput(vdp1);
		// What composing in line changes of the machine and the next frame can read: the VDPs' geometry and the
		// VDP1's colour RAM mode. The buffers wait for sync().
		vdp2.configureResolution();
		vdp1.configureOutput();
		owed = true;

		if(!thread.joinable()) thread = std::thread(&FrameComposer::run, this);
		{
			std::lock_guard<std::mutex> guard(lock);
			jobNumber = number;
			jobDone = std::move(done);
			busy = true;
		}
		posted.notify_one();
		return true;
	}

	bool FrameComposer::sync(SystemBus& bus, Vdp2& vdp2, Vdp1& vdp1, std::string& error)
	{
		std::unique_lock<std::mutex> guard(lock);
		waitIdle(guard);
		if(owed && undrawn)
		{
			bool displayOff = false;
			if(!composeOn(*shadowVdp2, *shadowVdp1, displayOff, error)) failure = error;
			undrawn = false;
		}
		if(owed)
		{
			vdp2.copyOutput(*shadowVdp2);
			vdp1.copyOutput(*shadowVdp1);
			bus.vdp2SpriteWin = shadowBus->vdp2SpriteWin;
			owed = false;
		}
		if(!failure.empty()) { error = failure; return false; }
		return true;
	}

	void FrameComposer::invalidate()
	{
		std::unique_lock<std::mutex> guard(lock);
		waitIdle(guard);
		seeded = false;
		owed = false;
		undrawn = false;
		failure.clear();
	}

	void FrameComposer::setDrawer(FrameDrawer* next)
	{
		std::unique_lock<std::mutex> guard(lock);
		waitIdle(guard);
		drawer = next;
	}

	void FrameComposer::stop()
	{
		invalidate();
		{
			std::lock_guard<std::mutex> guard(lock);
			quit = true;
		}
		posted.notify_one();
		if(thread.joinable()) thread.join();
		quit = false;
		shadowVdp1.reset();
		shadowVdp2.reset();
		shadowBus.reset();
	}

	void FrameComposer::run()
	{
		std::unique_lock<std::mutex> guard(lock);
		for(;;)
		{
			posted.wait(guard, [this] { return busy || quit; });
			if(!busy) return;
			const int64_t number = jobNumber;
			const FrameDone done = std::move(jobDone);
			FrameDrawer* const draws = drawer;
			guard.unlock();
			std::string error;
			bool drawn = false;
			// A failure here is the core thread's to report: nothing may escape the thread.
			try
			{
				bool displayOff = false;
				if(draws)
				{
					// The processor's composition, now or in sync(), starts from the size the machine's VDP2 had.
					const int width = shadowVdp2->width, height = shadowVdp2->height;
					drawn = draws->draw(*shadowVdp2, *shadowVdp1, number);
					shadowVdp2->_resize(width, height);
				}
				if(!drawn && composeOn(*shadowVdp2, *shadowVdp1, displayOff, error) && done) done(*shadowVdp2, number, displayOff);
			}
			catch(const std::exception& e) { error = e.what(); }
			guard.lock();
			if(!error.empty()) failure = error;
			undrawn = drawn;
			busy = false;
			finished.notify_all();
		}
	}
}
}
