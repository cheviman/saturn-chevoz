/**
 *    Name:         vdp2_worker.h
 *    Description:  VDP2 worker thread logic for rasterizing bands of lines; a line-for-line port of htmlsaturn's vdp2-worker.js.
 *    Version:      0.1.0
 *    Created:      16-11-2026
 *    Modified:     16-11-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>

namespace saturn
{
	class Vdp2;
	class SystemBus;
	class Scheduler;
	class Sh2;
	class ScuDspEngine;
	class Vdp1;
	class ScspEngine;
	class CdReader;
	class Cartridge;
	class M68k;
	class M68kCore;

	namespace vdp2_worker
	{
		// Bus mock: only what the VDP2 touches.
		struct BusMock
		{
			std::vector<uint8_t> vdp2Vram; // 0x80000 bytes
			std::vector<uint8_t> cram;     // 0x1000 bytes
			std::vector<uint8_t> vdp2Regs; // 0x200 bytes
			// The VDP2 does not use them, but the constructor shares code with the VDP1 path.
			std::vector<uint8_t> vdp1Vram; // 0x80000 bytes
			std::vector<uint8_t> vdp1Regs; // 0x20 bytes
			// Pointer to current geometry configuration
			void* _geo; 

			// Returns the current geometry object stored in _geo
			void* tvGeometry() const { return _geo; }
		};

		// INPUT slot structure (snapshot)
		struct InputSnapshot
		{
			const uint8_t* vdp2Vram;
			const uint8_t* cram;
			const uint8_t* vdp2Regs;
		};

		// OUTPUT slot structure
		struct OutputSlot
		{
			uint8_t* fb;
			uint8_t* priorities;
			uint8_t* shadowOk;
		};

		// Message structure for communication
		struct WorkerMessage
		{
			uint32_t id;
			int slot;
			int output;
			void* geo;
			int field;
			// ... other fields as needed
		};

		// Global state variables (file-level in JS)
		extern BusMock bus;
		extern Vdp2* vdp2;
		extern std::vector<InputSnapshot> input;
		extern std::vector<OutputSlot> output;
		extern int myBand;
		extern int countThreads;
		extern bool parentPortExists; // Mock for parentPort existence

		// Function to send message to main thread
		void postToMain(const WorkerMessage& m);

		// Rasterize function
		void rasterize(const WorkerMessage& msg);

		// Receive function
		void receive(const WorkerMessage& msg);
	}
}