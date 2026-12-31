/**
 *    Name:         netlink.cpp
 *    Description:  The NetLink modem in the cartridge slot (#355; netlink.h names the sources).
 *    Version:      0.2.0
 *    Created:      27-12-2026
 *    Modified:     31-12-2026 (0.2.0: #364, an incoming call), 27-12-2026
 *    Author:       Sebastian Toyos
 */

#include "cart/netlink.h"
#include "machine/state_io.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace saturn
{

// ---- The PC16550D's registers (its data sheet, "Registers") ----
static constexpr int REG_DATA = 0, REG_IER = 1, REG_IIR = 2, REG_LCR = 3, REG_MCR = 4, REG_LSR = 5, REG_MSR = 6, REG_SCR = 7;
static constexpr uint8_t IER_RX = 0x01, IER_THRE = 0x02, IER_LINE = 0x04, IER_MODEM = 0x08, IER_MASK = 0x0F;
static constexpr uint8_t IIR_NONE = 0x01, IIR_LINE = 0x06, IIR_RX = 0x04, IIR_TIMEOUT = 0x0C, IIR_THRE = 0x02, IIR_MODEM = 0x00, IIR_FIFOS = 0xC0;
static constexpr uint8_t FCR_ENABLE = 0x01, FCR_CLEAR_RX = 0x02, FCR_CLEAR_TX = 0x04, FCR_TRIGGER = 0xC0;
static constexpr uint8_t LCR_WORD = 0x03, LCR_STOP = 0x04, LCR_PARITY = 0x08, LCR_DLAB = 0x80;
static constexpr uint8_t MCR_DTR = 0x01, MCR_RTS = 0x02, MCR_OUT1 = 0x04, MCR_OUT2 = 0x08, MCR_LOOP = 0x10, MCR_MASK = 0x1F;
static constexpr uint8_t LSR_DR = 0x01, LSR_OE = 0x02, LSR_THRE = 0x20, LSR_TEMT = 0x40;
static constexpr uint8_t MSR_DCTS = 0x01, MSR_DDSR = 0x02, MSR_TERI = 0x04, MSR_DDCD = 0x08;
static constexpr uint8_t MSR_CTS = 0x10, MSR_DSR = 0x20, MSR_RI = 0x40, MSR_DCD = 0x80, MSR_LINES = 0xF0;
static constexpr size_t FIFO_BYTES = 16;
static constexpr size_t RX_TRIGGERS[4] = { 1, 4, 8, 14 };
static constexpr int64_t TIMEOUT_CHARS = 4;
// The UART's baud rate with divisor 1: its 1.8432 MHz clock over 16 (joengine's divisor of each rate).
static constexpr uint32_t BAUD_AT_DIVISOR_1 = 115200;

// ---- The modem ----
// S registers (joengine's list and its defaults); S3 to S5 are Hayes' CR, LF and backspace.
static constexpr int S_AUTO_ANSWER = 0, S_RINGS = 1, S_ESCAPE = 2, S_CR = 3, S_LF = 4, S_BS = 5, S_CARRIER_WAIT = 7, S_GUARD = 12, S_DTR_TIME = 25;
static constexpr int64_t GUARD_UNIT_MS = 20, DTR_UNIT_MS = 10;
static constexpr uint8_t ESCAPE_OFF_FROM = 128;
static constexpr int ESCAPE_CHARS = 3;
// Result codes (joengine's list).
static constexpr uint8_t RESULT_OK = 0, RESULT_CONNECT = 1, RESULT_RING = 2, RESULT_NO_CARRIER = 3, RESULT_ERROR = 4,
	RESULT_NO_DIALTONE = 6;
// The ringing and the count of its rings (netlink.h's sources).
static constexpr int64_t RING_ON_MS = 2000, RING_OFF_MS = 4000, RING_COUNT_MS = 8000;
// How often the modem looks for a caller, so how late at most the ringing begins and ends.
//? How long the real modem takes to tell a ring from noise, and when in the burst it says RING, are not measured: it
//? says it as the burst begins.
static constexpr int64_t CALLER_LOOK_MS = 100;
static constexpr uint32_t FLOW_RTS_CTS = 3;
// The command line kept, and the bytes read ahead of the line before the far end is left to wait.
static constexpr size_t COMMAND_MAX = 255;
static constexpr size_t LINE_AHEAD = 4096;
// A byte on the line: 10 bit times, as 8N1.
//? The call is taken as one without error correction. A V.42 link carries the data bytes in frames, without the start
//? and stop bits, and V.42bis packs them: neither is modelled, so a console's rate with them isn't this one.
static constexpr int64_t LINE_BITS_PER_BYTE = 10;
static constexpr int64_t MS_PER_SECOND = 1000;
// The fastest clock the console runs at (NTSC's 352 mode, SystemBus::CLOCK_NTSC_352_HZ): the longest a time can be in
// cycles.
static constexpr int64_t MAX_CLOCK_HZ = 28636400;
// A character's most half bits (start, 8 data, parity, 2 stop) and the largest divisor.
static constexpr int64_t MAX_CHAR_HALF_BITS = 24, MAX_DIVISOR = 0xFFFF, MAX_S_VALUE = 0xFF;

void NetLink::reset()
{
	this->_hangUp();
	this->on = false;
	this->clockAt = 0;
	this->clockRate = 0;
	this->callerLookAt = this->ringCountAt = -1;
	this->_stopRinging();
	this->_factoryProfile();
	this->_uartReset();
}

void NetLink::power(bool powerOn, int64_t now, uint32_t hz)
{
	if(powerOn == this->on) return;
	//? How long its controller takes to boot after NetLink on is not known: it answers at once.
	this->reset();
	this->on = powerOn;
	this->clockAt = now;
	this->clockRate = hz;
	this->_updateMsr();
	// The lines as they stand at power on are not changes.
	this->msr &= MSR_LINES;
	// A powered modem watches its line: its first look is one period on.
	if(this->on) this->callerLookAt = now + this->_ms(CALLER_LOOK_MS);
}

// The profile AT&F and ATZ give: Hayes' and the Rockwell controller's defaults.
//? ATZ restores the stored profile, which AT&W writes to the modem's serial EEPROM: it isn't modelled, so ATZ gives
//? the factory's.
void NetLink::_factoryProfile()
{
	std::fill(this->s, this->s + S_REGISTERS, 0);
	this->s[S_ESCAPE] = '+';
	this->s[S_CR] = '\r';
	this->s[S_LF] = '\n';
	this->s[S_BS] = '\b';
	this->s[S_CARRIER_WAIT] = 50;
	this->s[S_GUARD] = 50;
	this->s[S_DTR_TIME] = 5;
	this->echo = 1;
	this->verbose = 1;
	this->quiet = 0;
	this->resultSet = 4;
	this->dcdMode = 1;
	this->dtrMode = 2;
	this->flow = FLOW_RTS_CTS;
	this->connectMode = 0;
	this->lastS = 0;
	this->commandLine.clear();
	this->lastCommand.clear();
}

// The data sheet's reset state ("Reset Control of Registers and Pinout Signals").
void NetLink::_uartReset()
{
	this->ier = this->fcr = this->lcr = this->mcr = this->scr = this->msr = 0;
	//? The divisor latches are not reset by the chip; what the modem's UART holds in them at power on isn't known: 0,
	//? so nothing moves until the program writes one.
	this->dll = this->dlm = 0;
	this->overrun = this->threPending = this->rxTimedOut = false;
	this->rxFifo.clear();
	this->txFifo.clear();
	this->txShift = this->rxShift = 0;
	this->txEnd = this->rxEnd = this->rxTimeoutAt = -1;
	this->rxFreeAt = 0;
	this->intrLevel = this->intrRose = false;
	this->toDte.clear();
}

bool NetLink::_fifoOn() const { return (this->fcr & FCR_ENABLE) != 0; }
size_t NetLink::_rxTrigger() const { return this->_fifoOn() ? RX_TRIGGERS[this->fcr >> 6] : 1; }

uint32_t NetLink::_dteRate() const
{
	const uint32_t divisor = static_cast<uint32_t>(this->dll) | (static_cast<uint32_t>(this->dlm) << 8);
	return divisor ? BAUD_AT_DIVISOR_1 / divisor : 0;
}

int64_t NetLink::_charCycles() const
{
	const uint32_t divisor = static_cast<uint32_t>(this->dll) | (static_cast<uint32_t>(this->dlm) << 8);
	if(!divisor) return 0;
	// Start, 5 to 8 data bits, parity, 1 or 2 stop bits ("Line Control Register"); counted in half bits for the 1.5
	// stop bits of a 5-bit character.
	const int data = 5 + (this->lcr & LCR_WORD);
	const int stopHalves = (this->lcr & LCR_STOP) ? (data == 5 ? 3 : 4) : 2;
	const int halves = 2 + data * 2 + ((this->lcr & LCR_PARITY) ? 2 : 0) + stopHalves;
	return std::max<int64_t>(1, std::llround(static_cast<double>(this->clockRate) * halves * divisor / (2.0 * BAUD_AT_DIVISOR_1)));
}

int64_t NetLink::_lineCycles() const
{
	return std::max<int64_t>(1, std::llround(static_cast<double>(this->clockRate) * LINE_BITS_PER_BYTE / this->lineRate));
}

int64_t NetLink::_ms(int64_t ms) const { return static_cast<int64_t>(this->clockRate) * ms / MS_PER_SECOND; }

// The highest priority interrupt pending that IER lets through ("Interrupt Control Functions").
uint8_t NetLink::_iirSource() const
{
	if((this->ier & IER_LINE) && this->overrun) return IIR_LINE;
	if((this->ier & IER_RX) && this->rxFifo.size() >= this->_rxTrigger()) return IIR_RX;
	if((this->ier & IER_RX) && this->rxTimedOut) return IIR_TIMEOUT;
	if((this->ier & IER_THRE) && this->threPending) return IIR_THRE;
	if((this->ier & IER_MODEM) && (this->msr & ~MSR_LINES)) return IIR_MODEM;
	return IIR_NONE;
}

//? The interrupt line is taken as the chip's INTR, whatever OUT2 holds (a PC's board gates it with OUT2; what this
//? board does isn't known, and the programs seen in the sources set OUT2). The SCU takes its rise: whether it goes on
//? asking while it stays high is not measured.
void NetLink::_updateInterrupt()
{
	const bool level = this->_iirSource() != IIR_NONE;
	if(level && !this->intrLevel) this->intrRose = true;
	this->intrLevel = level;
}

bool NetLink::takeInterrupt()
{
	const bool rose = this->intrRose;
	this->intrRose = false;
	return rose;
}

// The modem's lines: CTS and DSR on, DCD the carrier (AT&C1) or always (AT&C0), RI during each burst of the ringing,
// so TERI is set as each burst ends ("Modem Status Register"). In
//? Whether the board wires the controller's ring indication to the UART's RI, and whether it follows the ringing's
//? bursts, needs a NetLink on a line: taken as a PC modem's. In
// loopback the MCR's outputs come back as them ("Modem Control Register").
void NetLink::_updateMsr()
{
	uint8_t lines = 0;
	if(this->mcr & MCR_LOOP)
	{
		if(this->mcr & MCR_RTS) lines |= MSR_CTS;
		if(this->mcr & MCR_DTR) lines |= MSR_DSR;
		if(this->mcr & MCR_OUT1) lines |= MSR_RI;
		if(this->mcr & MCR_OUT2) lines |= MSR_DCD;
	}
	else if(this->on)
	{
		//? CTS never falls: the modem's buffer toward the line is taken as one that never fills (its size isn't known).
		lines = MSR_CTS | MSR_DSR;
		if(!this->dcdMode || this->mode == ONLINE || this->mode == ONLINE_COMMAND) lines |= MSR_DCD;
		if(this->ringOn) lines |= MSR_RI;
	}
	const uint8_t changed = static_cast<uint8_t>((this->msr ^ lines) & MSR_LINES);
	uint8_t delta = static_cast<uint8_t>(this->msr & ~MSR_LINES);
	if(changed & MSR_CTS) delta |= MSR_DCTS;
	if(changed & MSR_DSR) delta |= MSR_DDSR;
	if((changed & MSR_RI) && !(lines & MSR_RI)) delta |= MSR_TERI;
	if(changed & MSR_DCD) delta |= MSR_DDCD;
	this->msr = static_cast<uint8_t>(lines | delta);
}

// With AT&K3 the modem sends to the UART only while RTS is set (joengine's MCR note).
bool NetLink::_rxAllowed() const
{
	return !(this->mcr & MCR_LOOP) && (this->flow != FLOW_RTS_CTS || (this->mcr & MCR_RTS));
}

// A character the receiver has taken whole. A full FIFO, or a full RBR without one, is an overrun: the FIFO keeps
// what it holds and the new character is lost; without it the new one takes the old one's place.
void NetLink::_receive(uint8_t byte, int64_t at)
{
	if(this->_fifoOn())
	{
		if(this->rxFifo.size() >= FIFO_BYTES) this->overrun = true;
		else this->rxFifo.push_back(byte);
		this->rxTimedOut = false;
		this->rxTimeoutAt = at + TIMEOUT_CHARS * this->_charCycles();
	}
	else
	{
		if(!this->rxFifo.empty()) { this->overrun = true; this->rxFifo.clear(); }
		this->rxFifo.push_back(byte);
	}
}

void NetLink::_sayText(const std::string& text, int64_t at)
{
	for(char c : text) this->toDte.push_back({ at, static_cast<uint8_t>(c) });
}

// A result code: words between CR LF pairs (V1) or the number and CR (V0); nothing with Q1.
void NetLink::_say(const char* text, uint8_t code, int64_t at)
{
	if(this->quiet) return;
	const std::string end{ static_cast<char>(this->s[S_CR]), static_cast<char>(this->s[S_LF]) };
	if(this->verbose) this->_sayText(end + text + end, at);
	else this->_sayText(std::to_string(code) + end.substr(0, 1), at);
}

// CONNECT: bare with ATX0; else with the UART's rate (ATW0, ATW1) or the line's (ATW2), as joengine's table gives W.
//? The numbers V0 gives each rate are not in the sources: 1 (CONNECT) for all.
void NetLink::_sayConnect(int64_t at)
{
	std::string text = "CONNECT";
	if(this->resultSet) text += " " + std::to_string(this->connectMode == 2 ? this->lineRate : this->_dteRate());
	this->_say(text.c_str(), RESULT_CONNECT, at);
}

void NetLink::_hangUp()
{
	if((this->mode == ONLINE || this->mode == ONLINE_COMMAND) && this->lineHangUp) this->lineHangUp();
	this->mode = COMMAND;
	this->toPeer.clear();
	this->fromPeer.clear();
	this->lineTxFree = this->lineRxFree = 0;
	this->dialAt = this->pollAt = this->escapeAt = this->dtrDropAt = this->lostAt = -1;
	this->lastDteByte = 0;
	this->escapeCount = 0;
}

void NetLink::_stopRinging()
{
	this->ringEdgeAt = -1;
	this->ringOn = false;
}

// A burst begins: RI rises, S1 counts it and RING is said; at S0's count the modem answers, unless AT&D2 or &D3 see
// DTR off.
void NetLink::_ring(int64_t at)
{
	this->ringOn = true;
	this->ringEdgeAt = at + this->_ms(RING_ON_MS);
	if(this->s[S_RINGS] < MAX_S_VALUE) this->s[S_RINGS]++;
	this->ringCountAt = at + this->_ms(RING_COUNT_MS);
	this->_say("RING", RESULT_RING, at);
	const bool dtrRefuses = this->dtrMode >= 2 && !(this->mcr & MCR_DTR);
	if(this->s[S_AUTO_ANSWER] && this->s[S_RINGS] >= this->s[S_AUTO_ANSWER] && !dtrRefuses) this->_answer(at);
}

// Only a modem on hook in command mode hears the line ring.
void NetLink::_lookForCaller(int64_t at)
{
	this->callerLookAt = at + this->_ms(CALLER_LOOK_MS);
	if(this->mode != COMMAND) return;
	const bool calling = this->lineRinging && this->lineRinging();
	if(!calling) this->_stopRinging();
	else if(this->ringEdgeAt < 0) this->_ring(at);
}

// Off hook on the call that comes in: the carrier comes after the lag there and back.
//? The time the two modems take to train is not modelled, as in _dial. With nobody calling it gives NO CARRIER at
//? once; a real modem sends its answer tone and waits S7's seconds.
void NetLink::_answer(int64_t at)
{
	if(this->mode != COMMAND) { this->_say("ERROR", RESULT_ERROR, at); return; }
	if(!this->lineRinging || !this->lineRinging()) { this->_say("NO CARRIER", RESULT_NO_CARRIER, at); return; }
	this->_stopRinging();
	this->mode = ANSWERING;
	this->dialAt = at + 2 * this->_ms(this->lagMs);
}

// ATD: whatever number, the line has one far end. The carrier comes after the lag there and back.
//? The time a call takes to ring and train (V.34's is seconds) is not modelled. A dial not answered gives NO CARRIER
//? then, not after S7's seconds.
void NetLink::_dial(int64_t at)
{
	if(this->mode != COMMAND) { this->_say("ERROR", RESULT_ERROR, at); return; }
	//? Dialling while a call rings: a real line would join the two. Here the number is dialled, and the caller waits.
	this->_stopRinging();
	if(!this->lineDial)
	{
		// No phone line in the socket: X2 and X4 look for the dial tone.
		if(this->resultSet == 2 || this->resultSet == 4) this->_say("NO DIALTONE", RESULT_NO_DIALTONE, at);
		else this->_say("NO CARRIER", RESULT_NO_CARRIER, at);
		return;
	}
	this->mode = DIALING;
	this->dialAt = at + 2 * this->_ms(this->lagMs);
}

void NetLink::_online(int64_t at)
{
	this->mode = ONLINE;
	this->escapeCount = 0;
	this->escapeAt = -1;
	this->lastDteByte = at;
	this->pollAt = at;
}

// One command line, past its "AT" (the command table of the controller's firmware, as joengine gives it). What the
// model has no use for is accepted and does nothing; what the table doesn't have is ERROR.
void NetLink::_command(const std::string& line, int64_t at)
{
	size_t i = 0;
	const auto number = [&line, &i]()
	{
		int n = 0;
		while(i < line.size() && line[i] >= '0' && line[i] <= '9') n = std::min(n * 10 + (line[i++] - '0'), 100000);
		return n;
	};
	const auto upper = [](char c) { return static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c); };
	bool ok = true;
	while(ok && i < line.size())
	{
		const char c = upper(line[i++]);
		if(c == ' ') continue;
		if(c == 'D') { this->_dial(at); return; }
		if(c == 'A') { this->_answer(at); return; }
		if(c == 'O')
		{
			number();
			if(this->mode != ONLINE_COMMAND) { this->_say("NO CARRIER", RESULT_NO_CARRIER, at); return; }
			this->_sayConnect(at);
			this->_online(at);
			return;
		}
		if(c == 'S' || c == '=' || c == '?')
		{
			if(c == 'S') this->lastS = static_cast<uint8_t>(number());
			else i--;
			if(i < line.size() && line[i] == '=') { i++; this->s[this->lastS] = static_cast<uint8_t>(number()); }
			else if(i < line.size() && line[i] == '?')
			{
				i++;
				std::string value = std::to_string(this->s[this->lastS]);
				value.insert(0, 3 - value.size(), '0');
				this->_sayText("\r\n" + value + "\r\n", at);
			}
			continue;
		}
		if(c == '&' || c == '\\' || c == '%' || c == '-' || c == ')' || c == '@' || c == ':')
		{
			const char sub = (c == '&' || c == '\\' || c == '%' || c == '-') && i < line.size() ? upper(line[i++]) : c;
			const int n = number();
			if(c != '&') continue;
			if(sub == 'C') this->dcdMode = static_cast<uint8_t>(n != 0);
			else if(sub == 'D') this->dtrMode = static_cast<uint8_t>(n);
			else if(sub == 'K') this->flow = static_cast<uint8_t>(n);
			else if(sub == 'F') this->_factoryProfile();
			else ok = std::string("GJLMPQRSTVWXYZ").find(sub) != std::string::npos;
			if(sub == 'Z') break;   // AT&Zn=x: the rest is the number stored
			continue;
		}
		const int n = number();
		switch(c)
		{
			case 'E': this->echo = static_cast<uint8_t>(n != 0); break;
			case 'V': this->verbose = static_cast<uint8_t>(n != 0); break;
			case 'Q': this->quiet = static_cast<uint8_t>(n != 0); break;
			case 'X': this->resultSet = static_cast<uint8_t>(n); break;
			case 'W': this->connectMode = static_cast<uint8_t>(n); break;
			case 'H': if(n == 0) this->_hangUp(); break;
			case 'Z': this->_hangUp(); this->_factoryProfile(); break;
			// ATI0: the highest rate (joengine). The other identifications' texts are not known: OK alone.
			case 'I': if(n == 0) this->_sayText("\r\n" + std::to_string(MAX_LINE_RATE) + "\r\n", at); break;
			case 'B': case 'C': case 'F': case 'L': case 'M': case 'N': case 'P': case 'T': case 'Y': break;
			default: ok = false; break;
		}
	}
	if(ok) this->_say("OK", RESULT_OK, at);
	else this->_say("ERROR", RESULT_ERROR, at);
}

