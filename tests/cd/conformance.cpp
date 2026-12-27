/**
 *    Name:         conformance.cpp
 *    Description:  The native's run of the CD block's conformance cases (#208): the cases of conformance.cases, written
 *                  from spec/cdblock alone, sent to the high-level CD block through the host registers on the system bus,
 *                  one fresh console each, on images generated here. A case's verdict is data. The test passes when the
 *                  cases that fail are exactly those of conformance_known.txt, each there with its item of
 *                  spec/cdblock/native.md, and the runner's two controls behave.
 *    Usage:        test_cd_conformance <cases> [<known>] [--only <case>]
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"
#include "cd/cd.h"
#include "cd/cd_board.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	// The host registers (spec/cdblock/interface.md 1) and SMPC's COMREG and SF (ST-169-R1 Figure 2.2).
	constexpr uint32_t DTR = 0x25818000, DTR_MIRROR = 0x25898000, HIRQ = 0x25890008, HIRQ_MASK = 0x2589000c;
	constexpr uint32_t CR1 = 0x25890018, CR_STEP = 4;
	constexpr uint32_t COMREG = 0x2010001F, SF = 0x20100063;
	constexpr uint8_t CMD_CDON = 0x08, CMD_CDOFF = 0x09;

	constexpr uint64_t CD_HZ = 20000000;            // the CD block's clock, the unit of the spec's times
	constexpr double SECTORS_PER_SECOND = 150;      // cdTick's unit, as machine.cpp gives it time
	constexpr uint64_t FIELD_CYCLES = CD_HZ / 60;   // cdPeriodic, once a field
	constexpr uint64_t STEP_MIN = 2, STEP_MAX = 2000, STEP_SHARE = 500;   // a wait's step: 1/500 of what it has waited
	constexpr uint64_t LIMIT_CMOK = 2000000, LIMIT_WAIT = 100000000, LIMIT_BOOT = 200000000;

	// --------------------------------------------------------------------------------------------- the images
	constexpr size_t RAW = 2352;
	constexpr uint32_t FIRST_FAD = 150;

	uint8_t bcd(uint32_t v) { return static_cast<uint8_t>((v / 10) << 4 | (v % 10)); }
	uint8_t pattern(uint32_t fad, uint32_t i) { return static_cast<uint8_t>(fad * 7 + i); }

	struct Sub { uint8_t file = 0, chan = 0, submode = 0, coding = 0; };

	// A raw sector: sync, header (MSF in BCD, mode), for mode 2 the subheader twice, and the pattern as user data.
	std::vector<uint8_t> rawSector(uint32_t fad, uint8_t mode, const Sub& sub)
	{
		std::vector<uint8_t> s(RAW, 0);
		for(int i = 1; i <= 10; i++) s[i] = 0xFF;
		s[12] = bcd(fad / 4500);
		s[13] = bcd(fad / 75 % 60);
		s[14] = bcd(fad % 75);
		s[15] = mode;
		const size_t user = mode == 2 ? 24 : 16;
		for(size_t i = user; i < user + (mode == 2 ? 2324 : 2048); i++) s[i] = pattern(fad, static_cast<uint32_t>(i - user));
		if(mode == 2)
			for(size_t at : { size_t(16), size_t(20) })
			{
				s[at] = sub.file; s[at + 1] = sub.chan; s[at + 2] = sub.submode; s[at + 3] = sub.coding;
			}
		return s;
	}

	// What a get of the sector sends at a get length (spec/cdblock/buffer.md, "Sector layout").
	std::vector<uint16_t> sectorWords(const std::vector<uint8_t>& s, uint32_t length)
	{
		size_t from = 0, bytes = RAW;
		if(length == 0)
		{
			const bool mode1 = s[15] == 1, form2 = s[15] == 2 && (s[18] & 0x20);
			from = mode1 ? 16 : 24;
			bytes = form2 ? 2324 : 2048;
		}
		else if(length == 1) { from = 16; bytes = 2336; }
		else if(length == 2) { from = 12; bytes = 2340; }
		std::vector<uint16_t> w;
		for(size_t i = from; i < from + bytes; i += 2) w.push_back(static_cast<uint16_t>(s[i] << 8 | s[i + 1]));
		return w;
	}

	// ISO 9660 (ECMA-119 8.4, 9.1): both-endian fields, the directory record, the XA area after the name.
	void both32(uint8_t* at, uint32_t v)
	{
		for(int i = 0; i < 4; i++) { at[i] = static_cast<uint8_t>(v >> (8 * i)); at[7 - i] = at[i]; }
	}

	struct Record
	{
		std::string name;
		uint32_t block = 0, length = 0;
		uint8_t flags = 0, unit = 0, gap = 0;
		uint16_t xa = 0;                              // the XA attribute word; 0 and no number: no XA area
		uint8_t number = 0;
	};

	std::vector<uint8_t> recordBytes(const Record& r)
	{
		const size_t name = r.name.size();
		const bool hasXa = r.xa != 0;
		size_t len = 33 + name + (name % 2 == 0 ? 1 : 0);
		const size_t area = len;
		if(hasXa) len += 14;
		if(len % 2) len++;
		std::vector<uint8_t> b(len, 0);
		b[0] = static_cast<uint8_t>(len);
		both32(&b[2], r.block);
		both32(&b[10], r.length);
		b[25] = r.flags;
		b[26] = r.unit;
		b[27] = r.gap;
		b[28] = 1; b[31] = 1;                         // volume sequence number
		b[32] = static_cast<uint8_t>(name);
		std::memcpy(&b[33], r.name.data(), name);
		if(hasXa)
		{
			b[area + 4] = static_cast<uint8_t>(r.xa >> 8);
			b[area + 5] = static_cast<uint8_t>(r.xa);
			b[area + 6] = 'X'; b[area + 7] = 'A';
			b[area + 8] = r.number;
		}
		return b;
	}

	using Sectors = std::vector<std::vector<uint8_t>>;   // by logical block: the 2048 bytes of user data

	// A directory's sectors: "." and "..", then the records, none across a sector (ECMA-119 6.8.1.1).
	void directory(Sectors& data, const Record& self, const Record& parent, const std::vector<Record>& files)
	{
		Record dot = self, dotdot = parent;
		dot.name = std::string(1, '\0');
		dotdot.name = std::string(1, '\1');
		std::vector<Record> all = { dot, dotdot };
		all.insert(all.end(), files.begin(), files.end());
		uint32_t block = self.block;
		size_t at = 0;
		for(const Record& r : all)
		{
			const std::vector<uint8_t> b = recordBytes(r);
			if(at + b.size() > 2048) { block++; at = 0; }
			std::memcpy(&data[block][at], b.data(), b.size());
			at += b.size();
		}
	}

	Record file(const std::string& name, uint32_t block, uint32_t length, uint8_t flags = 0, uint16_t xa = 0, uint8_t number = 0, uint8_t unit = 0, uint8_t gap = 0)
	{
		return Record{ name, block, length, flags, unit, gap, xa, number };
	}

	// The file system of the "data" image (conformance.cases' header).
	void fileSystem(Sectors& data)
	{
		const Record root = file("", 20, 2048, 2);
		std::vector<uint8_t>& pvd = data[16];
		std::fill(pvd.begin(), pvd.end(), uint8_t(0));
		pvd[0] = 1;
		std::memcpy(&pvd[1], "CD001", 5);
		pvd[6] = 1;
		Record inPvd = root;
		inPvd.name = std::string(1, '\0');
		const std::vector<uint8_t> rootBytes = recordBytes(inPvd);
		std::memcpy(&pvd[156], rootBytes.data(), rootBytes.size());

		for(uint32_t b = 20; b < 28; b++) std::fill(data[b].begin(), data[b].end(), uint8_t(0));
		for(uint32_t b = 100; b < 106; b++) std::fill(data[b].begin(), data[b].end(), uint8_t(0));

		const Record big = file("BIG", 100, 12288, 2), xadir = file("XADIR", 22, 2048, 0, 0x8800), empty = file("EMPTY", 24, 2048, 2), shortDir = file("SHORT", 26, 3000, 2);
		directory(data, root, root, {
			file("A.BIN;1", 30, 4196), file("B.BIN;1", 35, 2048, 0x81), big,
			file("C.XA;1", 40, 8192, 0, 0x2D00, 1, 1, 1), xadir, file("XAFILE;1", 36, 2048, 2, 0x0800), empty, shortDir,
			file("I.BIN;1", 110, 12288, 0, 0, 0, 2, 1) });
		directory(data, xadir, root, {});
		directory(data, empty, root, {});
		// SHORT's X1 is in its first sector and X2 in its second, which its length (3000, one sector) leaves out.
		directory(data, shortDir, root, { file("X1;1", 30, 1) });
		const std::vector<uint8_t> x2 = recordBytes(file("X2;1", 30, 1));
		std::memcpy(&data[27][0], x2.data(), x2.size());

		std::vector<Record> many;
		for(uint32_t i = 0; i < 300; i++)
		{
			char name[8];
			std::snprintf(name, sizeof(name), "F%03u;1", i);
			many.push_back(file(name, 200 + i, 2048 + i));
		}
		many[1].xa = 0x0800;
		many[1].number = 9;
		directory(data, big, root, many);
		// File ID 3's XA area is signed "ZZ": the block doesn't check it (files.md, "The file table and the window").
		for(size_t at = 0; at + 1 < data[100].size(); at++)
			if(data[100][at] == 'X' && data[100][at + 1] == 'A') { data[100][at] = data[100][at + 1] = 'Z'; break; }
	}

	struct Image
	{
		saturn::CdBin bin;
		std::string cue;
		std::map<uint32_t, std::vector<uint8_t>> sectors;   // by FAD, the data sectors
	};

	std::string msf(uint32_t frames)
	{
		char s[16];
		std::snprintf(s, sizeof(s), "%02u:%02u:%02u", frames / 4500, frames / 75 % 60, frames % 75);
		return s;
	}

	Image image(const std::string& name)
	{
		Image img;
		std::vector<uint8_t> bytes;
		std::string cue = "FILE \"d.bin\" BINARY\n";
		auto put = [&](const std::vector<uint8_t>& s, uint32_t fad) { bytes.insert(bytes.end(), s.begin(), s.end()); img.sectors[fad] = s; };
		auto silence = [&](uint32_t sectors) { bytes.insert(bytes.end(), sectors * RAW, 0); };
		auto track = [&](int n, const char* type, int32_t index0, uint32_t index1)
		{
			cue += "  TRACK 0" + std::to_string(n) + " " + type + "\n";
			if(index0 >= 0) cue += "    INDEX 00 " + msf(index0 - FIRST_FAD) + "\n";
			cue += "    INDEX 01 " + msf(index1 - FIRST_FAD) + "\n";
		};
		if(name == "audio")
		{
			track(1, "AUDIO", -1, 150);
			track(2, "AUDIO", -1, 4000);
			silence(9000 - 150);
		}
		else if(name == "late")
		{
			track(1, "MODE1/2352", 150, 300);
			for(uint32_t fad = 150; fad < 600; fad++) put(rawSector(fad, 1, {}), fad);
		}
		else if(name == "xa")
		{
			track(1, "MODE2/2352", -1, 150);
			for(uint32_t fad = 150; fad < 450; fad++)
				put(rawSector(fad, 2, { uint8_t(fad % 3), uint8_t(fad % 2), uint8_t(fad >= 400 ? 0x28 : 0x08), 0 }), fad);
		}
		else
		{
			Sectors data(600, std::vector<uint8_t>(2048));
			for(uint32_t lba = 0; lba < 600; lba++)
				for(uint32_t i = 0; i < 2048; i++) data[lba][i] = pattern(lba + FIRST_FAD, i);
			if(name == "data") fileSystem(data);
			// The Saturn header: hardware ID, maker ID, product number (the disc format standard's IP area).
			const int header = name == "saturn" ? 0 : name == "hdr15" ? 14 : name == "hdr16" ? 15 : -1;
			if(header >= 0) std::memcpy(data[header].data(), "SEGA SEGASATURN SEGA TP T-999   T-99999G  V1.000", 48);
			track(1, "MODE1/2352", -1, 150);
			for(uint32_t lba = 0; lba < 600; lba++)
			{
				std::vector<uint8_t> s = rawSector(lba + FIRST_FAD, 1, {});
				std::copy(data[lba].begin(), data[lba].end(), s.begin() + 16);
				put(s, lba + FIRST_FAD);
			}
			if(name == "data")
			{
				track(2, "AUDIO", 750, 900);
				track(3, "AUDIO", -1, 1200);
				silence(1500 - 750);
			}
		}
		img.bin = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
		img.cue = cue;
		return img;
	}

	// --------------------------------------------------------------------------------------------- the cases
	struct Line { int number; std::vector<std::string> word; };

	struct Case
	{
		std::string name, disc = "data", start = "ready", control;
		std::vector<Line> steps;
	};

	uint32_t hex(const std::string& s) { return static_cast<uint32_t>(std::strtoul(s.c_str(), nullptr, 16)); }
	uint64_t dec(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 10); }

	bool readCases(const char* path, std::vector<Case>& cases)
	{
		std::ifstream in(path);
		if(!in) return false;
		std::string text;
		bool open = false;
		for(int number = 1; std::getline(in, text); number++)
		{
			std::istringstream words(text);
			Line line{ number, {} };
			for(std::string w; words >> w;) line.word.push_back(w);
			if(line.word.empty() || line.word[0][0] == '#') continue;
			const std::string& d = line.word[0];
			if(d == "nocase") continue;
			if(d == "case") { cases.push_back({}); cases.back().name = line.word.at(1); open = true; }
			else if(!open) { std::printf("conformance: line %d outside a case\n", number); return false; }
			else if(d == "end") open = false;
			else if(d == "section") continue;
			else if(d == "disc") cases.back().disc = line.word.at(1);
			else if(d == "start") cases.back().start = line.word.at(1);
			else if(d == "control") cases.back().control = line.word.at(1);
			else cases.back().steps.push_back(line);
		}
		return !open;
	}

	// --------------------------------------------------------------------------------------------- the console
	struct Fail { std::string what; };          // a check that failed
	struct Abort { std::string what; };         // the case can't go on

	std::string hex4(uint32_t v) { char s[12]; std::snprintf(s, sizeof(s), "%04x", v); return s; }

	bool matches(const std::string& pattern, uint16_t value)
	{
		const std::string v = hex4(value);
		for(int i = 0; i < 4; i++)
			if(pattern[i] != '.' && std::tolower(static_cast<unsigned char>(pattern[i])) != v[i]) return false;
		return true;
	}

	// The SH-1 board's firmware image (--firmware): the same cases against it instead of the high-level block.
	std::vector<uint8_t> boardFirmware;

	struct Console
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master{*bus, "master"};
		std::map<std::string, Image>& images;
		std::vector<std::unique_ptr<saturn::CdReader>> readers;
		std::string disc;
		uint64_t now = 0, nextField = FIELD_CYCLES, sent = 0, cmok = 0, origin = 0, measured = 0;
		double sh2Rest = 0;
		uint16_t answer[4] = {};
		std::string port = "dtr";
		bool longHeld = false;
		uint16_t longLow = 0;

		explicit Console(std::map<std::string, Image>& images_) : images(images_)
		{
			this->bus->cpuMaster = &this->master;
			std::string error;
			if(!boardFirmware.empty() && !this->bus->useCdBoard(boardFirmware, error)) throw Abort{ "the board: " + error };
		}

		Image& imageOf(const std::string& name)
		{
			auto it = this->images.find(name);
			if(it == this->images.end()) it = this->images.emplace(name, image(name)).first;
			return it->second;
		}

		void insert(const std::string& name)
		{
			this->disc = name;
			// The board's drive starts with a disc of its own.
			if(name == "none" && !boardFirmware.empty()) this->bus->cdBoard->emptyTray();
			if(name == "none") return;
			Image& img = this->imageOf(name);
			this->readers.push_back(std::make_unique<saturn::CdReader>());
			if(!this->readers.back()->loadCue(img.cue, saturn::CdBinMap{ { "d.bin", img.bin } }) || !this->bus->mountDisc(this->readers.back().get()))
				throw Abort{ "the image " + name + " would not mount" };
		}

		void advance(uint64_t cycles)
		{
			this->now += cycles;
			this->sh2Rest += static_cast<double>(cycles) * static_cast<double>(this->bus->clockHz()) / CD_HZ;
			const int64_t sh2 = static_cast<int64_t>(this->sh2Rest);
			this->sh2Rest -= static_cast<double>(sh2);
			this->bus->smpcTick(sh2);
			if(!boardFirmware.empty()) { this->bus->cdBoardRun(sh2); return; }
			this->bus->cdTick(static_cast<double>(cycles) * SECTORS_PER_SECOND / CD_HZ);
			while(this->now >= this->nextField) { this->bus->cdPeriodic(); this->nextField += FIELD_CYCLES; }
		}

		template<class F> bool until(F done, uint64_t limit)
		{
			const uint64_t from = this->now;
			while(!done())
			{
				const uint64_t waited = this->now - from;
				if(waited >= limit) return false;
				this->advance(std::clamp(waited / STEP_SHARE, STEP_MIN, STEP_MAX));
			}
			return true;
		}

		uint16_t hirq() { return this->bus->readWord(HIRQ); }
		void clearHirq(uint16_t bits) { this->bus->writeWord(HIRQ, static_cast<uint16_t>(~bits)); }
		uint16_t cr(int i) { return this->bus->readWord(CR1 + CR_STEP * i); }
		void write(const uint16_t* words, int count)
		{
			for(int i = 0; i < count; i++) this->bus->writeWord(CR1 + CR_STEP * i, words[i]);
		}

		void command(const uint16_t (&words)[4], bool read)
		{
			this->clearHirq(0x0001);
			this->sent = this->now;
			this->write(words, 4);
			if(!this->until([&] { return (this->hirq() & 0x0001) != 0; }, LIMIT_CMOK)) throw Abort{ "no CMOK for " + hex4(words[0]) };
			this->cmok = this->origin = this->now;
			this->measured = this->cmok - this->sent;
			if(read)
				for(int i = 0; i < 4; i++) this->answer[i] = this->cr(i);
		}

		void command(uint16_t a, uint16_t b, uint16_t c, uint16_t d)
		{
			const uint16_t words[4] = { a, b, c, d };
			this->command(words, true);
		}

		void waitHirq(uint16_t bits, uint64_t limit)
		{
			if(!this->until([&] { return (this->hirq() & bits) == bits; }, limit))
				throw Abort{ "HIRQ " + hex4(bits) + " never set, HIRQ " + hex4(this->hirq()) };
			this->measured = this->now - this->origin;
		}

		// CR1-CR4 as they read now against a pattern; a '----' register is not read.
		bool report(const std::vector<std::string>& p, std::string& got)
		{
			bool ok = true;
			got.clear();
			for(int i = 0; i < 4; i++)
			{
				if(p[i] == "----") { got += " ----"; continue; }
				const uint16_t v = this->cr(i);
				got += " " + hex4(v);
				ok = matches(p[i], v) && ok;
			}
			return ok;
		}

		void waitReport(const std::vector<std::string>& p, uint64_t limit)
		{
			std::string got;
			if(!this->until([&] { return this->report(p, got); }, limit))
				throw Abort{ "no report " + p[0] + " " + p[1] + " " + p[2] + " " + p[3] + ", last" + got };
			this->measured = this->now - this->origin;
		}

		uint16_t readData()
		{
			if(this->port == "mirror") return this->bus->readWord(DTR_MIRROR);
			if(this->port != "long") return this->bus->readWord(DTR);
			if(this->longHeld) { this->longHeld = false; return this->longLow; }
			const uint32_t v = this->bus->readLong(DTR);
			this->longLow = static_cast<uint16_t>(v);
			this->longHeld = true;
			return static_cast<uint16_t>(v >> 16);
		}

		void compare(const std::vector<uint16_t>& want)
		{
			size_t wrong = 0, first = 0;
			uint16_t got = 0;
			for(size_t i = 0; i < want.size(); i++)
			{
				const uint16_t v = this->readData();
				if(v != want[i] && !wrong++) { first = i; got = v; }
			}
			if(wrong) throw Fail{ std::to_string(wrong) + " of " + std::to_string(want.size()) + " words differ, word " + std::to_string(first) + " " + hex4(got) + " want " + hex4(want[first]) };
		}

		// A put of whole raw sectors through filter `filter` (buffer.md 0x64 at put length 3).
		void putSectors(uint16_t filter, const Sectors& sectors)
		{
			this->command(0x60FF, 0x0300, 0, 0);
			this->clearHirq(0x0002);
			this->command(0x6400, 0, static_cast<uint16_t>(filter << 8), static_cast<uint16_t>(sectors.size()));
			if(this->answer[0] >> 8 == 0xFF || (this->answer[0] & 0x8000)) throw Abort{ "put refused, CR1 " + hex4(this->answer[0]) };
			this->waitHirq(0x0002, LIMIT_WAIT);
			for(const auto& s : sectors)
				for(uint16_t w : sectorWords(s, 3)) this->bus->writeWord(DTR, w);
			this->clearHirq(0x0080);
			this->command(0x0600, 0, 0, 0);
			this->waitHirq(0x0080, LIMIT_WAIT);
		}

		void smpc(uint8_t code)
		{
			this->bus->writeByte(SF, 1);
			this->bus->writeByte(COMREG, code);
		}

		void release()
		{
			this->smpc(CMD_CDOFF);
			if(!this->until([&] { return (this->bus->readByte(SF) & 1) == 0; }, LIMIT_WAIT)) throw Abort{ "CDOFF never ended" };
			this->smpc(CMD_CDON);
			this->origin = this->sent = this->now;
		}

		// The setup's wait for a drive paused at frame 150: Get CD Status until it answers so. It polls with the command
		// and not the periodic report, so a setup doesn't depend on what the report cases test (the signature's end).
		void waitPaused()
		{
			const std::vector<std::string> paused = { "01..", "....", "..00", "0096" };
			const uint64_t from = this->now;
			for(;;)
			{
				this->command(0, 0, 0, 0);
				bool ok = true;
				for(int i = 0; i < 4; i++) ok = matches(paused[i], this->answer[i]) && ok;
				if(ok) return;
				if(this->now - from >= LIMIT_BOOT)
					throw Abort{ "the drive never paused at 150, 00 answers " + hex4(this->answer[0]) + " " + hex4(this->answer[1]) + " " + hex4(this->answer[2]) + " " + hex4(this->answer[3]) };
				this->until([] { return false; }, CD_HZ / 200);
			}
		}

		void start(const Case& c)
		{
			this->insert(c.disc);
			if(c.start == "cdon") this->release();
			else if(c.start == "boot") { this->release(); this->clearHirq(0xFFFF); this->waitHirq(0x0001, LIMIT_BOOT); }
			else if(c.start == "ready" || c.start == "auth")
			{
				this->waitPaused();
				if(c.start == "auth")
				{
					this->clearHirq(0x0200);
					this->command(0xE000, 0, 0, 0);
					this->waitHirq(0x0200, 500000000);
					this->waitPaused();
				}
			}
		}

		void step(const Line& line)
		{
			const std::vector<std::string>& w = line.word;
			const std::string& d = w[0];
			auto words4 = [&](uint16_t (&out)[4]) { for(int i = 0; i < 4; i++) out[i] = static_cast<uint16_t>(hex(w.at(1 + i))); };
			const std::vector<std::string> four(w.begin() + 1, w.begin() + std::min<size_t>(w.size(), 5));
			if(d == "cmd" || d == "cmdhold") { uint16_t c[4]; words4(c); this->command(c, d == "cmd"); }
			else if(d == "sel")
			{
				uint16_t c[4];
				words4(c);
				this->clearHirq(0x0040);
				this->command(c, true);
				this->waitHirq(0x0040, LIMIT_WAIT);
			}
			else if(d == "send") { uint16_t c[4]; words4(c); this->sent = this->now; this->write(c, 4); }
			else if(d == "send3")
			{
				uint16_t c[3];
				for(int i = 0; i < 3; i++) c[i] = static_cast<uint16_t>(hex(w.at(1 + i)));
				this->write(c, 3);
			}
			else if(d == "ans")
			{
				bool ok = true;
				std::string got;
				for(int i = 0; i < 4; i++) { got += " " + hex4(this->answer[i]); ok = matches(four.at(i), this->answer[i]) && ok; }
				if(!ok) throw Fail{ "answered" + got + " want " + four[0] + " " + four[1] + " " + four[2] + " " + four[3] };
			}
			else if(d == "peek")
			{
				std::string got;
				if(!this->report(four, got)) throw Fail{ "CR reads" + got + " want " + four[0] + " " + four[1] + " " + four[2] + " " + four[3] };
			}
			else if(d == "waitreport") this->waitReport(four, w.size() > 5 ? dec(w[5]) : LIMIT_WAIT);
			else if(d == "hirq")
			{
				const uint16_t v = this->hirq(), set = static_cast<uint16_t>(hex(w.at(1))), clr = static_cast<uint16_t>(hex(w.at(2)));
				if((v & set) != set || (v & clr)) throw Fail{ "HIRQ " + hex4(v) + " want " + w[1] + " set, " + w[2] + " clear" };
			}
			else if(d == "clear") this->clearHirq(static_cast<uint16_t>(hex(w.at(1))));
			else if(d == "waithirq") this->waitHirq(static_cast<uint16_t>(hex(w.at(1))), w.size() > 2 ? dec(w[2]) : LIMIT_WAIT);
			else if(d == "within" || d == "about")
			{
				// The spec's figure, widened 4% (the bench against a console) or 10% ("~"), and the runner's own step.
				const double tol = d == "within" ? 0.04 : 0.10;
				const double low = static_cast<double>(dec(w.at(1))), high = w.size() > 2 ? static_cast<double>(dec(w[2])) : low;
				const double step = static_cast<double>(std::clamp(this->measured / STEP_SHARE, STEP_MIN, STEP_MAX));
				const double got = static_cast<double>(this->measured);
				if(got < low * (1 - tol) - step || got > high * (1 + tol) + step)
					throw Fail{ "took " + std::to_string(this->measured) + " cycles, want " + d + " " + w[1] + (w.size() > 2 ? " " + w[2] : "") };
			}
			else if(d == "mark") this->origin = this->now;
			else if(d == "fromcmd") this->origin = this->sent;
			else if(d == "wait") this->until([] { return false; }, dec(w.at(1)));
			else if(d == "mask") this->bus->writeWord(HIRQ_MASK, static_cast<uint16_t>(hex(w.at(1))));
			else if(d == "maskis")
			{
				const uint16_t v = this->bus->readWord(HIRQ_MASK);
				if(v != hex(w.at(1))) throw Fail{ "HIRQ mask " + hex4(v) + " want " + w[1] };
			}
			else if(d == "port") this->port = w.at(1);
			else if(d == "read")
			{
				std::vector<uint16_t> want;
				for(size_t i = 2; i < w.size(); i++)
				{
					const size_t star = w[i].find('*');
					const uint64_t times = star == std::string::npos ? 1 : dec(w[i].substr(star + 1));
					want.insert(want.end(), times, static_cast<uint16_t>(hex(w[i].substr(0, star))));
				}
				if(want.size() != dec(w.at(1))) throw Abort{ "read " + w[1] + " lists " + std::to_string(want.size()) + " words" };
				this->compare(want);
			}
			else if(d == "skip") for(uint64_t i = 0; i < dec(w.at(1)); i++) this->readData();
			else if(d == "write")
				for(uint64_t i = 0; i < dec(w.at(1)); i++) this->bus->writeWord(DTR, static_cast<uint16_t>(hex(w.at(2))));
			else if(d == "readsec")
				this->compare(sectorWords(this->imageOf(this->disc).sectors.at(static_cast<uint32_t>(dec(w.at(1)))), static_cast<uint32_t>(dec(w.at(2)))));
			else if(d == "put" || d == "readput")
			{
				const size_t at = d == "put" ? 2 : 3;
				const uint32_t fad = static_cast<uint32_t>(dec(w.at(d == "put" ? 2 : 1)));
				const size_t m = d == "put" ? at + 1 : at;
				const std::vector<uint8_t> s = rawSector(fad, static_cast<uint8_t>(hex(w.at(m))),
					{ uint8_t(hex(w.at(m + 1))), uint8_t(hex(w.at(m + 2))), uint8_t(hex(w.at(m + 3))), uint8_t(hex(w.at(m + 4))) });
				// A mode 1 sector has no subheader: the four bytes given for it are the first of its user data.
				std::vector<uint8_t> raw = s;
				if(raw[15] != 2)
					for(int i = 0; i < 4; i++) raw[16 + i] = static_cast<uint8_t>(hex(w.at(m + 1 + i)));
				if(d == "put") this->putSectors(static_cast<uint16_t>(hex(w.at(1))), { raw });
				else this->compare(sectorWords(raw, static_cast<uint32_t>(dec(w.at(2)))));
			}
			else if(d == "putn")
			{
				Sectors sectors;
				const uint32_t first = static_cast<uint32_t>(dec(w.at(2)));
				for(uint32_t i = 0; i < dec(w.at(3)); i++) sectors.push_back(rawSector(first + i, 1, {}));
				this->putSectors(static_cast<uint16_t>(hex(w.at(1))), sectors);
			}
			else if(d == "avoid")
			{
				const uint16_t bits = static_cast<uint16_t>(hex(w.at(1)));
				const std::vector<std::string> never(w.begin() + 2, w.begin() + 6);
				std::string got;
				bool seen = false;
				if(!this->until([&] { seen = this->report(never, got); return seen || (this->hirq() & bits) == bits; }, dec(w.at(6))))
					throw Abort{ "HIRQ " + w[1] + " never set" };
				if(seen) throw Fail{ "CR read" + got };
			}
			else if(d == "open") this->bus->ejectDisc();
			else if(d == "close") this->insert(w.at(1));
			else throw Abort{ "unknown directive " + d };
		}
	};

	// The case's failed checks, empty when it passed.
	std::string run(const Case& c, std::map<std::string, Image>& images)
	{
		std::string fails;
		int at = 0;
		try
		{
			Console console(images);
			console.start(c);
			for(const Line& line : c.steps)
			{
				at = line.number;
				try { console.step(line); }
				catch(const Fail& f) { fails += " [line " + std::to_string(at) + ": " + f.what + "]"; }
			}
		}
		catch(const Abort& a) { fails += std::string(" [") + (at ? "line " + std::to_string(at) : "setup") + ": " + a.what + "]"; }
		catch(const std::exception& e) { fails += std::string(" [line ") + std::to_string(at) + ": " + e.what() + "]"; }
		return fails;
	}
}

int main(int argc, char** argv)
{
	const char* casesPath = nullptr;
	const char* knownPath = nullptr;
	std::set<std::string> only;     // --only, once for each case
	for(int i = 1; i < argc; i++)
	{
		if(!std::strcmp(argv[i], "--only") && i + 1 < argc) only.insert(argv[++i]);
		else if(!std::strcmp(argv[i], "--firmware") && i + 1 < argc)
		{
			std::ifstream in(argv[++i], std::ios::binary);
			boardFirmware.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			if(boardFirmware.empty()) { std::printf("conformance: the firmware would not load\n"); return 2; }
		}
		else if(!casesPath) casesPath = argv[i];
		else knownPath = argv[i];
	}
	std::vector<Case> cases;
	if(!casesPath || !readCases(casesPath, cases)) { std::printf("conformance: the cases would not load\n"); return 2; }

	// The known list: a case and its item of native.md, one a line.
	std::map<std::string, std::string> known;
	if(knownPath)
	{
		std::ifstream in(knownPath);
		if(!in) { std::printf("conformance: the known list would not load\n"); return 2; }
		for(std::string text; std::getline(in, text);)
		{
			std::istringstream words(text);
			std::string name, item;
			if(!(words >> name) || name[0] == '#') continue;
			std::getline(words >> std::ws, item);
			if(item.empty() || known.count(name)) { std::printf("conformance: %s is listed twice or names no item\n", name.c_str()); return 2; }
			known[name] = item;
		}
	}

	std::map<std::string, Image> images;
	std::set<std::string> names;
	int passed = 0, expected = 0, surprises = 0;
	for(const Case& c : cases)
	{
		if(!names.insert(c.name).second) { std::printf("conformance: two cases named %s\n", c.name.c_str()); return 2; }
		if(!only.empty() && !only.count(c.name)) continue;
		const std::string fails = run(c, images);
		const bool ok = fails.empty();
		if(!c.control.empty())
		{
			const bool good = ok == (c.control == "pass");
			if(!good) surprises++;
			std::printf("%s %s: control, must %s%s\n", good ? "CONTROL-OK" : "CONTROL-BAD", c.name.c_str(), c.control.c_str(), fails.c_str());
		}
		else if(ok)
		{
			passed++;
			if(known.count(c.name)) { surprises++; std::printf("PASS-BUT-LISTED %s: %s\n", c.name.c_str(), known[c.name].c_str()); }
			else std::printf("PASS %s\n", c.name.c_str());
		}
		else if(known.count(c.name)) { expected++; std::printf("KNOWN %s (%s):%s\n", c.name.c_str(), known[c.name].c_str(), fails.c_str()); }
		else { surprises++; std::printf("FAIL %s:%s\n", c.name.c_str(), fails.c_str()); }
		std::fflush(stdout);
	}
	for(const auto& k : known)
		if(only.empty() && !names.count(k.first)) { surprises++; std::printf("LISTED-BUT-MISSING %s\n", k.first.c_str()); }
	std::printf("conformance: %d passed, %d known failures, %d unexpected\n", passed, expected, surprises);
	return surprises ? 1 : 0;
}
