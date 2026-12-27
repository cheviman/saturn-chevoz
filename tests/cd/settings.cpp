/**
 *    Name:         settings.cpp
 *    Description:  The CD block's settings sent one right after another, with no wait for ESEL (#365): Reset Selector with
 *                  FCH, Set Sector Length, Reset Selector with 0, Set CD Device Connection and Play, the order a library
 *                  sends that takes WAIT for an error. A US Model 2's own drive read its files with it (CD-R,
 *                  cheviman/saturn-fullset#821 and #997), so none is refused, each is carried out, and the sectors come.
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"
#include "cd/cd.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace
{
	constexpr uint32_t CD_CR1_AT = 0x25890018;       // CR1-CR4, four bytes apart
	constexpr uint32_t CD_CR_STEP = 4;
	constexpr uint32_t CD_HIRQ_AT = 0x25890008;      // HIRQ: a 0 written clears a bit
	constexpr uint16_t HIRQ_ESEL = 0x0040;
	constexpr uint16_t ST_WAIT = 0x8000;             // CR1's bit of an answer that refused the command
	constexpr double SECTORS_PER_MS = 0.15;          // cdTick's unit is a sector at 2x, 1/150 s
	constexpr double TICK_MS = 0.005;                // 100 of the block's cycles: under any setting's time

	constexpr size_t DISC_SECTORS = 600;
	constexpr size_t SECTOR_BYTES = 2048;
	constexpr char DISC_SIGNATURE[] = "SEGA SEGASATURN ";
	constexpr uint32_t PLAY_FAD = 300;
	constexpr size_t PLAY_SECTORS = 4;
	constexpr double PLAY_LIMIT_MS = 1000;
	constexpr double ESEL_LIMIT_MS = 5;              // far past every setting's work together
	constexpr int32_t AUTH_SATURN = 4;

	int failures = 0;

	void check(bool ok, const char* what)
	{
		if(!ok) failures++;
		std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	}
}

int main()
{
	std::vector<uint8_t> image(DISC_SECTORS * SECTOR_BYTES);
	std::copy(DISC_SIGNATURE, DISC_SIGNATURE + sizeof(DISC_SIGNATURE) - 1, image.begin());
	saturn::CdReader reader;
	if(!reader.loadImage(image.data(), image.size(), "settings.iso")) { std::printf("settings: the disc would not load\n"); return 1; }

	auto bus = std::make_unique<saturn::SystemBus>();
	saturn::Sh2 master{*bus, "master"};
	bus->cpuMaster = &master;
	bus->mountDisc(&reader);
	auto& cd = *bus->cd;
	cd.phase = "paused";
	cd.playLockPending = false;
	cd.authType = AUTH_SATURN;

	const auto tick = [&] { bus->cdTick(TICK_MS * SECTORS_PER_MS); };
	const auto send = [&](uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4)
	{
		const uint16_t cr[] = { cr1, cr2, cr3, cr4 };
		for(uint32_t i = 0; i < 4; i++) bus->writeWord(CD_CR1_AT + CD_CR_STEP * i, cr[i]);
		while(bus->cdCmdPending >= 0) tick();
		return bus->readWord(CD_CR1_AT);
	};

	const uint16_t all = send(0x48FC, 0, 0, 0);
	bus->writeWord(CD_HIRQ_AT, static_cast<uint16_t>(~HIRQ_ESEL));
	check(!(all & ST_WAIT), "48 with FCH is taken");
	check(cd.settingRest > 0, "the control: its work is still under way when the next one comes");
	check(!(send(0x6000, 0, 0, 0) & ST_WAIT), "60 behind it is taken");
	check(!(send(0x4800, 0, 0, 0) & ST_WAIT), "48 with 0 behind them is taken");
	check(!(send(0x3000, 0, 0, 0) & ST_WAIT), "30 behind them is taken");
	check(cd.driveConn == 0, "30 was carried out: the drive is connected to filter 0");
	check(!(send(0x1080, PLAY_FAD, 0x0080, PLAY_SECTORS) & ST_WAIT), "the Play is taken");

	double ms = 0;
	while(!(bus->readWord(CD_HIRQ_AT) & HIRQ_ESEL) && ms < ESEL_LIMIT_MS) { tick(); ms += TICK_MS; }
	check(ms < ESEL_LIMIT_MS, "ESEL comes");
	while(cd.part[0].size() < PLAY_SECTORS && ms < PLAY_LIMIT_MS) { tick(); ms += TICK_MS; }
	check(cd.part[0].size() == PLAY_SECTORS, "the Play's sectors reach partition 0");
	return failures == 0 ? 0 : 1;
}