// A byte the line has carried by `at` is ready a lag later, never before the one ahead of it: the clock's rate (the
// console's clock change) or the lag (a state loaded into a run with another) may have shrunk since that one.
void NetLink::_toLine(Timed& queue, int64_t at, uint8_t byte)
{
	int64_t ready = at + this->_ms(this->lagMs);
	if(!queue.empty()) ready = std::max(ready, queue.back().first);
	queue.push_back({ ready, byte });
}

// A character the UART has sent.
void NetLink::_fromDte(uint8_t byte, int64_t at)
{
	if(this->mode == ONLINE)
	{
		// +++: three S2 characters with S12's silence before and after. They go to the far end as any other.
		const bool quietBefore = at - this->lastDteByte >= this->_ms(this->s[S_GUARD] * GUARD_UNIT_MS);
		const bool escape = this->s[S_ESCAPE] < ESCAPE_OFF_FROM && byte == this->s[S_ESCAPE];
		if(!escape) this->escapeCount = 0;
		else if(this->escapeCount > 0 && this->escapeCount < ESCAPE_CHARS && !quietBefore) this->escapeCount++;
		else this->escapeCount = quietBefore ? 1 : 0;
		this->escapeAt = this->escapeCount == ESCAPE_CHARS ? at + this->_ms(this->s[S_GUARD] * GUARD_UNIT_MS) : -1;
		this->lastDteByte = at;
		this->lineTxFree = std::max(this->lineTxFree, at) + this->_lineCycles();
		this->_toLine(this->toPeer, this->lineTxFree, byte);
		return;
	}
	if(this->mode == DIALING || this->mode == ANSWERING)
	{
		// A character aborts the dial or the answer; the LF of a CR LF does not.
		if(byte == this->s[S_LF]) return;
		this->mode = COMMAND;
		this->dialAt = -1;
		this->_say("NO CARRIER", RESULT_NO_CARRIER, at);
		return;
	}
	if(this->echo) this->toDte.push_back({ at, byte });
	const char c = static_cast<char>(byte);
	std::string& line = this->commandLine;
	const bool started = line.size() >= 2;
	if(!started)
	{
		if(c == 'A' || c == 'a') line.assign(1, c);
		else if(line.size() == 1 && (c == 'T' || c == 't')) line += c;
		else if(line.size() == 1 && c == '/') { line.clear(); this->_command(this->lastCommand, at); }
		else line.clear();
	}
	else if(byte == this->s[S_CR])
	{
		this->lastCommand = line.substr(2);
		line.clear();
		this->_command(this->lastCommand, at);
	}
	else if(byte == this->s[S_BS]) { if(line.size() > 2) line.pop_back(); }
	else if(byte >= ' ' && line.size() < COMMAND_MAX) line += c;
}

