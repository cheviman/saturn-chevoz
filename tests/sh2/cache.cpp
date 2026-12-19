/**
 *    Name:         cache.cpp
 *    Description:  The SH-2's cache holds data as well as instructions (#22): two CPUs on one bus, each with its
 *                  own cache, which doesn't see the other's writes. The slave reads a word through the cache area,
 *                  the master changes it, and the slave reads the old value; after an associative purge of the
 *                  line, or through the cache-through mirror, the new one; the control, with the slave's cache off
 *                  (CE = 0), the new one. Then OD (no data replacement), TW (two ways as RAM), the pseudo-LRU's
 *                  order, write-through, TAS.B, the address array with CCR's way, a CCR write's landing after
 *                  the next instruction, and which way the address array gives after a write of W1-W0 (#154). Every
 *                  expected value is worked out here from the SH7604 hardware manual (section 8, pp. 213-229) or
 *                  from the console's sh2_cache and ccr_way runs (cheviman/saturn-fullset#242, #154), not read from the emulator.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     04-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{

int failures = 0;
int checks = 0;

void check(bool ok, const std::string& what)
{
	++checks;
	if(!ok)
	{
		std::printf("FAIL: %s\n", what.c_str());
		++failures;
	}
}

void checkEq(uint32_t got, uint32_t want, const std::string& what)
{
	++checks;
	if(got != want)
	{
		std::printf("FAIL: %s: got %08X, want %08X\n", what.c_str(), got, want);
		++failures;
	}
}

// The partitions, address bits A31-A29 (table 8.2, p. 216).
constexpr uint32_t CACHE_THROUGH = 0x20000000;	// 001
constexpr uint32_t PURGE = 0x40000000;		// 010, associative purge
constexpr uint32_t ADDRESS_ARRAY = 0x60000000;	// 011
constexpr uint32_t DATA_ARRAY = 0xC0000000;	// 110
// CCR, H'FFFFFE92, and its bits (8.2, pp. 214-215).
constexpr uint32_t CCR = 0xFFFFFE92;
constexpr uint8_t CE = 0x01;
constexpr uint8_t ID = 0x02;
constexpr uint8_t OD = 0x04;
constexpr uint8_t TW = 0x08;
constexpr uint8_t CP = 0x10;
constexpr uint8_t WAY_SHIFT = 6;		// W1-W0
// The address array's read data (figure 8.11, p. 226): the tag A28-A10, the LRU in D9-D4, the valid bit D2.
constexpr uint32_t AA_TAG_MASK = 0x1FFFFC00;
constexpr uint32_t AA_LRU_SHIFT = 4;
constexpr uint32_t AA_LRU_MASK = 0x3F;
constexpr uint32_t AA_VALID = 0x4;
constexpr uint32_t AA_VALID_ADDR = 0x4;	// the valid bit's place in an address array write's address
// The geometry (8.1, p. 213): 16-byte lines, the entry A9-A4, so addresses 1 KB apart share an entry.
constexpr uint32_t LINE = 16;
constexpr uint32_t WAY_STRIDE = 0x400;	// one way of the data array (8.4.8, p. 224), and the step between tags
// The word the CPUs share, in the cache area, and its two values.
constexpr uint32_t X = 0x00040100;
constexpr uint32_t OLD = 0x11111111;
constexpr uint32_t NEW = 0x22222222;
// The code the CCR cases run, in the cache-through area so its fetches use no line.
constexpr uint32_t CODE = CACHE_THROUGH | 0x00080000;
// Instruction codes (SH7604 hardware manual, table 2.x): MOV.B Rm,@Rn 0010nnnnmmmm0000; MOV.B @Rm,Rn
// 0110nnnnmmmm0000; MOV.L @Rm,Rn 0110nnnnmmmm0010; NOP 0000000000001001; TAS.B @Rn 0100nnnn00011011.
constexpr uint16_t movbStore(uint32_t m, uint32_t n) { return static_cast<uint16_t>(0x2000 | (n << 8) | (m << 4)); }
constexpr uint16_t movbLoad(uint32_t m, uint32_t n) { return static_cast<uint16_t>(0x6000 | (n << 8) | (m << 4)); }
constexpr uint16_t movlLoad(uint32_t m, uint32_t n) { return static_cast<uint16_t>(0x6002 | (n << 8) | (m << 4)); }
constexpr uint16_t tasb(uint32_t n) { return static_cast<uint16_t>(0x401B | (n << 8)); }
constexpr uint16_t NOP = 0x0009;
// The console's NOP count after a CCR write that gave the new value (sh2_cache 0.2.0, OFF_NOPS, cheviman/saturn-fullset#242).
constexpr uint32_t NOPS_MEASURED = 8;
constexpr uint32_t T_BIT = 0x1;

// 1 MB of flat RAM over the whole space, as the other SH-2 tests' bus, counting the longword reads.
class FlatBus : public saturn::Bus
{
public:
	std::array<uint8_t, 0x100000> ram{};
	std::vector<uint32_t> longReads;

	uint8_t readByte(uint32_t a) override { return ram[a & 0xFFFFF]; }
	uint16_t readWord(uint32_t a) override
	{
		return static_cast<uint16_t>((ram[a & 0xFFFFF] << 8) | ram[(a + 1) & 0xFFFFF]);
	}
	uint32_t readLong(uint32_t a) override
	{
		longReads.push_back(a);
		return (static_cast<uint32_t>(ram[a & 0xFFFFF]) << 24) | (ram[(a + 1) & 0xFFFFF] << 16) |
			(ram[(a + 2) & 0xFFFFF] << 8) | ram[(a + 3) & 0xFFFFF];
	}
	void writeByte(uint32_t a, uint8_t v) override { ram[a & 0xFFFFF] = v; }
	void writeWord(uint32_t a, uint16_t v) override
	{
		ram[a & 0xFFFFF] = static_cast<uint8_t>(v >> 8);
		ram[(a + 1) & 0xFFFFF] = static_cast<uint8_t>(v);
	}
	void writeLong(uint32_t a, uint32_t v) override
	{
		ram[a & 0xFFFFF] = static_cast<uint8_t>(v >> 24);
		ram[(a + 1) & 0xFFFFF] = static_cast<uint8_t>(v >> 16);
		ram[(a + 2) & 0xFFFFF] = static_cast<uint8_t>(v >> 8);
		ram[(a + 3) & 0xFFFFF] = static_cast<uint8_t>(v);
	}
	void put16(uint32_t a, uint16_t v) { writeWord(a, v); }
};

// A write to CCR, then a read of it, which waits for the write to land (7.11.2, pp. 210-211), as Janus's
// cpu_cache_ccr_sync does.
void setCcr(saturn::Sh2& cpu, uint8_t v)
{
	cpu.writeByte(CCR, v);
	(void)cpu.readByte(CCR);
}

// The cache purged and set to MODE (CE and the rest), as the manual's initialization: CE off, CP, then the mode
// (figure 8.12, p. 226).
void initCache(saturn::Sh2& cpu, uint8_t mode)
{
	setCcr(cpu, 0);
	setCcr(cpu, CP);
	setCcr(cpu, mode);
}

struct Machine
{
	std::unique_ptr<FlatBus> bus = std::make_unique<FlatBus>();
	std::unique_ptr<saturn::Sh2> master;
	std::unique_ptr<saturn::Sh2> slave;

	Machine()
	{
		master = std::make_unique<saturn::Sh2>(*bus, "master");
		slave = std::make_unique<saturn::Sh2>(*bus, "slave");
		master->reset();
		slave->reset();
	}
};

// The address array's word for ENTRY's line in WAY: the way is CCR's W1-W0 (8.4.9, p. 225).
uint32_t addressArray(saturn::Sh2& cpu, uint32_t addr, uint32_t way, uint8_t mode)
{
	setCcr(cpu, static_cast<uint8_t>(mode | (way << WAY_SHIFT)));
	const uint32_t v = cpu.readLong(ADDRESS_ARRAY | (addr & 0x3F0));
	setCcr(cpu, mode);
	return v;
}

// The way of the line holding ADDR, by the address array, or -1.
int wayOf(saturn::Sh2& cpu, uint32_t addr, uint8_t mode)
{
	for(uint32_t w = 0; w < 4; ++w)
	{
		const uint32_t v = addressArray(cpu, addr, w, mode);
		if((v & AA_VALID) && (v & AA_TAG_MASK) == (addr & AA_TAG_MASK)) return static_cast<int>(w);
	}
	return -1;
}

// 1. The issue's test: the slave's stale read, and what makes it read the new value.
void staleRead()
{
	for(int step = 0; step < 4; ++step)
	{
		Machine m;
		m.master->writeLong(CACHE_THROUGH | X, OLD);
		initCache(*m.slave, step == 3 ? 0 : CE);	// step 3 is the control: the slave's cache off
		checkEq(m.slave->readLong(X), OLD, "stale: the slave's first read");
		m.master->writeLong(CACHE_THROUGH | X, NEW);
		uint32_t second = 0;
		const char* name = "";
		switch(step)
		{
		case 0: second = m.slave->readLong(X); name = "no purge: the old value (the line it holds)"; break;
		case 1:
			m.slave->writeLong(PURGE | X, 0);
			second = m.slave->readLong(X);
			name = "after an associative purge of the line: the new value";
			break;
		case 2: second = m.slave->readLong(CACHE_THROUGH | X); name = "through the cache-through mirror: the new value"; break;
		case 3: second = m.slave->readLong(X); name = "control, the cache off (CE = 0): the new value"; break;
		}
		checkEq(second, step == 0 ? OLD : NEW, std::string("stale: ") + name);
	}
	// The other CPU's cache is its own: the master's cache holds X too and writes it through its cache; the slave's
	// line stays old, the master reads its own new value.
	Machine m;
	m.master->writeLong(CACHE_THROUGH | X, OLD);
	initCache(*m.master, CE);
	initCache(*m.slave, CE);
	(void)m.master->readLong(X);
	(void)m.slave->readLong(X);
	m.master->writeLong(X, NEW);
	checkEq(m.master->readLong(X), NEW, "two caches: the writer's line is written through (8.4.2)");
	checkEq(m.slave->readLong(X), OLD, "two caches: the other's line is not (no snoop, 8.5.2)");
	checkEq(m.slave->readLong(CACHE_THROUGH | X), NEW, "two caches: memory has the new value");
}

// 2. A miss fills the line with four longword reads, the missed longword last (8.4.1, p. 217).
void fillOrder()
{
	Machine m;
	initCache(*m.slave, CE);
	m.bus->longReads.clear();
	(void)m.slave->readWord(X + 6);	// the second longword of the line
	const std::vector<uint32_t> want = {X + 8, X + 12, X + 0, X + 4};
	check(m.bus->longReads == want, "fill: four longwords from the one after the missed one, the missed one last");
	m.bus->longReads.clear();
	(void)m.slave->readLong(X + 12);
	check(m.bus->longReads.empty(), "fill: a read of the same line afterwards is a hit");
}

// 3. OD: a data miss replaces nothing, a data hit is still read and written (CCR bit 2, p. 215).
void od()
{
	Machine m;
	m.master->writeLong(CACHE_THROUGH | X, OLD);
	initCache(*m.slave, CE | OD);
	checkEq(m.slave->readLong(X), OLD, "OD: the first read");
	m.master->writeLong(CACHE_THROUGH | X, NEW);
	checkEq(m.slave->readLong(X), NEW, "OD: the miss loaded no line, the second read is the new value");
	check(wayOf(*m.slave, X, CE | OD) < 0, "OD: no way holds X");
	// A line loaded before OD was set is still used: its hit gives the old value.
	Machine h;
	h.master->writeLong(CACHE_THROUGH | X, OLD);
	initCache(*h.slave, CE);
	(void)h.slave->readLong(X);
	setCcr(*h.slave, CE | OD);
	h.master->writeLong(CACHE_THROUGH | X, NEW);
	checkEq(h.slave->readLong(X), OLD, "OD: a line already held still hits");
	// The control: ID set instead of OD leaves data replacement on, the old value.
	Machine c;
	c.master->writeLong(CACHE_THROUGH | X, OLD);
	initCache(*c.slave, CE | ID);
	(void)c.slave->readLong(X);
	c.master->writeLong(CACHE_THROUGH | X, NEW);
	checkEq(c.slave->readLong(X), OLD, "OD control: ID instead of OD, the data line is loaded");
}

// 4. TW: ways 0 and 1 are 2 KB of RAM at H'C0000000-H'C00007FF, ways 3 then 2 are the cache (8.5.4, p. 228).
void tw()
{
	Machine m;
	initCache(*m.slave, CE | TW);
	// Fill the RAM's two ways with a pattern through the data array.
	for(uint32_t a = 0; a < 2 * WAY_STRIDE; a += 4) m.slave->writeLong(DATA_ARRAY | a, 0xA5000000 | a);
	// Three lines of the same entry: the first two go to ways 3 and 2, the third replaces the older (way 3).
	const uint32_t a0 = X, a1 = X + WAY_STRIDE, a2 = X + 2 * WAY_STRIDE;
	for(uint32_t k = 0; k < 3; ++k) m.bus->writeLong(X + k * WAY_STRIDE, 0x30000000 + k);
	checkEq(m.slave->readLong(a0), 0x30000000, "TW: line 0 read");
	checkEq(static_cast<uint32_t>(wayOf(*m.slave, a0, CE | TW)), 3, "TW: the first line goes to way 3");
	checkEq(m.slave->readLong(a1), 0x30000001, "TW: line 1 read");
	checkEq(static_cast<uint32_t>(wayOf(*m.slave, a1, CE | TW)), 2, "TW: the second line goes to way 2");
	checkEq(m.slave->readLong(a2), 0x30000002, "TW: line 2 read");
	checkEq(static_cast<uint32_t>(wayOf(*m.slave, a2, CE | TW)), 3, "TW: the third line replaces way 3, the older");
	check(wayOf(*m.slave, a0, CE | TW) < 0, "TW: the first line is gone");
	bool ramKept = true;
	for(uint32_t a = 0; a < 2 * WAY_STRIDE; a += 4)
		if(m.slave->readLong(DATA_ARRAY | a) != (0xA5000000 | a)) ramKept = false;
	check(ramKept, "TW: the 2 KB of RAM (ways 0 and 1) are untouched by the fills");
	// The data array maps way 3's line where 8.4.8 says: H'C0000C00 + entry << 4.
	checkEq(m.slave->readLong(DATA_ARRAY | (3 * WAY_STRIDE) | (X & 0x3F0)), 0x30000002, "TW: way 3's line in the data array");
	// The control: four-way mode, the same three lines take ways 3, 2 and 1 and line 0 stays.
	Machine c;
	initCache(*c.slave, CE);
	for(uint32_t k = 0; k < 3; ++k) c.bus->writeLong(X + k * WAY_STRIDE, 0x30000000 + k);
	(void)c.slave->readLong(a0); (void)c.slave->readLong(a1); (void)c.slave->readLong(a2);
	checkEq(static_cast<uint32_t>(wayOf(*c.slave, a2, CE)), 1, "TW control: four-way mode puts the third line in way 1");
	checkEq(static_cast<uint32_t>(wayOf(*c.slave, a0, CE)), 3, "TW control: the first line stays in way 3");
}

// 5. The pseudo-LRU (tables 8.3 and 8.4, p. 223): after a purge the ways fill 3, 2, 1, 0; then the oldest goes.
void lru()
{
	Machine m;
	initCache(*m.slave, CE);
	uint32_t a[6];
	for(uint32_t k = 0; k < 6; ++k) a[k] = X + k * WAY_STRIDE;
	for(uint32_t k = 0; k < 4; ++k) (void)m.slave->readLong(a[k]);
	for(uint32_t k = 0; k < 4; ++k)
		checkEq(static_cast<uint32_t>(wayOf(*m.slave, a[k], CE)), 3 - k, "LRU: line " + std::to_string(k) + " in way " + std::to_string(3 - k));
	// Every way used once: the LRU bits read through the address array show the order (table 8.3): after 3, 2, 1, 0
	// bits 5-3 are 0 (way 0 last), bit 2 0 and bit 1 0 (way 1 after 2 and 3), bit 0 0 (way 2 after 3).
	checkEq((addressArray(*m.slave, X, 0, CE) >> AA_LRU_SHIFT) & AA_LRU_MASK, 0x00, "LRU: the bits after 3, 2, 1, 0");
	(void)m.slave->readLong(a[4]);	// the oldest is way 3
	checkEq(static_cast<uint32_t>(wayOf(*m.slave, a[4], CE)), 3, "LRU: the fifth line replaces way 3");
	(void)m.slave->readLong(a[1]);	// a hit in way 2: now the oldest is way 1
	(void)m.slave->readLong(a[5]);
	checkEq(static_cast<uint32_t>(wayOf(*m.slave, a[5], CE)), 1, "LRU: after a hit in way 2, way 1 goes");
	// A write hit updates the LRU as a read hit does (8.4.5): the order is now 1, 2, 3, 0 from the newest, so way 0
	// would go; writing way 0's line leaves way 3 the oldest.
	m.slave->writeLong(a[3], 0);
	(void)m.slave->readLong(X + 6 * WAY_STRIDE);
	checkEq(static_cast<uint32_t>(wayOf(*m.slave, X + 6 * WAY_STRIDE, CE)), 3, "LRU: a write hit counts as a use");
}

// 6. Write-through and the cache-through write (8.4.2, p. 219; 8.4.3, p. 220).
void writes()
{
	Machine m;
	m.master->writeLong(CACHE_THROUGH | X, OLD);
	initCache(*m.slave, CE);
	(void)m.slave->readLong(X);
	m.slave->writeWord(X + 2, 0x3333);
	checkEq(m.slave->readLong(CACHE_THROUGH | X), 0x11113333, "write: memory is written (write-through)");
	checkEq(m.slave->readLong(X), 0x11113333, "write: the line is written");
	m.slave->writeLong(CACHE_THROUGH | X, NEW);
	checkEq(m.slave->readLong(X), 0x11113333, "write: a cache-through write leaves the line as it was");
	// A write that misses loads no line.
	m.slave->writeLong(X + LINE, OLD);
	m.master->writeLong(CACHE_THROUGH | (X + LINE), NEW);
	checkEq(m.slave->readLong(X + LINE), NEW, "write: a write miss allocates no line");
}

// 7. TAS.B reads memory, not the line, and its write writes the line that holds the address (8.4.4, p. 221).
void tas()
{
	Machine m;
	m.master->writeLong(CACHE_THROUGH | X, 0x01000000);
	initCache(*m.slave, CE);
	(void)m.slave->readLong(X);	// the line holds 01
	m.master->writeByte(CACHE_THROUGH | X, 0x00);	// memory 00
	m.bus->put16(CODE, tasb(1));
	m.bus->put16(CODE + 2, NOP);
	m.slave->r[1] = static_cast<int32_t>(X);
	m.slave->pc = CODE;
	m.slave->step();
	check((m.slave->sr & T_BIT) != 0, "TAS: T set, the read saw memory's 00, not the line's 01");
	checkEq(m.slave->readByte(X), 0x80, "TAS: the write wrote the line");
	checkEq(m.slave->readByte(CACHE_THROUGH | X), 0x80, "TAS: and memory");
}

// 8. The address array (8.4.9, pp. 225-226) and the data array's map (8.4.8, p. 224).
void arrays()
{
	Machine m;
	initCache(*m.slave, CE);
	m.bus->writeLong(X, NEW);
	(void)m.slave->readLong(X);	// way 3 after the purge
	const uint32_t v = addressArray(*m.slave, X, 3, CE);
	checkEq(v & AA_TAG_MASK, X & AA_TAG_MASK, "address array: the tag");
	check((v & AA_VALID) != 0, "address array: the valid bit");
	checkEq(m.slave->readLong(DATA_ARRAY | (3 * WAY_STRIDE) | (X & 0x3F0)), NEW, "data array: way 3's line");
	// Writing the valid bit off through the address array (way 3) drops the line: the next read misses.
	setCcr(*m.slave, static_cast<uint8_t>(CE | (3 << WAY_SHIFT)));
	m.slave->writeLong(ADDRESS_ARRAY | (X & AA_TAG_MASK) | (X & 0x3F0), 0);
	setCcr(*m.slave, CE);
	m.bus->writeLong(X, OLD);
	checkEq(m.slave->readLong(X), OLD, "address array: a write with V = 0 invalidates the line");
	// And writing a valid tag makes the data array's contents a hit.
	m.slave->writeLong(DATA_ARRAY | (1 * WAY_STRIDE) | ((X + LINE) & 0x3F0), 0x44444444);
	setCcr(*m.slave, static_cast<uint8_t>(CE | (1 << WAY_SHIFT)));
	m.slave->writeLong(ADDRESS_ARRAY | ((X + LINE) & AA_TAG_MASK) | ((X + LINE) & 0x3F0) | AA_VALID_ADDR, 0);
	setCcr(*m.slave, CE);
	checkEq(m.slave->readLong(X + LINE), 0x44444444, "address array: a written valid tag hits the data array's line");
	// CP clears the valid bits.
	setCcr(*m.slave, CP | CE);
	checkEq(m.slave->readByte(CCR), CE, "CCR: CP reads 0");
	check((addressArray(*m.slave, X + LINE, 1, CE) & AA_VALID) == 0, "CP: the valid bit cleared");
}

// The address array's LRU bits and the way a write goes to (8.4.9, p. 225; table 8.3, p. 223; #119).
void arrayWays()
{
	Machine m;
	initCache(*m.slave, CE);
	const uint32_t a0 = X;
	const uint32_t a1 = X + WAY_STRIDE;
	(void)m.slave->readLong(a0);	// way 3 after a purge: table 8.3's row for way 3 sets bits 3, 1 and 0
	checkEq((addressArray(*m.slave, X, 3, CE) >> AA_LRU_SHIFT) & AA_LRU_MASK, 0x0B, "address array: the LRU after way 3");
	(void)m.slave->readLong(a1);	// way 2: sets bits 4 and 2, clears bit 0, keeps 5, 3 and 1
	checkEq((addressArray(*m.slave, X, 3, CE) >> AA_LRU_SHIFT) & AA_LRU_MASK, 0x1E, "address array: the LRU after way 2");
	// W1-W0 pick the way: each of the two filled ways gives its own tag, the other two no valid line.
	checkEq(addressArray(*m.slave, X, 3, CE) & (AA_TAG_MASK | AA_VALID), (a0 & AA_TAG_MASK) | AA_VALID, "address array: way 3's tag");
	checkEq(addressArray(*m.slave, X, 2, CE) & (AA_TAG_MASK | AA_VALID), (a1 & AA_TAG_MASK) | AA_VALID, "address array: way 2's tag");
	check((addressArray(*m.slave, X, 1, CE) & AA_VALID) == 0, "address array: way 1 empty");
	check((addressArray(*m.slave, X, 0, CE) & AA_VALID) == 0, "address array: way 0 empty");
	// A write goes into the way W1-W0 select, although way 3 already holds the tag (figure 8.11: nothing is compared);
	// the tag and V come from the address, the LRU bits from the data's D9-D4.
	constexpr uint32_t LRU_WRITTEN = 0x15;
	setCcr(*m.slave, static_cast<uint8_t>(CE | (1 << WAY_SHIFT)));
	m.slave->writeLong(ADDRESS_ARRAY | (a0 & AA_TAG_MASK) | (a0 & 0x3F0) | AA_VALID_ADDR, LRU_WRITTEN << AA_LRU_SHIFT);
	setCcr(*m.slave, CE);
	checkEq(addressArray(*m.slave, X, 1, CE), (a0 & AA_TAG_MASK) | (LRU_WRITTEN << AA_LRU_SHIFT) | AA_VALID,
		"address array: way 1 written with tag, V and LRU");
	checkEq(addressArray(*m.slave, X, 3, CE) & (AA_TAG_MASK | AA_VALID), (a0 & AA_TAG_MASK) | AA_VALID, "address array: way 3 left as it was");
	// A2 clear: the tag is written and the entry is invalid.
	setCcr(*m.slave, static_cast<uint8_t>(CE | (2 << WAY_SHIFT)));
	m.slave->writeLong(ADDRESS_ARRAY | (a0 & AA_TAG_MASK) | (a0 & 0x3F0), 0);
	setCcr(*m.slave, CE);
	checkEq(addressArray(*m.slave, X, 2, CE), a0 & AA_TAG_MASK, "address array: V = 0 written, LRU 0");
}

// 9. A CCR write isn't in effect for the next instruction's load, either way (the console, sh2_cache 0.2.0, cheviman/saturn-fullset#242).
uint32_t ccrCase(uint8_t from, uint8_t to, uint32_t nops, bool readBack, bool* lineLoaded)
{
	Machine m;
	m.master->writeLong(CACHE_THROUGH | X, OLD);
	initCache(*m.slave, CE);
	(void)m.slave->readLong(X);	// the line holds the old value
	m.master->writeLong(CACHE_THROUGH | X, NEW);
	if(from != CE)
	{
		setCcr(*m.slave, CP);	// no line, then the cache off
		setCcr(*m.slave, from);
	}
	uint32_t pc = CODE;
	m.bus->put16(pc, movbStore(0, 1)); pc += 2;	// MOV.B R0,@R1: the CCR write
	for(uint32_t k = 0; k < nops; ++k) { m.bus->put16(pc, NOP); pc += 2; }
	if(readBack) { m.bus->put16(pc, movbLoad(1, 4)); pc += 2; }	// MOV.B @R1,R4
	m.bus->put16(pc, movlLoad(2, 3)); pc += 2;	// MOV.L @R2,R3: the load
	m.bus->put16(pc, NOP); pc += 2;
	m.bus->put16(pc, NOP);
	m.slave->r[0] = to;
	m.slave->r[1] = static_cast<int32_t>(CCR);
	m.slave->r[2] = static_cast<int32_t>(X);
	m.slave->pc = CODE;
	const uint32_t steps = 1 + nops + (readBack ? 1 : 0) + 1 + 2;
	for(uint32_t k = 0; k < steps; ++k) m.slave->step();
	if(lineLoaded) *lineLoaded = wayOf(*m.slave, X, CE) >= 0;
	return static_cast<uint32_t>(m.slave->r[3]);
}

void ccrLanding()
{
	checkEq(ccrCase(CE, 0, 0, false, nullptr), OLD, "CCR: CE cleared, the next instruction's load still hits (OFF_NEXT)");
	checkEq(ccrCase(CE, 0, NOPS_MEASURED, false, nullptr), NEW, "CCR: CE cleared, after 8 NOPs the load reaches memory (OFF_NOPS)");
	checkEq(ccrCase(CE, 0, 0, true, nullptr), NEW, "CCR: CE cleared, after a read-back the load reaches memory (OFF_READ)");
	bool loaded = true;
	checkEq(ccrCase(0, CE, 0, false, &loaded), NEW, "CCR: CE set, the next instruction's load reads memory (ON_NEXT)");
	check(!loaded, "CCR: CE set, the next instruction's load leaves no line (ON_NEXT)");
	// The control of the case above: two instructions after the write that set CE the load uses the cache (sh2_cache
	// 0.1.0's first reads after cpu_cache_purge loaded the line).
	loaded = false;
	(void)ccrCase(0, CE, 1, false, &loaded);
	check(loaded, "CCR: CE set, a load two instructions later loads the line");
}


// 10. Which way the address array gives after a write of W1-W0 (the console, ccr_way 0.1.0, 04-12-2026, #154): a tag of
// its own in each way of X's entry, way CCR_WAY_PREV selected and read back, CCR_WAY_NEW written, STEPS NOPs (or a
// read-back) and the entry read, the write at 4n or 4n+2 (PAD), the code run through the cache-through partition or
// from the cache (run once before, so every fetch of the measured run is a hit). It returns the way the read's tag
// came from, or -1.
constexpr uint32_t CCR_WAY_PREV = 1;
constexpr uint32_t CCR_WAY_NEW = 2;
constexpr uint32_t CCR_WAY_TAG_BASE = 0x05000000;	// ccr_way's: A-bus CS0, which nothing here reads
constexpr uint32_t CCR_WAY_NOPS = 16;			// ccr_way's control, the new way on the console
int ccrWay(bool cached, bool pad, uint32_t nops, bool readBack)
{
	Machine m;
	saturn::Sh2& cpu = *m.slave;
	initCache(cpu, CE);
	const uint32_t base = cached ? (CODE & ~CACHE_THROUGH) : CODE;
	uint32_t pc = base;
	if(pad) { m.bus->put16(pc, NOP); pc += 2; }
	m.bus->put16(pc, movbStore(0, 1)); pc += 2;	// MOV.B R0,@R1: W1-W0
	for(uint32_t k = 0; k < nops; ++k) { m.bus->put16(pc, NOP); pc += 2; }
	if(readBack) { m.bus->put16(pc, movbLoad(1, 4)); pc += 2; }
	m.bus->put16(pc, movlLoad(2, 3)); pc += 2;	// MOV.L @R2,R3: the address array
	const uint32_t steps = (pad ? 1 : 0) + 1 + nops + (readBack ? 1 : 0) + 1;
	const uint32_t entry = ADDRESS_ARRAY | (X & 0x3F0);
	for(uint32_t run = 0; run < (cached ? 2u : 1u); ++run)
	{
		for(uint32_t w = 0; w < 4; ++w)
		{
			setCcr(cpu, static_cast<uint8_t>(CE | (w << WAY_SHIFT)));
			cpu.writeLong(entry | (CCR_WAY_TAG_BASE + (w + 1) * WAY_STRIDE) | AA_VALID_ADDR, 0);
		}
		setCcr(cpu, static_cast<uint8_t>(CE | (CCR_WAY_PREV << WAY_SHIFT)));
		cpu.r[0] = static_cast<int32_t>(CE | (CCR_WAY_NEW << WAY_SHIFT));
		cpu.r[1] = static_cast<int32_t>(CCR);
		cpu.r[2] = static_cast<int32_t>(entry);
		cpu.r[3] = 0;
		cpu.pc = base;
		for(uint32_t k = 0; k < steps; ++k) cpu.step();
	}
	const uint32_t v = static_cast<uint32_t>(cpu.r[3]);
	if(!(v & AA_VALID)) return -1;
	const uint32_t n = ((v & AA_TAG_MASK) - CCR_WAY_TAG_BASE) / WAY_STRIDE;
	return (n >= 1 && n <= 4) ? static_cast<int>(n - 1) : -1;
}

void ccrWays()
{
	struct Case { const char* name; bool pad; uint32_t nops; bool readBack; int through; int cached; };
	// The console's table (#154): through, the new way from the first longword fetched after the write's; cached,
	// from the second.
	const int P = static_cast<int>(CCR_WAY_PREV);
	const int N = static_cast<int>(CCR_WAY_NEW);
	const Case cases[] = {
		{"next 4n", false, 0, false, P, P},
		{"next 4n+2", true, 0, false, N, P},
		{"1 nop 4n", false, 1, false, N, P},
		{"1 nop 4n+2", true, 1, false, N, P},
		{"2 nop 4n", false, 2, false, N, P},
		{"2 nop 4n+2", true, 2, false, N, N},
		{"readback (control)", false, 0, true, N, N},
		{"16 nops (control)", false, CCR_WAY_NOPS, false, N, N},
	};
	for(const Case& c : cases)
	{
		checkEq(static_cast<uint32_t>(ccrWay(false, c.pad, c.nops, c.readBack)), static_cast<uint32_t>(c.through),
			std::string("CCR way, through: ") + c.name);
		checkEq(static_cast<uint32_t>(ccrWay(true, c.pad, c.nops, c.readBack)), static_cast<uint32_t>(c.cached),
			std::string("CCR way, cached: ") + c.name);
	}
}
}

int main()
{
	staleRead();
	fillOrder();
	od();
	tw();
	lru();
	writes();
	tas();
	arrays();
	arrayWays();
	ccrLanding();
	ccrWays();
	std::printf("sh2_cache: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
