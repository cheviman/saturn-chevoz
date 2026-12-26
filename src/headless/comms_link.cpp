/**
 *    Name:         comms_link.cpp
 *    Description:  The PC side of the Action Replay's Comms Link over TCP (#317; comms_link.h).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */

#include "headless/comms_link.h"

namespace saturn
{

// How often, at most, an empty link asks the socket for more, in the host's time: a program waiting on STATUS reads
// it over and over, and a system call at each read would slow the run. The host's cost alone, no figure of the card's.
static constexpr std::chrono::microseconds POLL_EVERY(100);

bool CommsLink::listen(uint16_t port)
{
	return this->socket.listen("127.0.0.1", port);
}

bool CommsLink::fromPc(uint8_t& byte)
{
	if(this->taken == this->received.size())
	{
		if(this->gone) return false;
		const auto now = std::chrono::steady_clock::now();
		if(now - this->polled < POLL_EVERY) return false;
		this->polled = now;
		this->received.clear();
		this->taken = 0;
		const int n = this->socket.receive(this->received, 0);
		if(n < 0) this->gone = true;
		if(n <= 0) return false;
	}
	byte = static_cast<uint8_t>(this->received[this->taken++]);
	return true;
}

void CommsLink::toPc(uint8_t byte)
{
	// A PC program that has gone takes nothing more: what it sent before going is still delivered.
	this->socket.send(std::string(1, static_cast<char>(byte)));
}

} // namespace saturn
