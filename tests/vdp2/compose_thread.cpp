/**
 *    Name:         compose_thread.cpp
 *    Description:  The composition on its own thread (#162): the frame handed over is composeOn()'s of the state
 *                  submit() copied. A write the core makes after submit() never reaches it; the control, the same
 *                  write made before submit() (the thread handed a state one write apart), changes the hash. Frames
 *                  arrive in order, sync() gives the buffers back, and the thread starts again after stop(). A frame
 *                  a drawer keeps (#383) isn't handed over, and sync() gives the processor's all the same.
 *    Version:      0.2.0
 *    Created:      04-12-2026
 *    Modified:     31-12-2026 (0.2.0: #383, the drawer)
 *    Author:       Sebastian Toyos
 */

#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
	constexpr uint32_t VDP2_REG_BASE = 0x05F80000u;
	constexpr uint32_t TVMD = 0x00;      // TV screen mode, ST-058-R2 p.16
	constexpr uint32_t BKTAU = 0xAC;     // back screen table address, p.176
	constexpr uint32_t BKTAL = 0xAE;
	constexpr uint16_t TVMD_DISP = 0x8000;   // DISP, bit 15; the rest 0: 320x224, no interlace
	// One colour for the whole back screen (BKCLMD 0): its word at ((BKTAU & 3) << 16 | BKTAL) * 2, p.176
	constexpr uint16_t BKTAU_VALUE = 0x0003;
	constexpr uint32_t BACK_ADDR = 0x60000;
	constexpr uint16_t RED = 0x001F;     // RGB555: red in bits 4-0, green in 9-5
	constexpr uint16_t GREEN = 0x03E0;

	struct Machine
	{
		saturn::SystemBus* bus = new saturn::SystemBus();   // as large as the console's memories: not on the stack
		saturn::Vdp2 vdp2{bus};
		saturn::Vdp1 vdp1{bus};

		Machine()
		{
			bus->writeWord(VDP2_REG_BASE + TVMD, TVMD_DISP);
			bus->writeWord(VDP2_REG_BASE + BKTAU, BKTAU_VALUE);
			bus->writeWord(VDP2_REG_BASE + BKTAL, 0);
		}
		~Machine() { delete bus; }
		void back(uint16_t colour)
		{
			bus->vdp2Vram[BACK_ADDR] = static_cast<uint8_t>(colour >> 8);
			bus->vdp2Vram[BACK_ADDR + 1] = static_cast<uint8_t>(colour);
		}
	};

	uint32_t fnv1a(const std::vector<uint8_t>& data)
	{
		uint32_t h = 0x811C9DC5u;
		for(uint8_t b : data) { h ^= b; h *= 0x01000193u; }
		return h;
	}

	// The frame of a back screen of `colour`, composed on this thread.
	uint32_t inLine(uint16_t colour)
	{
		Machine m;
		m.back(colour);
		bool displayOff = false;
		std::string error;
		if(!saturn::vdp2_worker::composeOn(m.vdp2, m.vdp1, displayOff, error)) return 0;
		return fnv1a(m.vdp2.fb);
	}

	// A drawer that takes the frame (`takes`) or leaves it to the processor, and what it was asked.
	struct Drawer : saturn::vdp2_worker::FrameDrawer
	{
		bool takes = true;
		std::vector<int64_t> asked;
		bool draw(saturn::Vdp2&, saturn::Vdp1&, int64_t number) override
		{
			asked.push_back(number);
			return takes;
		}
	};

	int failed = 0;

	void check(const char* name, bool ok)
	{
		std::printf("%s: %s\n", name, ok ? "ok" : "FAIL");
		if(!ok) failed++;
	}
}

int main()
{
	const uint32_t red = inLine(RED), green = inLine(GREEN);
	check("the two colours give two frames", red != 0 && green != 0 && red != green);

	Machine m;
	saturn::vdp2_worker::FrameComposer composer;
	std::vector<uint32_t> hashes;
	std::vector<int64_t> numbers;
	const saturn::vdp2_worker::FrameDone done = [&](const saturn::Vdp2& frame, int64_t number, bool)
	{
		hashes.push_back(fnv1a(frame.fb));
		numbers.push_back(number);
	};
	std::string error;

	// The core writes right after submit(), over and over: the frame is the state's at submit().
	const int ROUNDS = 200;
	bool all = true;
	for(int i = 0; i < ROUNDS; i++)
	{
		m.back(RED);
		all = composer.submit(*m.bus, m.vdp2, m.vdp1, i, done, error) && all;
		m.back(GREEN);
	}
	all = composer.sync(*m.bus, m.vdp2, m.vdp1, error) && all;
	check("every submit and sync", all);
	bool unmoved = hashes.size() == ROUNDS;
	for(size_t i = 0; unmoved && i < hashes.size(); i++) unmoved = hashes[i] == red && numbers[i] == static_cast<int64_t>(i);
	check("writes after submit() don't reach the frame, and frames arrive in order", unmoved);
	check("sync() leaves the frame in the machine's VDP2", fnv1a(m.vdp2.fb) == red);

	// Control: the write one step earlier, before submit(), is in the frame.
	hashes.clear();
	m.back(RED);
	m.back(GREEN);
	composer.submit(*m.bus, m.vdp2, m.vdp1, 0, done, error);
	composer.sync(*m.bus, m.vdp2, m.vdp1, error);
	check("control: a state one write apart changes the hash", hashes.size() == 1 && hashes[0] != red && hashes[0] == green);

	composer.stop();
	hashes.clear();
	m.back(RED);
	const bool again = composer.submit(*m.bus, m.vdp2, m.vdp1, 0, done, error) && composer.sync(*m.bus, m.vdp2, m.vdp1, error);
	check("after stop(), submit() starts the thread again", again && hashes.size() == 1 && hashes[0] == red);

	// #383: a frame the drawer takes: nobody else gets it, and the machine's VDP2 gets the processor's at sync()
	Drawer drawer;
	composer.setDrawer(&drawer);
	hashes.clear();
	m.back(GREEN);
	const bool drawn = composer.submit(*m.bus, m.vdp2, m.vdp1, 7, done, error) && composer.sync(*m.bus, m.vdp2, m.vdp1, error);
	check("a frame the drawer takes isn't handed over", drawn && hashes.empty() && drawer.asked == std::vector<int64_t>{7});
	check("and sync() gives the processor's", fnv1a(m.vdp2.fb) == green);
	drawer.takes = false;
	m.back(RED);
	const bool left = composer.submit(*m.bus, m.vdp2, m.vdp1, 8, done, error) && composer.sync(*m.bus, m.vdp2, m.vdp1, error);
	check("a frame the drawer leaves is the processor's", left && drawer.asked.size() == 2 && hashes.size() == 1 && hashes[0] == red);
	composer.setDrawer(nullptr);
	m.back(GREEN);
	const bool without = composer.submit(*m.bus, m.vdp2, m.vdp1, 9, done, error) && composer.sync(*m.bus, m.vdp2, m.vdp1, error);
	check("without it nobody is asked", without && drawer.asked.size() == 2 && hashes.size() == 2 && hashes[1] == green);

	return failed ? 1 : 0;
}
