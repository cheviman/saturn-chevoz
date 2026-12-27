/**
 *    Name:         gdb_socket.h
 *    Description:  The TCP socket the gdb remote stub (cheviman/saturn-fullset#688) serves on: one listening socket and one client, with
 *                  Winsock on Windows and BSD sockets on Linux and macOS behind the same calls.
 *    Version:      0.1.1
 *    Created:      12-12-2026
 *    Modified:     26-12-2026 (0.1.1: #348, a client taken and written to without waiting), 12-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace saturn
{
namespace debug
{
	// One listening socket and, after accept(), the one client it took. Not copyable; closes both when destroyed.
	// Every call returns false (or -1) on failure and leaves the reason in error().
	class GdbSocket
	{
	public:
		GdbSocket();
		~GdbSocket();
		GdbSocket(const GdbSocket&) = delete;
		GdbSocket& operator=(const GdbSocket&) = delete;

		// Binds and listens on host:port (host a numeric IPv4 address; port 0 lets the system pick one, which port()
		// then gives). Only the address given is listened on: 127.0.0.1 by default keeps the stub off the network.
		bool listen(const std::string& host, uint16_t port);
		uint16_t port() const { return port_; }
		// Blocks until a client connects, then stops listening: the stub serves one client.
		bool accept();
		// Connects to host:port (host a numeric IPv4 address) instead of listening, within `timeoutMs`; send() and
		// receive() then speak to that server, and a send it doesn't take in that time fails. debug/annotator.h's.
		bool connect(const std::string& host, uint16_t port, int timeoutMs);
		// Takes a waiting client if there is one and there is none yet, without waiting, and goes on listening (#348,
		// debug/sci_serial.h): true when one came. The socket it gives doesn't block in sendSome.
		bool pollAccept();
		bool connected() const { return client_ != -1; }
		// Sends what the client takes now of `size` bytes: how many, 0 when none, -1 when the client is gone.
		int sendSome(const char* bytes, size_t size);
		// Closes the client, the listener staying.
		void dropClient();
		// Sends every byte. False when the client is gone.
		bool send(const std::string& bytes);
		// Waits up to `timeoutMs` (0: doesn't wait, -1: forever) for bytes from the client and appends what came to
		// `out`. Returns the number of bytes read, 0 when none came in time, -1 when the client is gone or failed.
		int receive(std::string& out, int timeoutMs);
		void close();
		const std::string& error() const { return error_; }

	private:
		intptr_t listener_ = -1;    // a SOCKET on Windows, an int elsewhere; -1 when none
		intptr_t client_ = -1;
		uint16_t port_ = 0;
		std::string error_;
	};
}
}