int64_t NetLink::nextEvent() const
{
	if(!this->on) return -1;
	int64_t next = -1;
	const auto at = [&next](int64_t t) { if(t >= 0 && (next < 0 || t < next)) next = t; };
	at(this->txEnd);
	at(this->rxEnd);
	at(this->rxTimeoutAt);
	if(this->rxEnd < 0 && !this->toDte.empty() && this->_rxAllowed() && this->_charCycles())
		at(std::max(this->toDte.front().first, this->rxFreeAt));
	at(this->dialAt);
	at(this->pollAt);
	at(this->escapeAt);
	at(this->dtrDropAt);
	at(this->lostAt);
	at(this->callerLookAt);
	at(this->ringEdgeAt);
	at(this->ringCountAt);
	if(!this->toPeer.empty()) at(this->toPeer.front().first);
	// The far end's bytes wait while the modem is in command mode.
	if(this->mode == ONLINE && !this->fromPeer.empty()) at(this->fromPeer.front().first);
	return next;
}

void NetLink::run(int64_t now, uint32_t hz)
{
	this->clockRate = hz;
	if(!this->on) return;
	// EV_NETLINK runs the modem at each look at the line, so the next one is never long past: a state that says
	// otherwise (its clock behind the machine's) would be caught up a byte time at a step, for as long as it is behind.
	if(this->pollAt >= 0 && this->pollAt < now - MAX_CLOCK_HZ) this->pollAt = now;
	if(this->callerLookAt >= 0 && this->callerLookAt < now - MAX_CLOCK_HZ) this->callerLookAt = now;
	while(true)
	{
		int64_t t = this->nextEvent();
		if(t < 0 || t > now) break;
		t = std::max(t, this->clockAt);
		this->clockAt = t;
		const auto due = [t](int64_t when) { return when >= 0 && when <= t; };
		if(due(this->txEnd))
		{
			this->txEnd = -1;
			if(this->mcr & MCR_LOOP) this->_receive(this->txShift, t);
			else this->_fromDte(this->txShift, t);
			const int64_t cycles = this->_charCycles();
			if(!this->txFifo.empty() && cycles)
			{
				this->txShift = this->txFifo.front();
				this->txFifo.pop_front();
				this->txEnd = t + cycles;
				if(this->txFifo.empty()) this->threPending = true;
			}
		}
		if(due(this->rxEnd))
		{
			this->rxEnd = -1;
			this->rxFreeAt = t;
			this->_receive(this->rxShift, t);
		}
		if(this->rxEnd < 0 && !this->toDte.empty() && this->_rxAllowed() && this->_charCycles()
			&& std::max(this->toDte.front().first, this->rxFreeAt) <= t)
		{
			this->rxShift = this->toDte.front().second;
			this->toDte.pop_front();
			this->rxEnd = t + this->_charCycles();
		}
		if(due(this->rxTimeoutAt))
		{
			this->rxTimeoutAt = -1;
			this->rxTimedOut = !this->rxFifo.empty();
		}
		if(due(this->dialAt))
		{
			this->dialAt = -1;
			const auto& take = this->mode == ANSWERING ? this->lineAnswer : this->lineDial;
			if(take && take())
			{
				this->_online(t);
				this->_sayConnect(t);
			}
			else
			{
				this->mode = COMMAND;
				this->_say("NO CARRIER", RESULT_NO_CARRIER, t);
			}
		}
		if(due(this->ringCountAt))
		{
			this->ringCountAt = -1;
			this->s[S_RINGS] = 0;
		}
		if(due(this->callerLookAt)) this->_lookForCaller(t);
		if(due(this->ringEdgeAt))
		{
			if(this->ringOn)
			{
				this->ringOn = false;
				this->ringEdgeAt = t + this->_ms(RING_OFF_MS);
			}
			else if(this->lineRinging && this->lineRinging()) this->_ring(t);
			else this->_stopRinging();
		}
		if(due(this->pollAt))
		{
			// The line is looked at once a byte time of the line. When the far end's bytes reach the host is the
			// host's time; from there on they go at the line's rate and lag, in the machine's.
			this->pollAt = t + this->_lineCycles();
			std::string bytes;
			if(this->fromPeer.size() < LINE_AHEAD && this->lostAt < 0
				&& (!this->lineReceive || !this->lineReceive(bytes)))
				this->lostAt = std::max(this->lineRxFree, t) + this->_ms(this->lagMs);
			for(char c : bytes)
			{
				this->lineRxFree = std::max(this->lineRxFree, t) + this->_lineCycles();
				this->_toLine(this->fromPeer, this->lineRxFree, static_cast<uint8_t>(c));
			}
		}
		if(this->mode == ONLINE && !this->fromPeer.empty() && this->fromPeer.front().first <= t)
		{
			this->toDte.push_back({ t, this->fromPeer.front().second });
			this->fromPeer.pop_front();
		}
		if(!this->toPeer.empty() && this->toPeer.front().first <= t)
		{
			if(this->lineSend) this->lineSend(this->toPeer.front().second);
			this->toPeer.pop_front();
		}
		if(due(this->escapeAt))
		{
			this->escapeAt = -1;
			this->escapeCount = 0;
			this->mode = ONLINE_COMMAND;
			this->commandLine.clear();
			this->_say("OK", RESULT_OK, t);
		}
		if(due(this->dtrDropAt))
		{
			// DTR low for longer than S25 (AT&Dn): 1 back to command mode, 2 hang up, 3 hang up and reset.
			//? Whether a result code follows a hang up by DTR is not in the sources: none.
			this->dtrDropAt = -1;
			if(this->dtrMode == 1) { this->mode = ONLINE_COMMAND; this->_say("OK", RESULT_OK, t); }
			else { this->_hangUp(); if(this->dtrMode == 3) this->_factoryProfile(); }
		}
		// The carrier is lost once what the far end sent before going has arrived.
		if(due(this->lostAt) && (this->fromPeer.empty() || this->mode != ONLINE))
		{
			this->_hangUp();
			this->_say("NO CARRIER", RESULT_NO_CARRIER, t);
		}
		else if(due(this->lostAt))
			this->lostAt = std::max({ t + 1, this->fromPeer.front().first, this->fromPeer.back().first });
		this->_updateMsr();
		this->_updateInterrupt();
	}
	this->clockAt = std::max(this->clockAt, now);
}

