/**
 *    Name:         saroo.cpp
 *    Description:  --drive saroo (#333): a SAROO in the CD block's place. The nine commands its firmware carries out
 *                  with CMOK and no answer (tpunix/SAROO, saturn_cdc.c, 12-02-2026, as cheviman/saturn-fullset#991
 *                  reads it) leave CR1-CR4 as the command before left them; a play's data sectors come 7 times as
 *                  fast as a 2x drive's (saturn-fullset#34's runs), and a command's answer in 0.05 / 7 of a sector
 *                  (#995's reads, CD_SAROO_SPEED). The control of each is the ODE: the nine are answered, the sectors
 *                  come at 150 a second and an answer takes the block's own time.
 *    Version:      0.2.1
 *    Created:      26-12-2026
 *    Modified:     27-12-2026 (0.2.1: #180, the block's own answer time), 26-12-2026 (0.2.0: the command's answer time)
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"
#include "cd/cd.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
	constexpr uint32_t CD_HIRQ_AT = 0x25890008;
	constexpr uint32_t CD_CR1_AT = 0x25890018;       // CR1-CR4, four bytes apart
	constexpr uint32_t CD_CR_STEP = 4;
	constexpr uint16_t HIRQ_CMOK = 0x0001;
	constexpr double TICK = 0.01;                    // cdTick's unit is a sector at 2x, 1/150 s
	constexpr double ANSWER_TICK = 0.0001;
	constexpr uint32_t FAD_FIRST = 150;
	constexpr int32_t AUTH_SATURN = 4;
	constexpr size_t DISC_SECTORS = 200;
	constexpr size_t SECTOR_BYTES = 2048;
	constexpr char DISC_SIGNATURE[] = "SEGA SEGASATURN ";

	using Crs = std::array<uint16_t, 4>;

	int failures = 0;
	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	// A drive paused at the disc's start, authenticated, connected to filter 0 and partition 0.
	struct Drive
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master{*bus, "master"};

		Drive(saturn::CdReader& reader, bool saroo)
		{
			this->bus->cpuMaster = &this->master;
			this->bus->cdDriveOde = true;
			this->bus->cdDriveSaroo = saroo;
			this->bus->mountDisc(&reader);
			auto& cd = *this->bus->cd;
			cd.phase = "paused";
			cd.playLockPending = false;
			cd.authType = AUTH_SATURN;
			cd.driveConn = 0;
			cd.filters[0].connTrue = 0;
			cd.filters[0].mode = 0;
			this->bus->_cdPositionFrom(0x800000 | FAD_FIRST);
			cd.accum = 0;
		}

		// A command and CR1-CR4 as the host reads them once it is done; false in `ok` without CMOK.
		Crs command(const Crs& cr, bool* ok = nullptr)
		{
			this->bus->writeWord(CD_HIRQ_AT, static_cast<uint16_t>(~HIRQ_CMOK));
			for(uint32_t i = 0; i < 4; i++) this->bus->writeWord(CD_CR1_AT + CD_CR_STEP * i, cr[i]);
			while(this->bus->cdCmdPending >= 0) this->bus->cdTick(TICK);
			if(ok) *ok = (this->bus->readWord(CD_HIRQ_AT) & HIRQ_CMOK) != 0;
			Crs got;
			for(uint32_t i = 0; i < 4; i++) got[i] = this->bus->readWord(CD_CR1_AT + CD_CR_STEP * i);
			return got;
		}

		// cdTick's sectors a command waits for its answer.
		double answerTime()
		{
			for(uint32_t i = 0; i < 4; i++) this->bus->writeWord(CD_CR1_AT + CD_CR_STEP * i, 0);
			double units = 0;
			for(; this->bus->cdCmdPending >= 0 && units < 1; units += ANSWER_TICK) this->bus->cdTick(ANSWER_TICK);
			return units;
		}

		// cdTick's sectors from the 10th sector in partition 0 to the 90th of a play, or -1.
		double eightySectors()
		{
			this->command({ 0x1080, FAD_FIRST, 0x0080, 100 });
			double units = 0, at10 = -1;
			while(units < 1000)
			{
				const size_t held = this->bus->cd->part[0].size();
				if(at10 < 0 && held >= 10) at10 = units;
				if(held >= 90) return units - at10;
				this->bus->cdTick(TICK);
				units += TICK;
			}
			return -1;
		}
	};
}

int main()
{
	saturn::CdReader reader;
	std::vector<uint8_t> bytes(DISC_SECTORS * SECTOR_BYTES, 0);
	for(size_t i = 0; i + 1 < sizeof(DISC_SIGNATURE); i++) bytes[i] = static_cast<uint8_t>(DISC_SIGNATURE[i]);
	if(!reader.loadImage(bytes.data(), bytes.size(), "saroo.iso")) { std::printf("saroo: the disc would not load\n"); return 1; }

	// Get Hardware Info's answer stays in CR1-CR4: none of the nine answers like it. Each on filter or partition 0
	// with operands it takes; Calc Actual Size on the empty partition, which answers WAIT.
	const Crs hardwareInfo = { 0x0100, 0, 0, 0 };
	const struct { const char* name; Crs cr; } unanswered[] = {
		{ "30h Set CD Device Connection", { 0x3000, 0, 0x0000, 0 } },
		{ "40h Set Filter Range", { 0x4000, 0x0096, 0x0000, 0x0064 } },
		{ "42h Set Filter Subheader Conditions", { 0x4200, 0, 0x0000, 0 } },
		{ "44h Set Filter Mode", { 0x4400, 0, 0x0000, 0 } },
		{ "46h Set Filter Connection", { 0x4603, 0x00FF, 0x0000, 0 } },
		{ "48h Reset Selector", { 0x48FC, 0, 0x0000, 0 } },
		{ "52h Calculate Actual Size", { 0x5200, 0, 0x0000, 0xFFFF } },
		{ "60h Set Sector Length", { 0x6000, 0, 0, 0 } },
		{ "75h Abort File", { 0x7500, 0, 0, 0 } },
	};
	for(const auto& u : unanswered)
	{
		for(const bool saroo : { true, false })
		{
			Drive d(reader, saroo);
			const Crs before = d.command(hardwareInfo);
			bool ok = false;
			const Crs after = d.command(u.cr, &ok);
			if(saroo) check(ok && after == before, std::string(u.name) + ": CMOK, CR1-CR4 as before");
			else check(ok && after != before, std::string(u.name) + ": answered (control)");
		}
	}
	{
		// A command not among them is answered.
		Drive d(reader, true);
		const Crs before = d.command(hardwareInfo);
		check(d.command({ 0x5000, 0, 0, 0 }) != before, "50h Get Buffer Size is answered on the SAROO");
	}

	{
		// The answer's wait: the block's own on the ODE (the control), Get CD Status's 186 cycles of 20 MHz
		// (spec/cdblock/interface.md 2), 0.0014 of a sector; on the SAROO 0.05 / 7, as its reads fit the console (#333).
		Drive ode(reader, false), saroo(reader, true);
		const double a = ode.answerTime(), b = saroo.answerTime();
		check(a > 0.00135 && a < 0.00155, "the ODE answers a command in " + std::to_string(a) + " sector times, 0.0014 (control)");
		check(b > 0.0069 && b < 0.0075, "the SAROO answers in " + std::to_string(b) + ", 0.05 / 7");
	}

	// 80 sectors: 80 units at 2x, 80 / 7 on the SAROO.
	{
		Drive ode(reader, false), saroo(reader, true);
		const double a = ode.eightySectors(), b = saroo.eightySectors();
		check(a > 79 && a < 81, "the ODE's 80 sectors take " + std::to_string(a) + " sector times, 80 (control)");
		check(b > 11.3 && b < 11.6, "the SAROO's take " + std::to_string(b) + ", 80 / 7");
	}

	std::printf("saroo: %d failures\n", failures);
	return failures ? 1 : 0;
}
