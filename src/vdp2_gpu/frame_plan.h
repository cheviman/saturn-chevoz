/**
 *    Name:         frame_plan.h
 *    Description:  A frame written down for the GPU's composer (#383): what each run of lines has of the registers and
 *                  each line of the tables, as compose_layout.h lays it out, decoded by the Vdp2's own functions. No GPU
 *                  here: gpu_composer.cpp sends it.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace saturn
{
namespace vdp2_gpu
{
	class FramePlan : public vdp2_worker::LineRuns
	{
	public:
		// VRAM changed during the display goes up by blocks of this many bytes
		static constexpr size_t BLOCK_BYTES = 0x1000;
		// Lines drawn by one dispatch, once the first `blocksEnd` of `blocks` are in the GPU's VRAM.
		struct Draw
		{
			int firstRow = 0, endRow = 0;
			size_t blocksEnd = 0;
			uint32_t linesAt = 0;   // the word line 0 would start at (it wraps where the table starts further down)
		};

		// Writes the whole frame down. False with the reason when the shader can't draw it as the processor does; the
		// machine is left as vdp2_worker::composeOn leaves it but for the VDPs' output buffers.
		bool plan(Vdp2& vdp2, Vdp1& vdp1, bool& displayOff, std::string& why);
		// The lines one Vdp2::render() call has just drawn (the tests'); without `vdp1` there is no sprite layer.
		bool planRender(Vdp2& vdp2, Vdp1* vdp1, const Vdp2::Vdp2Config& cfg, std::string& why);

		int width = 0, height = 0;
		bool bothBanks = false;              // some line takes the bank being drawn too (double density)
		std::vector<uint32_t> params;        // compose_layout.h's records
		std::vector<Draw> draws;             // in order
		std::vector<uint32_t> blocks;        // where in VRAM each block goes, in the order the draws need them
		std::vector<uint8_t> blockBytes;     // BLOCK_BYTES of each

		// vdp2_worker's walk
		void begin(Vdp2& vdp2, Vdp1& vdp1) override;
		bool run(Vdp2& vdp2, Vdp1& vdp1, bool doubleDensity, int field, bool& displayOff, std::string& error) override;

	private:
		struct Screen
		{
			Vdp2::LayerConfig layer;
			Vdp2::LineScrollTables tables;
			uint32_t at = 0;
		};
		struct Line { size_t draw; int row; size_t words; };

		void start(Vdp2& vdp2);
		void finish();
		bool openRun(Vdp2& vdp2, Vdp1* vdp1, const Vdp2::Vdp2Config& cfg);
		bool openScreen(Vdp2& vdp2, const Vdp2::LayerConfig& layer);
		bool addLines(Vdp2& vdp2, const Vdp2::Vdp2Config& cfg);
		uint32_t addRotation(Vdp2& vdp2, Vdp2::LayerConfig::RotationParams p, int vcnt);
		void nextDraw(const std::vector<uint8_t>& vram);
		uint32_t take(size_t words);
		void putOffset(uint32_t at, const std::array<int, 3>& offset);
		bool refuse(const char* reason);

		std::string reason;
		size_t logTaken = 0;                 // the beam log's entries from here on are out of VRAM now
		std::array<bool, 0x80000 / BLOCK_BYTES> dirty{};
		uint32_t cramAt = 0;                 // the last colour RAM written down
		uint32_t runAt = 0;
		std::vector<Screen> screens;         // the run's
		std::vector<Line> lines;
		std::vector<uint32_t> lineWords;     // LINE_WORDS of each of `lines`
	};
}
}