uint8_t NetLink::read(int reg, int64_t now, uint32_t hz)
{
	this->run(now, hz);
	uint8_t value = 0;
	switch(reg)
	{
		case REG_DATA:
			if(this->lcr & LCR_DLAB) return this->dll;
			if(!this->rxFifo.empty())
			{
				value = this->rxFifo.front();
				this->rxFifo.pop_front();
			}
			//? What an empty receiver's read gives isn't in the data sheet: 0.
			this->rxTimedOut = false;
			this->rxTimeoutAt = this->_fifoOn() && !this->rxFifo.empty() ? this->clockAt + TIMEOUT_CHARS * this->_charCycles() : -1;
			break;
		case REG_IER:
			return (this->lcr & LCR_DLAB) ? this->dlm : this->ier;
		case REG_IIR:
		{
			const uint8_t source = this->_iirSource();
			if(source == IIR_THRE) this->threPending = false;
			value = static_cast<uint8_t>(source | (this->_fifoOn() ? IIR_FIFOS : 0));
			break;
		}
		case REG_LCR: return this->lcr;
		case REG_MCR: return this->mcr;
		case REG_LSR:
			value = static_cast<uint8_t>((this->rxFifo.empty() ? 0 : LSR_DR) | (this->overrun ? LSR_OE : 0)
				| (this->txFifo.empty() ? LSR_THRE : 0) | (this->txFifo.empty() && this->txEnd < 0 ? LSR_TEMT : 0));
			this->overrun = false;
			break;
		case REG_MSR:
			value = this->msr;
			this->msr &= MSR_LINES;
			break;
		default: return this->scr;
	}
	this->_updateInterrupt();
	return value;
}

