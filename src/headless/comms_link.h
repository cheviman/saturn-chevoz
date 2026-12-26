/**
 *    Name:         comms_link.h
 *    Description:  The PC side of the Action Replay's Comms Link (chevoz_headless --comms-link, #317): a PC program
 *                  connected over TCP on 127.0.0.1 is the other end of the card. The bytes it sends are what the PC
 *                  writes to the card; the bytes it receives are what the Saturn writes to OUTPUT.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include "debug/gdb_socket.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace saturn
{

class CommsLink
{
public:
	// Listens on 127.0.0.1:port (0: the system picks one, which port() gives), and no other address.
	bool listen(uint16_t port);
	uint16_t port() const { return this->socket.port(); }
	// Blocks until the PC program connects.
	bool accept() { return this->socket.accept(); }
	const std::string& error() const { return this->socket.error(); }

	// The next byte the PC program sent, in order; false while none has come. Never blocks.
	bool fromPc(uint8_t& byte);
	// A byte the Saturn wrote to OUTPUT, to the PC program. Dropped once it has gone.
	void toPc(uint8_t byte);

private:
	// The socket the gdb stub serves on (debug/gdb_socket.h): one client, nothing of gdb's in it.
	debug::GdbSocket socket;
	std::string received;
	size_t taken = 0;
	bool gone = false;
	std::chrono::steady_clock::time_point polled;
};

} // namespace saturn
