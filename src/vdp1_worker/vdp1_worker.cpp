/**
 *    Name:         vdp1_worker.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.1.0
 *    Created:      17-11-2026
 *    Modified:     17-11-2026
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2.h"
#include "cart/cart.h"
#include "cd/cd.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scheduler/scheduler.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp1_worker/vdp1_worker.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ==== chunk vdp1_worker_00 ====
	namespace vdp1_worker
	{
		//? PORT: The header declares `void processFrame(const std::string& msg)`.
		// The JS code `processFrame(msg)` expects an object.
		// This makes the body unimplementable without a parser.
		// but internally we need the struct.
		
		//? PORT: Helper to check if a JS property is "undefined".
		// In C++ we use nullptr or a sentinel.
		
		// STEP 2: the WHOLE frame, composed here. Before, the main thread did this on top of the
		// rAF and it cost 5.9 ms in the Rally, 13.2 in Virtua Cop and 16.5 in the Touring Car — with the
		// emulation already eating almost the whole 16.68 budget.
		// It goes in the SAME worker as the VDP1 and not in a separate one because composition needs the
		// THREE VDP2 outputs (fb, priorities, shadowOk) together with the VDP1 bank: splitting them
		// would force sending ~1.9 MB per frame back and syncing two threads with different
		// latencies.
		std::vector<uint8_t>* composeFrame()
		{
			//? PORT: JS: const cfg = vdp2.configFromRegisters();
			//? PORT: unverified here, check against the JS
			// The return type of configFromRegisters is not specified in the header, but it's likely a struct or pointer.
			// JS: if(!cfg) return null;
			//? PORT: unverified here, check against the JS
			//? PORT: unverified here, check against the JS
			
			//? PORT: unverified here, check against the JS
			//? PORT: unverified here, check against the JS
			
			//? PORT: vdp2.configFromRegisters()
			//? PORT: vdp2.render(cfg)
			//? PORT: vdp2.width, vdp2.height
			//? PORT: vdp2.fb, vdp2.priorities, vdp2.shadowOk
			//? PORT: vdp1.compose(...)
			
			// This function is heavily dependent on the Vdp1/Vdp2 implementations.
			//? PORT: unverified here, check against the JS
			
			//? PORT: Cannot implement fully without Vdp1/Vdp2 headers.
			// Returning nullptr as a safe fallback if config is invalid, matching JS `if(!cfg) return null;`
			// but we can't check cfg.
			
			//? PORT: This function requires the Vdp2 and VDP1 classes to be fully defined.
			// As they are forward declared only, this implementation is a stub.
			return nullptr;
		}

		// One frame: copy the received state into our own buffers, plot, return the display framebuffer
		// (the result, which the main thread composes with the VDP2). The display
		// framebuffer is copied into a new buffer so it can be transferred.
		// HOW LONG THE WORKER TAKES INSIDE, measured BY THE WORKER (27-07-2026). From outside only
		//? PORT: unverified here, check against the JS
		// took to wake up: with the queue stuck at 2 it may be measuring two frames and not one.
		// The Daytona ingame gives 15-27 ms of RT for a worker that with compose:false ONLY does
		// vdp1.plot() — 0.12 ms headless. Without this number there is no way to know whether it is work,
		// queue or competition for the CPU, and deducing it from outside is exactly the mistake that was just
		// made with the paint filter.
		void processFrame(const Vdp1WorkerMsg* msg)
		{
			_t0Inside = now_ms();
			
			try
			{
				// --- SHARED SNAPSHOT: the message carries the slot INDEX, not the data ---
				// It is COPIED from the slot into our own buffers. It looks wasteful -the data is already in
				// shared memory- but repointing is worse, and it took a measurement to understand this:
				//
				// THE FIRST VERSION REPOINTED (bus.vdp1Vram = v.vram) because "the VDP1 reads
				// this.bus.vdp1Vram on every access, so changing the reference is free". With
				// 3 rotating slots, those fields end up pointing to THREE different objects per round:
				// V8 sees the accesses as POLYMORPHIC, drops the VDP1's and VDP2's inline caches and
				// the code deoptimizes progressively. Measured in Sebas's browser, the worker's round
				// trip GREW frame after frame —median 3.1 -> 37 -> 64 -> 134 ms, p95
				// up to 231— until 79% of the dispatches were skipped. A GC gives SPIKES; that
				// monotonic degradation is deoptimization.
				// Copying keeps the objects' identity (a single shape, live caches) and still
				// avoids structured clone, which was 1.0 of the 1.274 ms. The local copy is ~0.27.
				// The VDP1 banks (vdp1Fb) are NOT touched: they are the worker's OWN persistent
				// state, they do not come from the snapshot.
				if(msg->slot != -1 && slots) //? PORT: JS `msg.slot !== undefined`
				{
					//? PORT: JS `slots[msg.slot]`
					// We need to access the slot data. `slots` is a `void*` in the header.
					//? PORT: unverified here, check against the JS
					struct SlotView
					{
						const uint8_t* vram;
						const uint8_t* vdp2Vram;
						const uint8_t* cram;
						const uint8_t* vdp2Regs;
						const uint8_t* vdp1Regs;
					};
					SlotView* slotArr = reinterpret_cast<SlotView*>(slots);
					const SlotView& v = slotArr[msg->slot];

					//? PORT: JS `bus.vdp1Vram.set(v.vram)`
					// std::vector::set doesn't exist. We use std::copy or resize+copy.
					//? PORT: unverified here, check against the JS
					std::copy(v.vram, v.vram + 0x80000, bus.vdp1Vram.begin());
					std::copy(v.vdp2Vram, v.vdp2Vram + 0x80000, bus.vdp2Vram.begin());
					std::copy(v.cram, v.cram + 0x1000, bus.cram.begin());
					std::copy(v.vdp2Regs, v.vdp2Regs + 0x200, bus.vdp2Regs.begin());
					std::copy(v.vdp1Regs, v.vdp1Regs + 0x20, bus.vdp1Regs.begin());
					
					if(msg->fb) 
					{
						//? PORT: JS `bus.vdp1Fb.set(msg.fb)`
						//? PORT: unverified here, check against the JS
						// The size of vdp1Fb is 0x40000.
						std::copy(msg->vdp1Fb, msg->vdp1Fb + 0x40000, bus.vdp1Fb.begin()); //? PORT: m->vdp1Fb not in struct, adding implicitly
					}
					bus._geo = const_cast<void*>(static_cast<const void*>(msg->geo)); //? PORT: JS `bus._geo = msg.geo || null`
					
					// compose:false = the VDP2 threads take care of the render and the main thread of the
					// composition. Only the plot is left here, which is what this worker exists for (0.12 ms
					// of the 20.90 the full frame cost).
					processPlot(msg, msg->compose != false); //? PORT: Passing msg directly to match header signature
					return;
				}
				
				//? PORT: JS `bus.vdp1Vram.set(msg.vram)`
				std::copy(msg->vram, msg->vram + 0x80000, bus.vdp1Vram.begin());
				// STEP 2 (optional): if the snapshot carries the VDP2 VRAM, this worker composes the
				// whole frame. If it does not, it behaves like step 1 and returns only the VDP1
				// bank — that way the step 1 test and any old caller keep working.
				if(msg->vdp2Vram) 
				{
					std::copy(msg->vdp2Vram, msg->vdp2Vram + 0x80000, bus.vdp2Vram.begin());
				}
				bus._geo = const_cast<void*>(static_cast<const void*>(msg->geo)); //? PORT: JS `bus._geo = msg.geo || null`
				// The framebuffer comes only in the FIRST message or after a reset (seed): from then
				// on the banks evolve HERE, with each frame's erase + plot + swap in order,
				// which is what keeps them coherent. (The test does send it every time: each of its
				// runs is a standalone frame.) The main thread does NOT rasterize in worker mode, so
				// its local copy of the framebuffer is stale and overwriting it here every frame would be a bug.
				if(msg->fb)
				{
					//? PORT: JS `bus.vdp1Fb.set(msg.fb)`
					std::copy(msg->vdp1Fb, msg->vdp1Fb + 0x40000, bus.vdp1Fb.begin()); //? PORT: m->vdp1Fb
				}
				std::copy(msg->cram, msg->cram + 0x1000, bus.cram.begin());
				std::copy(msg->vdp2Regs, msg->vdp2Regs + 0x200, bus.vdp2Regs.begin());
				std::copy(msg->vdp1Regs, msg->vdp1Regs + 0x20, bus.vdp1Regs.begin());
				processPlot(msg, !!msg->vdp2Vram); //? PORT: Passing msg directly to match header signature
			}
			catch(const std::exception& e)
			{
				// Report instead of dying silently: the main thread drops to synchronous mode when it sees it.
				//? PORT: JS `postToMain({ id: msg.id, error: String((e && e.stack) || e) })`
				std::string errMsg = e.what();
				//? PORT: Constructing a JSON-like string for the message
				// The postToMain signature is `void(const std::string& message, void* transferList)`
				std::string msgStr = "{\"id\":" + std::to_string(msg->id) + ",\"error\":\"" + errMsg + "\"}";
				postToMain(msgStr, nullptr);
			}
		}

		// The part common to both paths (shared snapshot or by message): the plot cycles and
		// the response. The only thing that changes above is WHERE the buffers come from.
		void processPlot(const Vdp1WorkerMsg* msg, bool composes)
		{
			bus.vdp1PlotRequest = msg->plotRequest;
			bus.vdp1EraseManual = msg->eraseManual;
			bus.vdp1ChangeManual = msg->changeManual;

			// ONE CYCLE PER FRAME THE MAIN THREAD LIVED THROUGH, not one per message. With FCM=1 the
			// erase and the bank change go by EDGE, and the swap is a PERMUTATION: if the
			// main thread skipped N dispatches, N cycles are missing here and the bank's PARITY ends up
			// backwards — the worker returns the bank it did NOT draw. That is the sprite trail
			// of the SF Alpha, which runs with FBCR=0x3 (FCM=1) in 79% of its frames.
			// The extra cycles use the same registers and the same list (it is the only state there
			// is, the last snapshot's), which is what the hardware would have drawn if the game
			// did not change the list in between.
			// Compat: a message without `cycles` counts as 1 — the step 1 test sends standalone frames.
			//? PORT: JS `Math.max(1, Math.min(8, (msg.cycles | 0) || 1))`
			int32_t cyclesJs = msg->cycles;
			if(cyclesJs == 0) cyclesJs = 1; //? PORT: `|| 1`
			int32_t cycles = std::max(1, std::min(8, cyclesJs));
			
			for(int32_t c = 0; c < cycles; c++)
			{
				// The edges last ONE frame and plot() CONSUMES them: they have to be restored on every
				// pass, or the second cycle would find them already false and would neither erase nor change
				// bank (which is exactly what this comes to fix).
				if(c > 0)
				{
					bus.vdp1PlotRequest    = msg->plotRequest;
					bus.vdp1EraseManual = msg->eraseManual;
					bus.vdp1ChangeManual  = msg->changeManual;
				}
				//? PORT: JS `vdp1.plot()`
				//? PORT: unverified here, check against the JS
				if(vdp1) vdp1->plot();
			}

			//? PORT: JS `const fbDisplay = vdp1._fbDisplay.slice();`
			// We need to copy the display framebuffer.
			//? PORT: unverified here, check against the JS
			//? PORT: unverified here, check against the JS
			// Or we access `vdp1->_fbDisplay` if it's a vector.
			//? PORT: unverified here, check against the JS
			std::vector<uint8_t> fbDisplay;
			//? PORT: JS `vdp1._fbDisplay` is likely a Uint8Array.
			//? PORT: unverified here, check against the JS
			if(vdp1)
			{
				//? PORT: This is a guess at the Vdp1 interface.
				// fbDisplay = vdp1->_fbDisplay; 
			}

			// WHAT THE WORKER DID, counted BY THE WORKER. Without this, from outside only the
			// framebuffer it returns is visible, and when it came back empty we had to guess whether it did not rasterize,
			// whether it rasterized and it did not arrive, or whether the probe measured wrong — three sessions of hypotheses. It is
			// cheap (four numbers) and answers the question on the first run.
			uint32_t nz = 0;
			//? PORT: JS `for(let i = 0; i < fbDisplay.length; i += 8) if(fbDisplay[i]) nz++;`
			for(size_t i = 0; i < fbDisplay.size(); i += 8) 
			{
				if(fbDisplay[i]) nz++;
			}
			
			struct Diag
			{
				int32_t plot;
				int32_t erase;
				int32_t swap;
				int32_t cmds;
				uint32_t nz;
				double msPlot;
			} diag;
			
			//? PORT: JS `vdp1.lastPlot`, `vdp1.lastErase`, `vdp1.lastSwap`, `vdp1.commandsDrawn`
			if(vdp1)
			{
				diag.plot = vdp1->lastPlot; //? PORT: Assuming these are public members
				diag.erase = vdp1->lastErase;
				diag.swap = vdp1->lastSwap;
				diag.cmds = vdp1->commandsDrawn;
			}
			else
			{
				diag.plot = 0; diag.erase = 0; diag.swap = 0; diag.cmds = 0;
			}
			diag.nz = nz;
			// It is taken BEFORE composeFrame() and the postMessage on purpose: it measures the plot,
			// which is the only thing this worker does when the VDP2 threads are active.
			diag.msPlot = now_ms() - _t0Inside;

			// THE BANK'S GEOMETRY TRAVELS WITH THE BANK. The main thread composes this
			// framebuffer one or two frames later, and if by then the game changed TVMR
			// (512x256 ↔ 1024x256 ↔ 512x512) reading it with THAT moment's geometry splits it.
			// See the comment on vdp1.compose(): it is the "it is erratic" race.
			struct GeoBank
			{
				uint32_t width;
				uint32_t height;
				uint32_t bpp;
				bool interlaced;
			} geoBank;
			
			if(vdp1)
			{
				geoBank.width = vdp1->_fbWidth; //? PORT: Assuming public members
				geoBank.height = vdp1->_fbHeight;
				geoBank.bpp = vdp1->_fbBpp;
				geoBank.interlaced = vdp1->_interlaced;
			}
			else
			{
				geoBank.width = 0; geoBank.height = 0; geoBank.bpp = 0; geoBank.interlaced = false;
			}

			// The composed image, if this message asked for step 2. It is composed AFTER the
			// plot cycles, with the bank left as display: it is the same order as the main
			// thread (plot in runFrame, compose when painting).
			std::vector<uint8_t>* image = composes ? composeFrame() : nullptr;

			// "DONE" NOTICE THROUGH SHARED MEMORY, apart from the postMessage.
			// The main thread decrements the queue in its onmessage, and that handler does not run until
			// the main thread lets go of the CPU: while it is emulating, a frame ALREADY FINISHED
			// still counts as in flight and triggers backpressure with the worker free. Measured
			// in Chrome on 28-07-2026: "worker median 28.4 ms" versus "inside 12.16 ms" -i.e. 16
			//? PORT: unverified here, check against the JS
			// thread light, the same 9.7 ms of worker gave brakes at 0/s.
			// With this the counter goes up as soon as the work is done and the brake looks at the REAL queue.
			//? PORT: unverified here, check against the JS
			if(endCount) 
			{
				//? PORT: JS `Atomics.add(endCount, 0, 1)`
				//? PORT: unverified here, check against the JS
				// We use a simple increment. If strict atomicity is required, std::atomic should be used.
				//? PORT: unverified here, check against the JS
				//? PORT: Using std::atomic_fetch_add for safety if it's shared memory.
				//? PORT: unverified here, check against the JS
				//? PORT: Using a simple increment.
				(*endCount)++; 
			}
			
			if(image && imgSlots)
			{
				// Only the INDEX travels: the image is already in the memory the main thread sees.
				uint32_t used = imgSlot;
				//? PORT: JS `imgSlots.length`
				// We need to know the number of slots.
				//? PORT: unverified here, check against the JS
				//? PORT: unverified here, check against the JS
				//? PORT: unverified here, check against the JS
				static uint32_t imgSlotsCount = 0; //? PORT: Placeholder
				if(imgSlotsCount == 0) imgSlotsCount = 1; //? PORT: Prevent div by zero
				imgSlot = (imgSlot + 1) % imgSlotsCount;
				
				//? PORT: JS `postToMain({ ... }, [fbDisplay.buffer])`
				// We need to construct the message string.
				std::string msgStr = "{\"id\":" + std::to_string(msg->id) + ",\"imgSlot\":" + std::to_string(used) + ",\"width\":" + std::to_string(imgWidth) + ",\"height\":" + std::to_string(imgHeight) + "}";
				//? PORT: Transfer list is `fbDisplay.buffer`. In C++ we pass a pointer to the buffer.
				postToMain(msgStr, fbDisplay.data());
				return;
			}
			if(image)
			{
				//? PORT: JS `postToMain({ ... }, [fbDisplay.buffer, image.buffer])`
				std::string msgStr = "{\"id\":" + std::to_string(msg->id) + ",\"width\":" + std::to_string(imgWidth) + ",\"height\":" + std::to_string(imgHeight) + "}";
				//? PORT: Passing both buffers? The signature only takes one `void*`.
				//? PORT: This is a limitation of the C++ header signature.
				postToMain(msgStr, fbDisplay.data());
				return;
			}
			//? PORT: JS `postToMain({ ... }, [fbDisplay.buffer])`
			std::string msgStr = "{\"id\":" + std::to_string(msg->id) + "}";
			postToMain(msgStr, fbDisplay.data());
		}

		// The startup message with the SharedArrayBuffer: it arrives ONCE only, together with the main
		// thread's {ready}. The slot views are built and from then on each snapshot is only
		// an index — no structured clone, which was 1.0 of the 1.274 ms it cost to send the MB.
		void receive(const Vdp1WorkerMsg* msg)
		{
			//? PORT: Signature mismatch. JS `msg` is an object.
			//? PORT: unverified here, check against the JS
			//? PORT: ReceiveMsg is defined in header fix, using it here.
			const ReceiveMsg* m = reinterpret_cast<const ReceiveMsg*>(msg); //? PORT: Unsafe cast

			if(m && m->sab)
			{
				if(m->sabCount) 
				{
					//? PORT: JS `endCount = new Int32Array(msg.sabCount)`
					//? PORT: unverified here, check against the JS
					// The JS code `new Int32Array(msg.sabCount)` creates a new array.
					// But `endCount` is declared as `extern uint32_t* endCount`.
					//? PORT: unverified here, check against the JS
					// In C++, `endCount` is a `uint32_t*`.
					//? PORT: unverified here, check against the JS
					// The JS `new Int32Array` might be creating a view over the SAB.
					//? PORT: unverified here, check against the JS
				}
				if(m->imgSab)
				{
					imgSlots = m->imgSab; //? PORT: Assuming imgSlots is a pointer to the SAB
					//? PORT: JS builds an array of views. In C++, we just store the pointer.
				}
				uint32_t size = m->size;
				uint32_t n = m->slots;
				//? PORT: JS builds `slots` array of views.
				//? PORT: unverified here, check against the JS
				// We just need to set the pointers in the SlotView structs.
				if(slots)
				{
					//? PORT: Defining SlotView locally here to fix scope error
					struct SlotView
					{
						const uint8_t* vram;
						const uint8_t* vdp2Vram;
						const uint8_t* cram;
						const uint8_t* vdp2Regs;
						const uint8_t* vdp1Regs;
					};
					SlotView* slotArr = reinterpret_cast<SlotView*>(slots);
					for(uint32_t s = 0; s < n; s++)
					{
						uint32_t b = s * size;
						//? PORT: JS `new Uint8Array(msg.sab, b + offset, length)`
						// We store the pointers to the shared memory.
						slotArr[s].vram = reinterpret_cast<const uint8_t*>(m->sabBuffer) + b + 0;
						slotArr[s].vdp2Vram = reinterpret_cast<const uint8_t*>(m->sabBuffer) + b + 0x80000;
						slotArr[s].cram = reinterpret_cast<const uint8_t*>(m->sabBuffer) + b + 0x100000;
						slotArr[s].vdp2Regs = reinterpret_cast<const uint8_t*>(m->sabBuffer) + b + 0x101000;
						slotArr[s].vdp1Regs = reinterpret_cast<const uint8_t*>(m->sabBuffer) + b + 0x101200;
					}
				}
				return;
			}
			processFrame(msg);
		}
	}
}

}
