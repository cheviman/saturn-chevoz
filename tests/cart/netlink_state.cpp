/**
 *    Name:         netlink_state.cpp
 *    Description:  The NetLink's part of the save state (#355), on the whole machine: the modem driven through its
 *                  UART, its line a script here. States taken in every mode, with bytes queued both ways and at the
 *                  carrier's loss, and while a call rings and is answered, all load and go on as without saving. An incoming
 *                  call (#364): RING 2 s of every 6, RI in the burst, S1 and its clearing, ATA, S0, AT&D2 with DTR off,
 *                  a caller that gives up and a character that aborts the answer. Every every value the code can't have saved is
 *                  refused with the machine left as it was; a state of bytes out of order no longer keeps run() from
 *                  ending, and a clock left far behind is not caught up a byte time at a step. No Sega code or disc:
 *                  the BIOS is a loop written here and the disc is zeros.
 *                  The control is the netlink.cpp before the checks: the bytes out of order load, and the next frame
 *                  never ends (ctest's timeout).
 *    Usage:        test_cart_netlink_state DIR
 *    Version:      0.2.0
 *    Created:      27-12-2026
 *    Modified:     31-12-2026 (0.2.0: #364, the incoming call), 27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"
#include "machine/state_io.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace
{
	using namespace saturn;
	using namespace saturn::machine;

	// The boot ROM: BRA to itself past the vectors (SH7604 manual, tables 4.4 and 2.12-2.16).
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100, RESET_SP = 0x06100000;
	constexpr uint16_t BRA_SELF = 0xAFFE, NOP = 0x0009;
	constexpr size_t DISC_SECTORS = 300;
	// The UART's registers (netlink.h) and the SMPC's COMREG and SF.
	constexpr uint32_t UART = 0x25895001, SMPC_COMREG = 0x2010001F, SMPC_SF = 0x20100063;
	constexpr int DATA = 0, IER = 1, FCR = 2, LCR = 3, MCR = 4, LSR = 5, MSR = 6;
	constexpr int64_t FAR = std::numeric_limits<int64_t>::max() / 8;

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
		std::fflush(stdout);
	}

	// The far end: what it has to send, a receive's worth a chunk, what it got, and whether it has gone.
	struct Line
	{
		std::deque<std::string> incoming;
		std::string sent, heard;   // heard: what the UART's receiver gave the program
		bool gone = false;
		bool calling = false;      // someone is calling
		int answers = 0;           // calls taken
		int looks = 0;
	} line;

	void wire(NetLink& modem)
	{
		modem.lineDial = [] { return true; };
		modem.lineSend = [](uint8_t byte) { line.sent += static_cast<char>(byte); };
		modem.lineReceive = [](std::string& bytes)
		{
			line.looks++;
			if(line.incoming.empty()) return !line.gone;
			bytes += line.incoming.front();
			line.incoming.pop_front();
			return true;
		};
		modem.lineHangUp = [] {};
		modem.lineRinging = [] { return line.calling; };
		modem.lineAnswer = []
		{
			if(line.calling) line.answers++;
			return line.calling;
		};
	}

	void uart(int reg, int value) { bus.writeByte(UART + 4 * reg, static_cast<uint8_t>(value)); }
	uint8_t uart(int reg) { return bus.readByte(UART + 4 * reg); }
	void smpc(int command)
	{
		bus.writeByte(SMPC_SF, 1);
		bus.writeByte(SMPC_COMREG, static_cast<uint8_t>(command));
	}

	bool saving = false;       // a state saved and loaded after every frame
	int framesSaved = 0;
	std::function<void()> seen; // at each state saved

	void frames(int n)
	{
		for(int i = 0; i < n; i++)
		{
			runFrame();
			if(!saving) continue;
			const std::vector<uint8_t> state = saveState();
			try { loadState(state); }
			catch(const StateError& e) { check(false, std::string("a state the machine saved is refused: ") + e.what()); std::exit(1); }
			if(saveState() != state) { check(false, "a loaded state saves differently"); std::exit(1); }
			framesSaved++;
			seen();
		}
	}

	void send(const std::string& text)
	{
		for(size_t i = 0; i < text.size(); i++)
		{
			while(!(uart(LSR) & 0x20)) frames(1);
			uart(DATA, static_cast<uint8_t>(text[i]));
		}
	}

	void drain() { while(uart(LSR) & 0x01) line.heard += static_cast<char>(uart(DATA)); }
	// The bytes read as they come, a FIFO a turn: `turns` turns of one frame.
	void listen(int turns) { for(int i = 0; i < turns; i++) { frames(1); drain(); } }

	// Time that passes with no state saved: the ringing's gaps are seconds, and a save and a load a frame of each
	// would make the test minutes longer.
	void idle(int turns)
	{
		const bool was = saving;
		saving = false;
		listen(turns);
		saving = was;
	}

	// How often `text` came since the program had heard `from` bytes.
	int heard(const std::string& text, size_t from)
	{
		int n = 0;
		for(size_t at = line.heard.find(text, from); at != std::string::npos; at = line.heard.find(text, at + 1)) n++;
		return n;
	}

	bool ri() { return (uart(MSR) & 0x40) != 0; }
	bool carrier() { return (uart(MSR) & 0x80) != 0; }
	// AT&D2's hang up: DTR low past S25, then high again.
	void hangUpByDtr() { uart(MCR, 0x0A); listen(10); uart(MCR, 0x0B); listen(2); }

	void divisor(int value, int lcr)
	{
		uart(LCR, 0x80);
		uart(DATA, value & 0xFF);
		uart(IER, value >> 8);
		uart(LCR, lcr);
	}

	std::string bytes(size_t n)
	{
		std::string s(n, '\0');
		for(size_t i = 0; i < n; i++) s[i] = static_cast<char>(i * 7 + 3);
		return s;
	}
}

namespace saturn
{
// NetLink's friend: what needs its members.
struct NetLinkFields
{
	static NetLink& modem() { return *machine::cart->netlink; }
	static bool states[5], rang, queued[3], lost, escape, dtr, timeout, sending, commandHalf;

	static void note()
	{
		const NetLink& m = modem();
		states[m.mode] = true;
		rang |= m.ringEdgeAt >= 0;
		queued[0] |= !m.toDte.empty();
		queued[1] |= !m.toPeer.empty();
		queued[2] |= !m.fromPeer.empty();
		lost |= m.lostAt >= 0;
		escape |= m.escapeAt >= 0;
		dtr |= m.dtrDropAt >= 0;
		timeout |= m.rxTimeoutAt >= 0;
		sending |= m.txEnd >= 0;
		commandHalf |= !m.commandLine.empty();
	}

	// Every mode, each step run with a save and a load after each frame and then again from its start without any.
	static std::vector<uint8_t> script()
	{
		std::vector<uint8_t> rich;
		const auto step = [](const char* what, const std::function<void()>& act)
		{
			const std::vector<uint8_t> before = machine::saveState();
			const Line lineBefore = line;
			const uint32_t rate = modem().lineRate, lag = modem().lagMs;
			saving = true;
			act();
			saving = false;
			const std::vector<uint8_t> with = machine::saveState();
			const Line lineWith = line;
			machine::loadState(before);
			line = lineBefore;
			modem().lineRate = rate;
			modem().lagMs = lag;
			act();
			check(machine::saveState() == with && line.sent == lineWith.sent && line.heard == lineWith.heard,
				std::string(what) + ": goes on the same with a save and a load after every frame");
		};

		step("powered off", [] { frames(2); });
		step("powered on, half a command line", [] {
			smpc(0x0A);
			divisor(1, 3);
			uart(FCR, 7); uart(MCR, 0x0B); uart(IER, 0x0F);
			send("AT");
			listen(2);
		});
		step("commands with every byte value", [] {
			send("E0\r");
			listen(1);
			send("ATX200&D200&K200W200S12=255S25=255S200=255\r");
			listen(1);
			send("AT&FE0" + std::string(240, ' ') + "\r");
			listen(2);
		});
		step("dialling with 1 s of lag", [] {
			modem().lagMs = 1000;
			send("ATDT5551234\r");
			listen(10);
		});
		step("carrier", [] { listen(120); });
		step("bytes queued both ways at 300 bit/s, RTS low", [] {
			modem().lineRate = 300;
			line.incoming = { bytes(4096), bytes(4096), bytes(1000) };
			uart(MCR, 0x09);
			send(bytes(200));
			frames(100);
		});
		rich = machine::saveState();
		step("RTS back, the lag shrunk under the queued bytes", [] {
			uart(MCR, 0x0B);
			modem().lagMs = 0;
			send(bytes(20));
			listen(70);
		});
		step("the slowest character the UART has", [] {
			modem().lineRate = 28800;
			divisor(0xFFFF, 0x0F);
			for(int i = 0; i < 20; i++) uart(DATA, 'x');
			listen(5);
			uart(FCR, 7);
			divisor(1, 3);
			listen(30);
		});
		step("+++", [] {
			listen(70);
			send("+++");
			listen(5);
			listen(70);
		});
		step("command mode with bytes waiting", [] { line.incoming = { bytes(100) }; listen(10); });
		step("ATO", [] { send("ATO\r"); listen(10); });
		step("DTR dropped and raised again", [] { uart(MCR, 0x0A); listen(5); uart(MCR, 0x0B); listen(2); });
		step("the carrier lost with bytes queued", [] {
			modem().lagMs = 500;
			send("ATDT1\r");
			listen(70);
			line.incoming = { bytes(300) };
			send("bye");
			frames(2);
			line.gone = true;
			listen(80);
		});
		step("the carrier lost in command mode", [] {
			line.gone = false;
			modem().lagMs = 0;
			send("ATDT1\r");
			listen(5);
			listen(70);
			send("+++");
			listen(70);
			line.incoming = { bytes(50) };
			listen(2);
			line.gone = true;
			listen(5);
		});
		step("loopback", [] { uart(MCR, 0x1B); send(bytes(10)); frames(3); drain(); uart(MCR, 0x0B); uart(MSR); });
		step("10 s of lag at 300 bit/s, the dial aborted", [] {
			line.gone = false;
			modem().lagMs = 10000;
			modem().lineRate = 300;
			send("ATDT1\r");
			listen(3);
			send("x");
			listen(3);
		});
		// An incoming call (#364). The frames are NTSC's 59.94 a second; the modem looks every 100 ms.
		step("a call rings, 2 s of every 6", [] {
			modem().lagMs = 0;
			modem().lineRate = 28800;
			listen(5);
			const size_t from = line.heard.size();
			line.calling = true;
			listen(10);
			check(heard("RING", from) == 1 && ri(), "RING as the call comes, RI in the burst");
			idle(105);
			listen(15);
			check(heard("RING", from) == 1 && !ri(), "2 s on, RI falls");
			idle(215);
			check(heard("RING", from) == 1, "no second RING before 6 s");
			listen(25);
			check(heard("RING", from) == 2 && ri(), "the second RING at 6 s");
			send("ATS1?\r");
			listen(3);
			check(heard("002", from) == 1, "S1 counts the rings");
		});
		step("the caller gives up", [] {
			const size_t from = line.heard.size();
			line.calling = false;
			listen(10);
			check(!ri(), "nobody calling, RI falls");
			idle(600);
			send("ATS1?\r");
			listen(3);
			check(heard("RING", from) == 0 && heard("000", from) == 1, "no more RING, and S1 is cleared after 8 s");
		});
		step("answered with ATA, 200 ms of lag", [] {
			modem().lagMs = 200;
			const size_t from = line.heard.size();
			const int answers = line.answers;
			line.calling = true;
			listen(10);
			send("ATA\r");
			listen(40);
			check(heard("CONNECT", from) == 1 && line.answers == answers + 1 && carrier() && !ri(),
				"ATA takes the call: CONNECT, DCD and no RI");
			line.calling = false;
			hangUpByDtr();
			check(!carrier(), "the call is hung up");
		});
		step("S0 answers at the second ring", [] {
			modem().lagMs = 0;
			idle(600);
			const size_t from = line.heard.size();
			const int answers = line.answers;
			// 4800 for this step: at the second ring RING and CONNECT come together, 26 bytes, and at 115200 they all
			// arrive within one frame, past the 16 of the FIFO this test empties once a frame.
			divisor(24, 3);
			send("ATS0=2\r");
			line.calling = true;
			listen(10);
			check(heard("RING", from) == 1 && line.answers == answers, "S0=2: the first ring is not answered");
			idle(345);
			listen(25);
			check(heard("RING", from) == 2, "the second RING comes");
			check(heard("CONNECT", from) == 1, "the second is answered with no ATA: CONNECT");
			check(line.answers == answers + 1, "the call is taken once");
			line.calling = false;
			hangUpByDtr();
			divisor(1, 3);
		});
		step("AT&D2 with DTR off: S0 doesn't answer", [] {
			idle(600);
			const size_t from = line.heard.size();
			const int answers = line.answers;
			uart(MCR, 0x0A);
			line.calling = true;
			listen(10);
			idle(370);
			check(heard("RING", from) == 2 && line.answers == answers, "two rings with DTR off, no answer");
			uart(MCR, 0x0B);
			idle(340);
			listen(25);
			check(heard("RING", from) == 3 && line.answers == answers + 1, "with DTR on again, the next ring is answered");
			line.calling = false;
			hangUpByDtr();
		});
		step("the caller gone before the carrier", [] {
			modem().lagMs = 500;
			send("ATS0=0\r");
			const size_t from = line.heard.size();
			const int answers = line.answers;
			line.calling = true;
			listen(10);
			send("ATA\r");
			listen(10);
			line.calling = false;
			listen(70);
			check(heard("NO CARRIER", from) == 1 && line.answers == answers && !carrier(), "NO CARRIER, no call taken");
		});
		step("a character aborts the answer", [] {
			const size_t from = line.heard.size();
			const int answers = line.answers;
			line.calling = true;
			listen(10);
			send("ATA\r");
			listen(10);
			send("x");
			listen(10);
			check(heard("NO CARRIER", from) == 1 && line.answers == answers, "NO CARRIER, the call not taken");
			line.calling = false;
			listen(10);
		});
		step("powered off while it rings", [] {
			modem().lagMs = 0;
			line.calling = true;
			listen(10);
			smpc(0x0B);
			frames(2);
			line.calling = false;
		});
		step("powered off again", [] { smpc(0x0B); frames(2); });

		check(states[0] && states[1] && states[2] && states[3] && states[4] && rang && queued[0] && queued[1] && queued[2] && lost && escape && dtr
			&& timeout && sending && commandHalf, "the states saved covered every mode, queue and timer");
		check(line.heard.find("NO CARRIER") != std::string::npos && line.heard.find("CONNECT") != std::string::npos,
			"the program was given CONNECT and NO CARRIER");
		std::printf("%d states saved and loaded\n", framesSaved);
		return rich;
	}

	// A value the code can't have saved: refused, naming `field`, the machine as it was.
	static void refused(const std::vector<uint8_t>& rich, const std::string& what, const std::string& field,
		const std::function<void(NetLink&)>& corrupt)
	{
		machine::loadState(rich);
		corrupt(modem());
		const std::vector<uint8_t> bad = machine::saveState();
		machine::loadState(rich);
		const std::vector<uint8_t> before = machine::saveState();
		if(bad == before) { check(false, what + ": the corrupted state is the good one"); return; }
		try
		{
			machine::loadState(bad);
			check(false, what + ": accepted");
			// The control's: what the accepted state does to the next frame.
			frames(1);
			machine::loadState(rich);
		}
		catch(const StateError& e)
		{
			check(std::string(e.what()).find("state's " + field + " is") != std::string::npos && machine::saveState() == before,
				what + ": refused (" + e.what() + "), the machine as it was");
		}
	}

	// lostAt due, bytes waiting whose last one is past while an earlier one is far ahead.
	static void outOfOrder(NetLink& m)
	{
		m.mode = NetLink::ONLINE;
		m.lostAt = m.clockAt;
		m.fromPeer = { { m.clockAt + 1000000, 'a' }, { m.clockAt > 0 ? m.clockAt - 1 : 0, 'b' } };
	}

	static void refusals(const std::vector<uint8_t>& rich)
	{
		refused(rich, "bytes from the line out of order, the carrier's loss due", "modem's bytes from the line", outOfOrder);

#define BAD(field, what, ...) refused(rich, what, field, [](NetLink& m) { __VA_ARGS__; })
		BAD("modem's IER", "IER", m.ier = 0x10);
		BAD("modem's FCR", "FCR's other bits", m.fcr = 0x21);
		BAD("modem's FCR", "FCR's trigger with the FIFOs off", m.fcr = 0x40);
		BAD("modem's MCR", "MCR", m.mcr = 0x20);
		BAD("modem's receive FIFO", "17 bytes received", m.rxFifo.assign(17, 0));
		BAD("modem's send FIFO", "17 bytes to send", m.txFifo.assign(17, 0));
		BAD("modem's receive FIFO", "2 bytes received, no FIFO", m.fcr = 0; m.txFifo.clear(); m.rxFifo.assign(2, 0));
		BAD("modem's send FIFO", "2 bytes to send, no FIFO", m.fcr = 0; m.rxFifo.clear(); m.txFifo.assign(2, 0));
		BAD("modem's mode", "mode", m.mode = 5);
		BAD("modem's ATE", "ATE", m.echo = 2);
		BAD("modem's ATV", "ATV", m.verbose = 2);
		BAD("modem's ATQ", "ATQ", m.quiet = 2);
		BAD("modem's AT&C", "AT&C", m.dcdMode = 2);
		BAD("modem's command line", "a command line of 256", m.commandLine.assign(256, 'A'));
		BAD("modem's last command", "a last command of 254", m.lastCommand.assign(254, 'E'));
		BAD("modem's escape count", "escape count", m.escapeCount = 4);
		BAD("modem's clock rate", "clock rate over the console's", m.clockRate = 28636401);
		BAD("modem's clock rate", "clock rate 0, powered", m.clockRate = 0);
		BAD("modem's clock", "clock negative", m.clockAt = -1);
		BAD("modem's clock", "clock at the end of its type", m.clockAt = std::numeric_limits<int64_t>::max());
#define TIMER(field, member) \
		BAD(field, #member " before the clock", m.member = m.clockAt - 1); \
		BAD(field, #member " below -1", m.member = -2); \
		BAD(field, #member " too far", m.member = m.clockAt + FAR)
		TIMER("modem's send time", txEnd);
		TIMER("modem's receive time", rxEnd);
		TIMER("modem's time-out", rxTimeoutAt);
		TIMER("modem's dial time", dialAt);
		TIMER("modem's line look", pollAt);
		TIMER("modem's escape time", escapeAt);
		TIMER("modem's DTR time", dtrDropAt);
		TIMER("modem's carrier loss", lostAt);
		TIMER("modem's look for a caller", callerLookAt);
		TIMER("modem's ringing", ringEdgeAt);
		TIMER("modem's ring count", ringCountAt);
		BAD("modem's look for a caller", "powered, not looking", m.callerLookAt = -1);
		BAD("modem's ring signal", "in a burst with no ringing", m.ringOn = true; m.ringEdgeAt = -1);
#define PAST(field, member) \
		BAD(field, #member " negative", m.member = -1); \
		BAD(field, #member " too far", m.member = m.clockAt + FAR)
		PAST("modem's receiver time", rxFreeAt);
		PAST("modem's last byte time", lastDteByte);
		PAST("modem's line time out", lineTxFree);
		PAST("modem's line time in", lineRxFree);
		BAD("modem's bytes for the UART", "a byte for the UART after the clock", m.toDte = { { m.clockAt + 1, 0 } });
		BAD("modem's bytes for the UART", "bytes for the UART out of order", m.toDte = { { 2, 0 }, { 1, 0 } });
		BAD("modem's bytes to the line", "a byte to the line too far", m.toPeer = { { m.clockAt + FAR, 0 } });
		BAD("modem's bytes to the line", "bytes to the line out of order", m.toPeer = { { 2, 0 }, { 1, 0 } });
		BAD("modem's bytes to the line", "a byte to the line before cycle 0", m.toPeer = { { -1, 0 } });
		BAD("modem's bytes from the line", "a byte from the line too far", m.fromPeer = { { m.clockAt + FAR, 0 } });
		BAD("modem's bytes from the line", "more bytes from the line than are read ahead", m.fromPeer.assign(8192, { 0, 0 }));
#undef PAST
#undef TIMER
#undef BAD
		machine::loadState(rich);
		check(machine::saveState() == rich, "the good state loads after every refusal");
	}

	static void run(const std::vector<uint8_t>& rich)
	{
		// The same bytes put into the running modem, past any load: run() still moves on.
		machine::loadState(rich);
		outOfOrder(modem());
		frames(3);
		check(modem().mode == NetLink::COMMAND && modem().fromPeer.empty(), "with those bytes run() ends, and the carrier is lost");

		// A clock and a look at the line at cycle 0 with the machine far on: caught up once, not a byte time at a step.
		machine::loadState(rich);
		for(int i = 0; i < 100; i++) frames(1);
		NetLink& m = modem();
		m.clockAt = m.pollAt = m.callerLookAt = m.rxFreeAt = m.lastDteByte = m.lineTxFree = m.lineRxFree = 0;
		m.ringEdgeAt = m.ringCountAt = -1;
		m.ringOn = false;
		m.txEnd = m.rxEnd = m.rxTimeoutAt = m.dialAt = m.escapeAt = m.dtrDropAt = m.lostAt = -1;
		m.toDte.clear(); m.toPeer.clear(); m.fromPeer.clear();
		m.lineRate = 28800;
		const std::vector<uint8_t> behind = machine::saveState();
		machine::loadState(behind);
		line = Line();
		// The console's second is 60 frames: these 100 and the script's are over it.
		frames(1);
		check(line.looks <= 100, "a modem whose clock is far behind looks at the line " + std::to_string(line.looks) + " times in a frame");
	}
};
bool NetLinkFields::states[5], NetLinkFields::rang, NetLinkFields::queued[3], NetLinkFields::lost, NetLinkFields::escape, NetLinkFields::dtr,
	NetLinkFields::timeout, NetLinkFields::sending, NetLinkFields::commandHalf;
}

int main(int argc, char** argv)
{
	if(argc < 2) { std::fprintf(stderr, "usage: %s DIR\n", argv[0]); return 2; }
	const std::string disc = std::string(argv[1]) + "/netlink_state.iso";
	{
		std::ofstream out(disc, std::ios::binary);
		const std::vector<char> sector(2048, 0);
		for(size_t i = 0; i < DISC_SECTORS; i++) out.write(sector.data(), static_cast<std::streamsize>(sector.size()));
		if(!out) { std::fprintf(stderr, "can't write %s\n", disc.c_str()); return 2; }
	}
	build();
	std::vector<uint8_t> rom(ROM_BYTES, 0);
	const uint8_t vectors[8] = { 0, 0, CODE_AT >> 8, CODE_AT & 0xFF, RESET_SP >> 24, (RESET_SP >> 16) & 0xFF, 0, 0 };
	std::memcpy(rom.data(), vectors, sizeof vectors);
	rom[CODE_AT] = BRA_SELF >> 8; rom[CODE_AT + 1] = BRA_SELF & 0xFF;
	rom[CODE_AT + 2] = NOP >> 8; rom[CODE_AT + 3] = NOP & 0xFF;
	applyBios("netlink_state.bin", rom.data(), rom.size());
	cartOverride = Cartridge::NETLINK;
	reader = loadDiscFromCue(disc);
	wire(NetLinkFields::modem());
	seen = NetLinkFields::note;

	const std::vector<uint8_t> rich = NetLinkFields::script();
	NetLinkFields::refusals(rich);
	NetLinkFields::run(rich);

	std::printf(failures ? "%d failed\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
