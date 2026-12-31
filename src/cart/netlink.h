/**
 *    Name:         netlink.h
 *    Description:  The NetLink modem in the cartridge slot (#355): a 16550 UART on the A-bus and, behind it, a modem
 *                  that takes Hayes AT commands and carries the call's bytes to the line the host gives it.
 *    Version:      0.2.0
 *    Created:      27-12-2026
 *    Modified:     31-12-2026 (0.2.0: #364, an incoming call: RING, RI, ATA and S0), 27-12-2026
 *    Author:       Sebastian Toyos
 *
 * Sega publishes no manual of it. What is public, third parties' own code and notes (facts only, nothing taken):
 *  - "Yabause": yabause/src/netlink.c (github.com/Yabause/yabause): the UART's eight registers at 0x25895001, one
 *    every 4 bytes, in the 16550's order, its interrupt the SCU's external 12, and a write to 0x2582503D.
 *  - "joengine": johannes-fetz/joengine PR #119, jo/modem_hw.h (MIT), tried on a console by its author: the same
 *    registers; powered by the SMPC; 0xFF to 0x2582503D after each access, needed on a console; the controller is a
 *    Rockwell L39; its firmware's AT command table, result codes and S registers; the divisors, 115200 / rate.
 *  - "saturn-libs": R11/saturn-libs, saturn-io/include/saturn_io/uart.h (MIT): SMPC commands 0AH (NetLink on) and
 *    0BH (off), after CyberWarriorX on SegaXtreme; without the power the registers don't answer; vector 5CH.
 * The UART is the PC16550D's (National Semiconductor / TI data sheet): its registers, FIFOs and interrupts.
 * An incoming call (#364), from public sources too:
 *  - the ringing: 2 s on and 4 s off, North America's (Bellcore GR-506-CORE's first pattern, as AudioCodes' manual
 *    lists it; ITU-T E.180 gives the caller's tone the same), where the NetLink was sold.
 *  - the Hayes command set (en.wikipedia.org/wiki/Hayes_AT_command_set, "Modem S register definitions"): S0 the rings
 *    before auto-answer, 0 (never) by default; S1 the rings counted; A answers. joengine: RING is result 2.
 *  - S1 is cleared after 8 s with no ring (HelpPC 2.10, "Hayes modem info"; a Black Box modem's manual). Other
 *    makers' say 6 s; what the NetLink's controller does is not measured.
 *  - AT&D2 and &D3: no auto-answer with DTR off (Wikibooks, "Serial Programming/Modems and AT Commands/& Commands").
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <utility>

namespace saturn
{

class StateIo;

// Where it sits, as the A-bus address with the cache bits off (25895001H...; Yabause, joengine, saturn-libs).
static constexpr uint32_t NETLINK_UART_AT = 0x05895001;
static constexpr uint32_t NETLINK_UART_SPAN_MASK = 0x1C;       // eight registers, 4 bytes apart
static constexpr uint32_t NETLINK_UART_STRIDE_SHIFT = 2;
// The byte written after each access (joengine; "???" in Yabause). What takes it is not known: nothing happens here.
static constexpr uint32_t NETLINK_ACCESS_STROBE_AT = 0x0582503D;
// The SMPC's commands for the modem's power (saturn-libs; joengine). Not among ST-169-R1's.
static constexpr uint32_t NETLINK_SMPC_ON = 0x0A;
static constexpr uint32_t NETLINK_SMPC_OFF = 0x0B;
// Its interrupt: the SCU's external 12, IST bit 28, vector 5CH (Yabause; saturn-libs), level 1 as the SCU User's
// Manual gives externals 8 to 15.
static constexpr int NETLINK_IST_BIT = 28;
static constexpr uint8_t NETLINK_LEVEL = 0x1;
static constexpr uint8_t NETLINK_VECTOR = 0x5C;

class NetLink
{
public:
	// The fastest the modem goes (V.34; joengine's ATI0).
	static constexpr uint32_t MAX_LINE_RATE = 28800;
	// The slowest line and the longest lag the host may set, and the most one lineReceive may append (the socket's
	// receive takes 4096): a state's times and queues are checked against them.
	static constexpr uint32_t MIN_LINE_RATE = 300;
	static constexpr uint32_t MAX_LAG_MS = 10000;
	static constexpr size_t LINE_RECEIVE_MAX = 4096;

	// The line, the host's wiring: dial gives whether the far end answered; receive appends what has come, without
	// waiting, and gives false once the far end has gone. Without dial there is no phone line at all.
	std::function<bool()> lineDial;
	std::function<void(uint8_t)> lineSend;
	std::function<bool(std::string&)> lineReceive;
	std::function<void()> lineHangUp;
	// The line's rate in bit/s and its delay in each direction, the host's choice.
	uint32_t lineRate = MAX_LINE_RATE;
	uint32_t lagMs = 0;

	NetLink() { this->reset(); }

	// An incoming call (#364), the host's wiring too: ringing gives whether someone is calling, and goes on giving it
	// until the call is answered or the caller gives up; answer takes that call (false: the caller has gone), and from
	// there lineSend, lineReceive and lineHangUp are its. Without ringing nobody calls.
	std::function<bool()> lineRinging;
	std::function<bool()> lineAnswer;

	// The console's power on: the modem unpowered, its call dropped.
	void reset();
	// The SMPC's commands: on, the UART's reset values and the modem's factory profile; off, the call dropped.
	void power(bool on, int64_t now, uint32_t hz);
	bool powered() const { return this->on; }

	// UART register 0-7 at cycle `now` of a clock of `hz`.
	uint8_t read(int reg, int64_t now, uint32_t hz);
	void write(int reg, uint8_t value, int64_t now, uint32_t hz);
	// Does everything due up to `now`.
	void run(int64_t now, uint32_t hz);
	// The cycle of the next thing to do, or -1 with nothing pending.
	int64_t nextEvent() const;
	// Whether the UART's INTR output rose since the last call.
	bool takeInterrupt();

	void serialize(StateIo& s);

private:
	friend struct NetLinkFields;       // tests/cart/netlink_state.cpp sets what a state is made of
	// Modem states. ONLINE_COMMAND: back in command mode by +++ with the call still up. ANSWERING: off hook on an
	// incoming call, before its carrier.
	static constexpr uint8_t COMMAND = 0, DIALING = 1, ONLINE = 2, ONLINE_COMMAND = 3, ANSWERING = 4;
	static constexpr int S_REGISTERS = 256;
	using Timed = std::deque<std::pair<int64_t, uint8_t>>;   // a byte and the cycle it is ready at

	// ---- the UART ----
	uint8_t ier, fcr, lcr, mcr, scr, dll, dlm;
	bool overrun, threPending, rxTimedOut;
	uint8_t msr;                       // the lines in bits 7-4, their changes in 3-0
	std::deque<uint8_t> rxFifo, txFifo;
	uint8_t txShift, rxShift;
	int64_t txEnd, rxEnd;              // the character in each shift register ends at; -1: none
	int64_t rxFreeAt;                  // the receiver can start a character from
	int64_t rxTimeoutAt;               // the character time-out; -1: not running
	bool intrLevel, intrRose;

	// ---- the modem ----
	bool on;
	uint8_t mode = COMMAND;
	uint8_t s[S_REGISTERS];
	uint8_t echo, verbose, quiet, resultSet, dcdMode, dtrMode, flow, connectMode, lastS;
	std::string commandLine, lastCommand;
	Timed toDte;                       // to the UART's receiver
	Timed toPeer, fromPeer;            // on the line, ready once the line and its lag have carried them
	int64_t lineTxFree, lineRxFree;    // the line can start a byte from, each way
	int64_t dialAt, pollAt, escapeAt, dtrDropAt, lostAt;   // -1: not pending
	int64_t lastDteByte;               // for the escape's guard time
	uint8_t escapeCount;
	// The incoming call (#364): the next look for a caller (-1 with the modem off), the next edge of the ringing
	// (-1: nobody calling), whether the ring signal is in its burst, and when S1 is cleared.
	int64_t callerLookAt, ringEdgeAt, ringCountAt;
	bool ringOn;

	int64_t clockAt;                   // the last cycle run() reached
	uint32_t clockRate;

	void _factoryProfile();
	void _uartReset();
	bool _fifoOn() const;
	size_t _rxTrigger() const;
	uint32_t _dteRate() const;         // 0 with the divisor at 0
	int64_t _charCycles() const;       // one character on the UART, 0 with no clock
	int64_t _lineCycles() const;       // one byte on the line
	int64_t _ms(int64_t ms) const;
	uint8_t _iirSource() const;
	void _updateInterrupt();
	void _updateMsr();
	bool _rxAllowed() const;
	void _receive(uint8_t byte, int64_t at);
	void _fromDte(uint8_t byte, int64_t at);
	void _say(const char* text, uint8_t code, int64_t at);
	void _sayText(const std::string& text, int64_t at);
	void _command(const std::string& line, int64_t at);
	void _dial(int64_t at);
	void _online(int64_t at);
	void _answer(int64_t at);
	void _ring(int64_t at);            // a burst of the ringing begins
	void _stopRinging();
	void _lookForCaller(int64_t at);
	void _sayConnect(int64_t at);
	void _hangUp();
	void _toLine(Timed& queue, int64_t at, uint8_t byte);
	void _checkLoaded(StateIo& s) const;
};

} // namespace saturn