void NetLink::write(int reg, uint8_t value, int64_t now, uint32_t hz)
{
	this->run(now, hz);
	switch(reg)
	{
		case REG_DATA:
		{
			if(this->lcr & LCR_DLAB) { this->dll = value; break; }
			this->threPending = false;
			const int64_t cycles = this->_charCycles();
			if(this->txEnd < 0 && this->txFifo.empty() && cycles)
			{
				// Straight into the shift register: the holding register is empty again at once.
				this->txShift = value;
				this->txEnd = this->clockAt + cycles;
				this->threPending = true;
			}
			else if(!this->_fifoOn()) this->txFifo.assign(1, value);
			// A full FIFO takes no more: the character is lost.
			else if(this->txFifo.size() < FIFO_BYTES) this->txFifo.push_back(value);
			break;
		}
		case REG_IER:
			if(this->lcr & LCR_DLAB) { this->dlm = value; break; }
			// Enabling the THRE interrupt with the register empty raises it.
			if((value & IER_THRE) && !(this->ier & IER_THRE) && this->txFifo.empty()) this->threPending = true;
			this->ier = value & IER_MASK;
			break;
		case REG_IIR:
		{
			// FCR. Turning the FIFOs on or off empties them; the other bits count only with bit 0.
			const bool enable = (value & FCR_ENABLE) != 0;
			if(enable != this->_fifoOn() || (enable && (value & FCR_CLEAR_RX))) { this->rxFifo.clear(); this->rxTimedOut = false; this->rxTimeoutAt = -1; }
			if(enable != this->_fifoOn() || (enable && (value & FCR_CLEAR_TX))) this->txFifo.clear();
			this->fcr = enable ? value & (FCR_ENABLE | FCR_TRIGGER) : 0;
			break;
		}
		case REG_LCR: this->lcr = value; break;
		case REG_MCR:
		{
			const uint8_t before = this->mcr;
			this->mcr = value & MCR_MASK;
			if((before & MCR_DTR) && !(this->mcr & MCR_DTR) && this->dtrMode && (this->mode == ONLINE || this->mode == ONLINE_COMMAND))
				this->dtrDropAt = this->clockAt + this->_ms(this->s[S_DTR_TIME] * DTR_UNIT_MS);
			if(this->mcr & MCR_DTR) this->dtrDropAt = -1;
			// What waited for RTS goes from now.
			this->rxFreeAt = std::max(this->rxFreeAt, this->clockAt);
			break;
		}
		case REG_SCR: this->scr = value; break;
		default: break;   // LSR and MSR are read only
	}
	this->_updateMsr();
	this->_updateInterrupt();
}

