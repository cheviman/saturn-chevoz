/**
 *    Name:         random.cpp
 *    Description:  Frames made up from a seed, on the GPU's composer and on the processor's (#383): registers, tables,
 *                  VRAM, colour RAM and frame buffers at random within what draws something, with registers, VRAM and
 *                  colour RAM written during the display and the rotation tables read line by line. Every dot has to be
 *                  the same on every GPU, and every screen has to have been shown by some frame. With --control the
 *                  shaders given have a rule broken, and some frame has to differ.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#include "compare.h"

#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2_worker/vdp2_worker.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>

namespace
{
	using namespace saturn;

	// The registers named here are ST-058-R2's, by their offset
	constexpr uint32_t TVMD = 0x00, RAMCTL = 0x0E, CYCA0L = 0x10, CYCB0L = 0x18, CYCB1L = 0x1C, BGON = 0x20, CHCTLA = 0x28, CHCTLB = 0x2A, PLSZ = 0x3A, SCRCTL = 0x9A;
	constexpr uint32_t ZMXIN0 = 0x78, ZMXIN1 = 0x88, ZOOM_BYTES = 8, ZMCTL = 0x98, RPMD = 0xB0, KTCTL = 0xB4, RPTAU = 0xBC;
	constexpr uint32_t WPSX0 = 0xC0, WINDOW_BYTES = 0x10, PRISA = 0xF0, PRIR = 0xFC;
	constexpr uint32_t REGS_FIRST = 0x0E, REGS_END = 0x120;
	constexpr uint16_t TVMD_DISP = 0x8000;
	constexpr uint16_t BGON_RBG0 = 0x10, BGON_RBG1 = 0x20;
	constexpr uint16_t KTCTL_BOTH = 0x0101;       // RAKTE and RBKTE
	constexpr uint16_t CYCLES_NONE = 0xFFFF;
	constexpr uint16_t SCRCTL_VCSC = 0x0101;   // NBG1's and NBG0's vertical cell scroll
	constexpr uint32_t VRAM_BYTES = 0x80000, CRAM_BYTES = 0x1000;
	constexpr uint32_t ROTATION_TABLE = 0x7FE00;  // A's; B's is 80H further
	constexpr uint32_t ONE = 0x10000;             // the rotation table's 1.0
	constexpr int DEFAULT_FRAMES = 300;

	class Scene
	{
	public:
		SystemBus* bus = new SystemBus();   // as large as the console's memories: not on the stack
		Vdp2 vdp2{bus};
		Vdp1 vdp1{bus};
		~Scene() { delete bus; }

		explicit Scene(uint32_t seed) : random(seed)
		{
			fillMemory();
			fillRegisters();
			fillVdp1();
			display();
		}

	private:
		std::mt19937 random;

		uint32_t below(uint32_t n) { return static_cast<uint32_t>((static_cast<uint64_t>(random()) * n) >> 32); }
		bool one(uint32_t in) { return below(in) == 0; }
		uint16_t word() { return static_cast<uint16_t>(random()); }
		void reg(uint32_t at, uint16_t value)
		{
			bus->vdp2Regs[at] = static_cast<uint8_t>(value >> 8);
			bus->vdp2Regs[at + 1] = static_cast<uint8_t>(value);
		}
		uint16_t reg(uint32_t at) const { return static_cast<uint16_t>((bus->vdp2Regs[at] << 8) | bus->vdp2Regs[at + 1]); }
		void vramLong(uint32_t at, uint32_t value)
		{
			for(int k = 0; k < 4; k++) bus->vdp2Vram[at + static_cast<uint32_t>(k)] = static_cast<uint8_t>(value >> (24 - 8 * k));
		}

		void fillMemory()
		{
			// Blocks of all kinds: full of bits, with many clear dots, and empty
			for(uint32_t at = 0; at < VRAM_BYTES; at += 0x400)
			{
				const uint32_t kind = below(4);
				for(uint32_t k = 0; k < 0x400; k++)
				{
					uint8_t b = static_cast<uint8_t>(random());
					if(kind == 1) b &= static_cast<uint8_t>(random() & random());
					if(kind == 2 && !one(4)) b = 0;
					if(kind == 3) b &= 0x0F;
					bus->vdp2Vram[at + k] = b;
				}
			}
			for(uint32_t k = 0; k < CRAM_BYTES; k++) bus->cram[k] = static_cast<uint8_t>(random());
		}

		// A rotation of a picture's size, or whatever the bits give
		void rotationTable(uint32_t at)
		{
			if(one(3)) return;   // VRAM's own
			const auto about = [this](uint32_t value, uint32_t spread) { return (value + (below(2 * spread) - spread)) & 0xFFFFFFC0u; };
			const uint32_t table[] = {
				about(0, 64 * ONE), about(0, 64 * ONE), about(0, 16 * ONE), about(0, ONE / 4), about(ONE, ONE / 4),   // Xst Yst Zst, delta Xst and Yst
				about(ONE, ONE / 4), about(0, ONE / 4),                                                            // delta X and Y
				about(ONE, ONE / 2), about(0, ONE / 2), about(0, ONE / 2), about(0, ONE / 2), about(ONE, ONE / 2), about(0, ONE / 2),   // A to F
				(below(320) << 16) | below(224), below(64) << 16, (below(320) << 16) | below(224), below(64) << 16,              // P and C
				about(0, 128 * ONE), about(0, 128 * ONE), about(ONE, ONE / 2), about(ONE, ONE / 2),                                  // M, k
				below(0x400) << 16, about(0, 2 * ONE), about(0, ONE),                                                             // KAst, delta KAst and KAx
			};
			for(uint32_t k = 0; k < sizeof table / sizeof table[0]; k++) vramLong(at + k * 4, table[k]);
		}

		void fillRegisters()
		{
			for(uint32_t at = REGS_FIRST; at < REGS_END; at += 2) reg(at, word());
			// The size: HRESO, VRESO but its 11B, LSMD but its 01B
			static const uint16_t interlace[] = { 0, 0, 0, 0x80, 0xC0 };
			reg(TVMD, static_cast<uint16_t>((one(20) ? 0 : TVMD_DISP) | (one(2) ? 0x100 : 0) | interlace[below(5)] | (below(3) << 4) | (one(4) ? below(8) : below(4))));

			const bool rotation = one(2);
			// One pattern name and one character read a screen, which is what sixteen colours unreduced take, and the two
			// vertical cell scrolls' (ST-058-R2 pp.29-36). Each in a timing high resolution has too, T0 to T3
			uint16_t shown = static_cast<uint16_t>(1 + below(15));
			for(uint32_t at = CYCA0L; at < CYCA0L + 0x10; at += 2) reg(at, CYCLES_NONE);
			if(rotation)
			{
				// RAMCTL's 39H below leaves the rotation screens all but the last bank: high resolution has room for two
				const bool four = (reg(TVMD) & 2) != 0;
				reg(CYCB1L, four ? 0x0145 : 0x0123);
				reg(CYCB1L + 2, four ? CYCLES_NONE : 0x4567);
				if(!one(4)) reg(SCRCTL, static_cast<uint16_t>(reg(SCRCTL) & ~SCRCTL_VCSC));
			}
			else
			{
				reg(CYCA0L, 0x0123);
				reg(CYCB0L, 0x4567);
				reg(CYCB1L, 0xCDFF);
			}
			if(one(3))
			{
				// One screen with all the reads there are: every depth, cells or bitmap, zoom and vertical cell scroll
				const uint16_t n = static_cast<uint16_t>(below(2));
				const uint16_t all = static_cast<uint16_t>(0x4444 + 0x1111 * n);
				for(uint32_t at = CYCA0L; at < CYCA0L + 0x10; at += 2) reg(at, all);
				const uint16_t first = static_cast<uint16_t>((all & 0x0F0F) | (n << 12) | ((0xC + n) << 4));   // its names at T0, its cell scroll at T2
				reg(CYCA0L, first);
				shown = static_cast<uint16_t>(1 << n);
			}
			else
			{
				reg(CHCTLA, static_cast<uint16_t>(reg(CHCTLA) & 0x0303));   // sixteen colours, cells or bitmap
				reg(CHCTLB, static_cast<uint16_t>(reg(CHCTLB) & (rotation ? 0x7711 : 0x0011)));
				reg(ZMCTL, 0);
			}
			if(rotation)
			{
				const uint16_t which = static_cast<uint16_t>(below(3));
				shown = static_cast<uint16_t>((one(2) ? shown & 0xF : 0) | (which != 1 ? BGON_RBG0 : 0) | (which != 0 ? BGON_RBG1 | BGON_RBG0 : 0));
				reg(RAMCTL, static_cast<uint16_t>((reg(RAMCTL) & 0xB000) | 0x0300 | (one(2) ? 0x39 : below(0x100))));   // both VRAMs split, the banks' use
				if(one(3)) reg(KTCTL, static_cast<uint16_t>(reg(KTCTL) & ~KTCTL_BOTH));
				reg(RPMD, static_cast<uint16_t>(below(4)));
				reg(RPTAU, static_cast<uint16_t>(ROTATION_TABLE >> 17));
				reg(RPTAU + 2, static_cast<uint16_t>(ROTATION_TABLE >> 1));
				rotationTable(ROTATION_TABLE);
				rotationTable(ROTATION_TABLE + 0x80);
			}
			else reg(RAMCTL, static_cast<uint16_t>(reg(RAMCTL) & 0xB300));
			// The transparent codes off in few frames, or one screen hides the rest
			reg(BGON, static_cast<uint16_t>(shown | (one(4) ? word() & 0x1F00 : 0)));
			reg(PLSZ, one(2) ? static_cast<uint16_t>(reg(PLSZ) & 0xFFF0) : reg(PLSZ));

			// Zooms near 1, as a screen that isn't reduced takes no more reads
			for(uint32_t at : { ZMXIN0, ZMXIN1 })
				for(uint32_t k = 0; k < ZOOM_BYTES; k += 4)
				{
					const bool whole = one(2);
					reg(at + k, whole ? 1 : 0);
					reg(at + k + 2, whole ? 0 : static_cast<uint16_t>(word() & 0xFF00));
				}
			// The windows' corners in the picture, but in some frames
			if(!one(5))
				for(uint32_t at = WPSX0; at < WPSX0 + WINDOW_BYTES; at += 8)
				{
					const uint32_t x = below(500), y = below(180);
					reg(at, static_cast<uint16_t>(x));
					reg(at + 2, static_cast<uint16_t>(y));
					reg(at + 4, static_cast<uint16_t>(x + below(300)));
					reg(at + 6, static_cast<uint16_t>(y + below(200)));
				}
			// Priority numbers: few at 0, so that most screens show
			for(uint32_t at = PRISA; at <= PRIR; at += 2) if(!one(4)) reg(at, static_cast<uint16_t>(reg(at) | 0x0101));
		}

		void fillVdp1()
		{
			bus->vdp1Regs[1] = static_cast<uint8_t>(one(3) ? below(4) : 0);   // TVMR's TVM: 8 bits a dot, the rotation's shape
			vdp1._fbcrDisplay = vdp1._fbcrSwitch = static_cast<uint16_t>(below(4) << 2);   // DIL and DIE
			std::vector<uint8_t>* const banks[] = { &vdp1._fbDisplay, &bus->vdp1Fb };
			for(std::vector<uint8_t>* bank : banks)
				for(size_t at = 0; at < bank->size(); at += 0x80)
				{
					const bool clear = one(2);
					for(size_t k = 0; k < 0x80; k++) (*bank)[at + k] = clear ? 0 : static_cast<uint8_t>(random());
				}
		}

		// The display's lines: what a program changes on its way down, and what each line read of the rotation tables
		void display()
		{
			const int lines = 256;
			const uint32_t changes = one(2) ? 0 : 1 + below(6);
			const bool latches = one(2);
			std::vector<int> at;
			for(uint32_t k = 0; k < changes; k++) at.push_back(1 + static_cast<int>(below(223)));
			std::sort(at.begin(), at.end());
			size_t next = 0;
			for(int line = 0; line < lines; line++)
			{
				for(; next < at.size() && at[next] == line; next++)
				{
					if(one(2)) for(uint32_t k = below(8); k > 0; k--) change(static_cast<uint32_t>(0x70 + 2 * below((0x120 - 0x70) / 2)));
					if(one(2)) for(uint32_t k = 1 + below(200); k > 0; k--) write(2 * below(VRAM_BYTES / 2), line);
					if(one(2)) for(uint32_t k = 1 + below(30); k > 0; k--) write(SystemBus::BEAM_CRAM | (2 * below(CRAM_BYTES / 2)), line);
					if(one(2)) write(ROTATION_TABLE + 2 * below(48), line);
				}
				vdp2.latchRegisterLine(line);
				if(latches) vdp2.latchRotationLine(line);
			}
		}
		// Scrolls, zooms, tables' addresses, windows, priorities, ratios and offsets; not where the rotation tables are
		void change(uint32_t at)
		{
			if(at >= ZMXIN0 && at < ZMXIN0 + ZOOM_BYTES) return;
			if(at >= ZMXIN1 && at < ZMXIN1 + ZOOM_BYTES) return;
			if(at == ZMCTL || at == RPTAU || at == RPTAU + 2) return;
			reg(at, word());
		}
		void write(uint32_t at, int line)
		{
			SystemBus::BeamWrite w;
			w.at = at;
			w.value = word();
			w.line = static_cast<uint16_t>(line);
			bus->beamSwap(w);   // the memory takes the new word and the entry keeps the old one
			bus->beamLog.push_back(w);
		}
	};
}

int main(int argc, char** argv)
{
	int frames = DEFAULT_FRAMES, first = 1;
	bool control = false;
	for(int k = 1; k < argc; k++)
	{
		if(!std::strcmp(argv[k], "--control")) control = true;
		else if(!std::strcmp(argv[k], "--first") && k + 1 < argc) first = std::atoi(argv[++k]);
		else frames = std::atoi(argv[k]);
	}
	std::vector<std::unique_ptr<gpu_test::Gpu>> gpus = gpu_test::openGpus();
	if(gpus.empty()) return gpu_test::EXIT_NO_GPU;

	size_t compared = 0, differ = 0, refused = 0;
	std::map<std::string, size_t> reasons, screens;
	for(int seed = first; seed < first + frames; seed++)
	{
		const std::unique_ptr<Scene> scene = std::make_unique<Scene>(static_cast<uint32_t>(seed));
		{
			const std::unique_ptr<Vdp2::Vdp2Config> cfg(scene->vdp2.configFromRegisters());
			for(const Vdp2::LayerConfig& layer : scene->vdp2._shownLayers(*cfg)) screens[layer.name]++;
		}
		bool displayOff = false, same = true;
		std::string error;
		if(!vdp2_worker::composeOn(scene->vdp2, scene->vdp1, displayOff, error))
		{
			std::printf("seed %d: the processor: %s\n", seed, error.c_str());
			return gpu_test::EXIT_DIFFERS;
		}
		for(const std::unique_ptr<gpu_test::Gpu>& gpu : gpus)
		{
			std::string why;
			std::vector<uint8_t> rgba;
			const std::shared_ptr<vdp2_gpu::Picture> picture = gpu->composer.draw(scene->vdp2, scene->vdp1, displayOff, why);
			if(!picture || !gpu->composer.read(*picture, rgba, why)) { refused++; reasons[why]++; continue; }
			compared++;
			same = !gpu_test::differences(scene->vdp2, rgba, 0, scene->vdp2.height, 1, "seed " + std::to_string(seed) + ", " + gpu->name) && same;
		}
		if(!same) differ++;
		if(control && differ) break;
	}

	std::printf("made-up frames: %zu pictures compared, %zu frames differ, %zu left to the processor\n", compared, differ, refused);
	for(const auto& reason : reasons) std::printf("  %zu: %s\n", reason.second, reason.first.c_str());
	std::printf("screens shown:");
	for(const auto& screen : screens) std::printf(" %s %zu", screen.first.c_str(), screen.second);
	std::printf("\n");
	if(control)
	{
		std::printf("control: a broken rule %s\n", differ ? "is seen" : "is NOT seen");
		return differ ? 0 : gpu_test::EXIT_DIFFERS;
	}
	// A test that shows no frame of a screen, or leaves many to the processor, proves less than it says
	bool good = !differ && compared > 0 && refused * 10 <= compared;
	for(const char* screen : { "nbg0", "nbg1", "nbg2", "nbg3", "rbg0", "rbg1" })
		if(!screens[screen]) { std::printf("FAIL: no frame shows %s\n", screen); good = false; }
	return good ? 0 : gpu_test::EXIT_DIFFERS;
}
