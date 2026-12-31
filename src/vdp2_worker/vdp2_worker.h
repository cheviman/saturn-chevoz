/**
 *    Name:         vdp2_worker.h
 *    Description:  The frame's composition (the VDP1's display bank read as the sprite's dots, #117, then the VDP2's frame)
 *                  on a thread apart from the core (#162): the state the core leaves at the frame's end is copied into a bus, a VDP2 and
 *                  a VDP1 of the thread's own, and composed there while the core runs the next frame.
 *    Version:      0.3.0
 *    Created:      16-11-2026
 *    Modified:     31-12-2026 (0.3.0: #383, the walk over the lines for another composer, and a frame drawn by one)
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace saturn
{
	class SystemBus;
	class Vdp1;
	class Vdp2;

	namespace vdp2_worker
	{
		// The one composition of a frame, on whatever thread owns `vdp2` and `vdp1`: the frame is left in vdp2.fb
		// (RGBA, vdp2.width x vdp2.height). False with the reason when reading the sprite's dots throws; displayOff says
		// whether TVMD's DISP was 0.
		bool composeOn(Vdp2& vdp2, Vdp1& vdp1, bool& displayOff, std::string& error);

		// The walk composeOn() makes over a frame's lines (#339, #359, #360), for whoever draws them: the registers and
		// the memory each run of lines had are in the machine when run() is called.
		class LineRuns
		{
		public:
			virtual ~LineRuns() = default;
			// A walk begins, from the last lines up: once a frame, or once a field where double density's have their own
			// registers.
			virtual void begin(Vdp2& vdp2, Vdp1& vdp1) = 0;
			// The lines [vdp2.lineFirst, vdp2.lineEnd); in double density those of one field (y & 1), or of both at -1.
			virtual bool run(Vdp2& vdp2, Vdp1& vdp1, bool doubleDensity, int field, bool& displayOff, std::string& error) = 0;
		};
		bool walkFrame(Vdp2& vdp2, Vdp1& vdp1, LineRuns& lines, bool& displayOff, std::string& error);

		// Something else that can draw a frame (#383: the GPU). On the composing thread, with the frame's own copy of the
		// machine, which it leaves as it found it.
		class FrameDrawer
		{
		public:
			virtual ~FrameDrawer() = default;
			// True once the frame is drawn and handed over by the drawer itself: its FrameDone isn't called. False, the
			// processor composes it as with no drawer.
			virtual bool draw(Vdp2& vdp2, Vdp1& vdp1, int64_t number) = 0;
		};

		// A composed frame, handed over on the composing thread: the frame in frame.fb, the number submit() was given.
		// Frames arrive in the order they were submitted, one at a time.
		using FrameDone = std::function<void(const Vdp2& frame, int64_t number, bool displayOff)>;

		// The composing thread. Every call is the core thread's (or whichever thread owns the machine at that moment);
		// the thread starts at the first submit() and ends in stop().
		//
		// While it has a frame it composes from its own copy, so the core's writes after submit() never reach the
		// picture, and a run is as deterministic as with the composition in line. What the composition leaves behind
		// (the VDPs' output buffers, which the save state holds) stays here until sync() gives it back to the machine.
		class FrameComposer
		{
		public:
			FrameComposer();
			~FrameComposer();
			FrameComposer(const FrameComposer&) = delete;
			FrameComposer& operator=(const FrameComposer&) = delete;

			// Waits for the frame before, copies what the composition reads of `bus`, `vdp2` and `vdp1` as they are now,
			// and returns while the thread composes it. False with the reason when an earlier frame's composition failed.
			bool submit(SystemBus& bus, Vdp2& vdp2, Vdp1& vdp1, int64_t number, FrameDone done, std::string& error);
			// Waits for the frame in hand and leaves the machine's VDPs (and bus.vdp2SpriteWin) as composing every
			// submitted frame in line would have left them. False with the reason when a composition failed.
			bool sync(SystemBus& bus, Vdp2& vdp2, Vdp1& vdp1, std::string& error);
			// The machine's VDPs were replaced or loaded: waits, drops what was to be given back, and takes the
			// machine's output buffers again at the next submit().
			void invalidate();
			// Who is asked first to draw each frame from the next one on; null, nobody. From any thread: it waits for the
			// frame in hand, so the drawer before isn't in use when it returns. What the machine is given back at sync()
			// is the processor's composition all the same: a last frame the drawer drew is composed there.
			void setDrawer(FrameDrawer* next);
			// Ends the thread, after the frame in hand. A later submit() starts it again.
			void stop();

		private:
			void run();
			void waitIdle(std::unique_lock<std::mutex>& guard);

			// The thread's own machine: only the members the composition reads and writes are ever filled.
			std::unique_ptr<SystemBus> shadowBus;
			std::unique_ptr<Vdp2> shadowVdp2;
			std::unique_ptr<Vdp1> shadowVdp1;
			bool seeded = false;       // the shadow VDPs hold the machine's output buffers, or newer ones
			bool owed = false;         // they are newer: sync() gives them back

			std::thread thread;
			std::mutex lock;           // guards busy, quit, failure, drawer and undrawn; the shadow is the thread's while busy
			std::condition_variable posted, finished;
			bool busy = false;
			bool quit = false;
			std::string failure;
			FrameDrawer* drawer = nullptr;
			bool undrawn = false;      // the drawer drew the last frame: the shadow's output buffers are an older one's
			int64_t jobNumber = 0;
			FrameDone jobDone;
		};
	}
}