// Everything that changes while the machine runs. lineRate, lagMs and the line's functions are the host's. A state
// taken in a call goes on over whatever line the host holds when it is loaded: with none connected, the next look at
// the line finds it gone, and the program gets NO CARRIER.
void NetLink::serialize(StateIo& io)
{
	io.tag("netlink");
	io.io(this->on);
	io.io(this->ier); io.io(this->fcr); io.io(this->lcr); io.io(this->mcr); io.io(this->scr); io.io(this->dll); io.io(this->dlm);
	io.io(this->overrun); io.io(this->threPending); io.io(this->rxTimedOut);
	io.io(this->msr);
	io.ioMax(this->rxFifo, FIFO_BYTES, "modem's receive FIFO"); io.ioMax(this->txFifo, FIFO_BYTES, "modem's send FIFO");
	io.io(this->txShift); io.io(this->rxShift);
	io.io(this->txEnd); io.io(this->rxEnd); io.io(this->rxFreeAt); io.io(this->rxTimeoutAt);
	io.io(this->intrLevel); io.io(this->intrRose);
	io.io(this->mode);
	io.io(this->s);
	io.io(this->echo); io.io(this->verbose); io.io(this->quiet); io.io(this->resultSet); io.io(this->dcdMode);
	io.io(this->dtrMode); io.io(this->flow); io.io(this->connectMode); io.io(this->lastS);
	io.io(this->commandLine); io.io(this->lastCommand);
	io.io(this->toDte); io.io(this->toPeer);
	io.ioMax(this->fromPeer, LINE_AHEAD - 1 + LINE_RECEIVE_MAX, "modem's bytes from the line");
	io.io(this->lineTxFree); io.io(this->lineRxFree);
	io.io(this->dialAt); io.io(this->pollAt); io.io(this->escapeAt); io.io(this->dtrDropAt); io.io(this->lostAt);
	io.io(this->lastDteByte);
	io.io(this->escapeCount);
	io.io(this->callerLookAt); io.io(this->ringEdgeAt); io.io(this->ringCountAt); io.io(this->ringOn);
	io.io(this->clockAt); io.io(this->clockRate);
	if(io.loading) this->_checkLoaded(io);
}

