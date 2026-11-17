/**
 *    Name:         vdp1_worker.h
 *    Description:  Worker that rasterizes the VDP1 command list in parallel with the CPU thread; a line-for-line port of htmlsaturn's vdp1-worker.js.
 *    Version:      0.1.0
 *    Created:      16-11-2026
 *    Modified:     16-11-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <cstddef>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>

namespace saturn
{
	// Forward declarations
	class SystemBus;
	class Vdp1;
	class Vdp2;

	namespace vdp1_worker
	{
		// Mock bus structure replicating the JS object
		struct Bus
		{
			// 512 KB buffer for VDP1 Video RAM
			std::vector<uint8_t> vdp1Vram;
			// 256 KB buffer for VDP1 Framebuffer banks
			std::vector<uint8_t> vdp1Fb;
			// 4 KB buffer for Color RAM
			std::vector<uint8_t> cram;
			// 512 bytes for VDP2 registers
			std::vector<uint8_t> vdp2Regs;
			// 32 bytes for VDP1 registers
			std::vector<uint8_t> vdp1Regs;
			// 512 KB buffer for VDP2 Video RAM
			std::vector<uint8_t> vdp2Vram;

			bool vdp1PlotRequest;
			bool vdp1EraseManual;
			bool vdp1ChangeManual;

			// No-op stub for the VDP1 Draw End interrupt
			void vdp1EndDraw() {}

			// Pre-computed geometry pointer
			void* _geo;

			// Returns the pre-computed VDP2 geometry object
			void* tvGeometry() { return _geo; }
		};

		// Global bus instance
		extern Bus bus;

		// VDP1 instance
		extern Vdp1* vdp1;

		// VDP2 instance
		extern Vdp2* vdp2;

		// Resolution of the last composed frame
		extern uint32_t imgWidth;
		extern uint32_t imgHeight;

		// Views over the SharedArrayBuffer slots
		//? In JS this is a complex structure of views. In C++ we might use pointers or a specific SAB wrapper.
		// For now, declaring as void* or a specific struct depending on implementation.
		// The JS code uses `slots` to access input state.
		extern void* slots; //? Likely an array of views/pointers to SAB segments

		// Output slots for the composed image
		extern void* imgSlots; //? Likely an array of views/pointers to SAB segments
		extern uint32_t imgSlot;

		// Shared counter of finished frames
		extern uint32_t* endCount; //? Pointer to shared atomic counter

		// Byte order constant
		extern const bool IS_LITTLE_ENDIAN;

		// Functions

		// Renders the VDP2 background and composites VDP1 sprites on top
		// Returns nullptr if VDP2 config is invalid
		std::vector<uint8_t>* composeFrame();

		// Wrapper for postMessage
		// In JS: parentPort ? (m, t) => parentPort.postMessage(m, t) : (m, t) => self.postMessage(m, t)
		// In C++: We need a way to send messages to the main thread.
		// Assuming a callback or a global function pointer for the transport layer.
		extern std::function<void(const std::string& message, void* transferList)> postToMain;

		// Entry point for frame processing
		void processFrame(const std::string& msg); //? msg is likely a JSON string or a structured buffer in C++

		// Executes the VDP1 plot cycles
		void processPlot(const std::string& msg, bool composes); //? msg is likely a JSON string or structured buffer

		// Message handler
		void receive(const std::string& msg); //? msg is likely a JSON string or structured buffer

		// Internal timestamp for measuring processing time
		//? In JS: let _t0Inside = 0;
		extern double _t0Inside;
	}
}