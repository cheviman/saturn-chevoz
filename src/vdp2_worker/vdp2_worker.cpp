/**
 *    Name:         vdp2_worker.cpp
 *    Description:  The frame's composition on a thread apart from the core (#441). htmlsaturn's vdp2-worker.js split
 *                  the VDP2's lines among web workers; here one thread takes the whole composition, because the VDP1's
 *                  output reads what the VDP2 leaves.
 *    Version:      0.2.0
 *    Created:      17-11-2026
 *    Modified:     04-12-2026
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
	// The composed frame's bytes a dot (RGBA), and its alpha's place in them.
	static const size_t RGBA_BYTES = 4;
	static const size_t RGBA_ALPHA = 3;

	// The frame as htmlsaturn's frame.mjs composes it (index.html, drawTv): VDP2's layers, then VDP1's framebuffer
	// composed by priority, and every sprite pixel compose() leaves opaque (alpha not 0) put over the VDP2 frame,
	// byte by byte; the VDP2 frame keeps its own alpha.
	bool composeOn(Vdp2& vdp2, Vdp1& vdp1, bool& displayOff, std::string& error)
	{
		std::unique_ptr<Vdp2::Vdp2Config> cfg(vdp2.configFromRegisters());
		vdp1.publishSpriteWindow();   // the VDP2 reads the sprite window from the VDP1's display bank (#132)
		const bool doubleDensity = ((vdp2._r(TVMD_AT) >> TVMD_LSMD_SHIFT) & TVMD_LSMD_MASK) == TVMD_LSMD_DOUBLE;
		// Double-density interlace: render() draws one field a call (vdp2.cpp), so the picture gets both fields of
		// these registers and memory, as the TV weaves them (#211); otherwise one call, as before.
		if(doubleDensity)
		{
			const int forced = vdp2.fieldForced;
			vdp2.fieldForced = 0;
			vdp2.render(cfg.get());
			vdp2.fieldForced = 1;
			vdp2.render(cfg.get());
			vdp2.fieldForced = forced;
		}
		else
			vdp2.render(cfg.get());
		const std::vector<uint8_t>* sprites = nullptr;
		// #215: in double-density interlace each field takes the VDP1 bank drawn for it
		vdp1.weaveFields = doubleDensity;
		try { sprites = &vdp1.compose(&vdp2.priorities, &vdp2.fb, &vdp2.shadowOk, &vdp2.fbBeforeOffset, &vdp2.spriteShown, &vdp2._alpha, &vdp2.spriteLineColor); }
		catch(const std::exception& e) { vdp1.weaveFields = false; error = e.what(); return false; }
		vdp1.weaveFields = false;
		displayOff = cfg->displayOff;
		std::vector<uint8_t>& fb = vdp2.fb;
		for(size_t i = 0, n = std::min(sprites->size(), fb.size()); i + RGBA_ALPHA < n; i += RGBA_BYTES)
		{
			if((*sprites)[i + RGBA_ALPHA] == 0) continue;
			fb[i] = (*sprites)[i]; fb[i + 1] = (*sprites)[i + 1]; fb[i + 2] = (*sprites)[i + 2];
		}
		return true;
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
		// Everything the composition reads. A source added to Vdp2::render or Vdp1::compose goes here too.
		shadowBus->vdp2Vram = bus.vdp2Vram;
		shadowBus->cram = bus.cram;
		shadowBus->vdp2Regs = bus.vdp2Regs;
		shadowBus->vdp1Regs = bus.vdp1Regs;
		shadowBus->vdp1Fb = bus.vdp1Fb;   // double-density interlace weaves the bank being drawn (#215)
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
		failure.clear();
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
			guard.unlock();
			std::string error;
			// A failure here is the core thread's to report: nothing may escape the thread.
			try
			{
				bool displayOff = false;
				if(composeOn(*shadowVdp2, *shadowVdp1, displayOff, error) && done) done(*shadowVdp2, number, displayOff);
			}
			catch(const std::exception& e) { error = e.what(); }
			guard.lock();
			if(!error.empty()) failure = error;
			busy = false;
			finished.notify_all();
		}
	}
}
}