// A state is a file players pass around (#131): what it loads must be something this code can have saved. Each limit is
// the code's own, at the fastest clock, the slowest line and the longest lag, so a state saved under any of them loads.
// The S registers and ATX, ATW, AT&D and AT&K take any byte. The bytes waiting for the UART and those going to the
// line have no limit: a program that lowers RTS, or writes faster than the line, fills them as far as it goes on.
void NetLink::_checkLoaded(StateIo& io) const
{
	io.require(this->ier <= IER_MASK, "modem's IER");
	io.require((this->fcr & ~(FCR_ENABLE | FCR_TRIGGER)) == 0 && (this->_fifoOn() || this->fcr == 0), "modem's FCR");
	io.require(this->mcr <= MCR_MASK, "modem's MCR");
	const size_t fifo = this->_fifoOn() ? FIFO_BYTES : 1;
	io.require(this->rxFifo.size() <= fifo, "modem's receive FIFO");
	io.require(this->txFifo.size() <= fifo, "modem's send FIFO");
	io.require(this->mode <= ANSWERING, "modem's mode");
	io.require(this->echo <= 1, "modem's ATE");
	io.require(this->verbose <= 1, "modem's ATV");
	io.require(this->quiet <= 1, "modem's ATQ");
	io.require(this->dcdMode <= 1, "modem's AT&C");
	io.require(this->commandLine.size() <= COMMAND_MAX, "modem's command line");
	io.require(this->lastCommand.size() + 2 <= COMMAND_MAX, "modem's last command");
	io.require(this->escapeCount <= ESCAPE_CHARS, "modem's escape count");
	io.require(this->clockRate <= MAX_CLOCK_HZ && (!this->on || this->clockRate != 0), "modem's clock rate");

	// Times. No sum of a clock in range and a distance below overflows.
	const int64_t now = this->clockAt;
	io.require(now >= 0 && now <= std::numeric_limits<int64_t>::max() / 4, "modem's clock");
	const auto ms = [](int64_t n) { return MAX_CLOCK_HZ * n / MS_PER_SECOND; };
	const int64_t character = MAX_CLOCK_HZ * MAX_CHAR_HALF_BITS * MAX_DIVISOR / (2 * BAUD_AT_DIVISOR_1) + 1;
	const int64_t lineByte = MAX_CLOCK_HZ * LINE_BITS_PER_BYTE / MIN_LINE_RATE + 1;
	const int64_t lag = ms(MAX_LAG_MS);
	// The line can be busy ahead of the clock by the bytes it still holds: what one look at it found, and no more
	// than LINE_AHEAD before that look; toward the far end, every byte not yet sent.
	const int64_t farIn = static_cast<int64_t>(LINE_AHEAD + LINE_RECEIVE_MAX) * lineByte + lag;
	const int64_t farOut = static_cast<int64_t>(this->toPeer.size() + 1) * lineByte + lag;
	// A timer is off (-1) or between the clock and the furthest the code sets it.
	const auto timer = [&io, now](int64_t at, int64_t most, const char* field)
	{
		io.require(at == -1 || (at >= now && at - now <= most), field);
	};
	timer(this->txEnd, character, "modem's send time");
	timer(this->rxEnd, character, "modem's receive time");
	timer(this->rxTimeoutAt, TIMEOUT_CHARS * character, "modem's time-out");
	timer(this->dialAt, 2 * lag, "modem's dial time");
	timer(this->pollAt, lineByte, "modem's line look");
	timer(this->escapeAt, ms(MAX_S_VALUE * GUARD_UNIT_MS), "modem's escape time");
	timer(this->dtrDropAt, ms(MAX_S_VALUE * DTR_UNIT_MS), "modem's DTR time");
	timer(this->lostAt, farIn, "modem's carrier loss");
	timer(this->callerLookAt, ms(CALLER_LOOK_MS), "modem's look for a caller");
	io.require(!this->on || this->callerLookAt >= 0, "modem's look for a caller");
	timer(this->ringEdgeAt, ms(RING_OFF_MS), "modem's ringing");
	io.require(!this->ringOn || this->ringEdgeAt >= 0, "modem's ring signal");
	timer(this->ringCountAt, ms(RING_COUNT_MS), "modem's ring count");
	io.require(this->rxFreeAt >= 0 && this->rxFreeAt <= now, "modem's receiver time");
	io.require(this->lastDteByte >= 0 && this->lastDteByte <= now, "modem's last byte time");
	io.require(this->lineTxFree >= 0 && this->lineTxFree <= now + farOut, "modem's line time out");
	io.require(this->lineRxFree >= 0 && this->lineRxFree <= now + farIn, "modem's line time in");
	// The queues are queues: their times don't go back.
	const auto ordered = [&io](const Timed& queue, int64_t most, const char* field)
	{
		int64_t last = 0;
		for(const auto& byte : queue)
		{
			io.require(byte.first >= last && byte.first <= most, field);
			last = byte.first;
		}
	};
	ordered(this->toDte, now, "modem's bytes for the UART");
	ordered(this->toPeer, now + farOut, "modem's bytes to the line");
	ordered(this->fromPeer, now + farIn, "modem's bytes from the line");
}

} // namespace saturn
