/**
 *    Name:         se_live_channel.h
 *    Description:  The local stream Saturn Explorer's live tap (#34) is served on: a named pipe on Windows, a Unix domain
 *                  socket on Linux and macOS, behind the same calls. One client at a time, as Saturn Explorer's live
 *                  driver opens one connection; when it goes, the next one is taken.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace saturn
{
namespace debug
{
	// The endpoint Saturn Explorer v1.4's live driver opens when it is not told another (SeLiveProtocol.h at tag v1.4
	// of NoahSteam/RomHackingTools: SE_LIVE_DEFAULT_PIPE_NAME and SE_LIVE_DEFAULT_SOCK_PATH).
	const char* seLiveDefaultEndpoint();

	// The listening end and the one client it took. Not copyable; closes both when destroyed. Every call that can fail
	// returns false (or -1) and leaves the reason in error().
	//
	// Who may connect: the protocol has no handshake and no token (SeLiveProtocol.h, "What connecting to this endpoint
	// grants"), so the transport is the whole of the access control. The pipe refuses remote clients
	// (PIPE_REJECT_REMOTE_CLIENTS: a named pipe is otherwise reachable over SMB), and the socket file is made the
	// user's alone (0600).
	class SeLiveChannel
	{
	public:
		SeLiveChannel();
		~SeLiveChannel();
		SeLiveChannel(const SeLiveChannel&) = delete;
		SeLiveChannel& operator=(const SeLiveChannel&) = delete;

		// Opens the endpoint: on Windows a pipe name (\\.\pipe\...), elsewhere a socket path. Refused when another
		// process serves it already (a second emulator on the same endpoint would split the client's requests); a
		// socket file nobody answers on (a server that died) is replaced.
		bool listen(const std::string& endpoint);
		// Takes a waiting client, if one is there within `timeoutMs` (0: doesn't wait). True when a client is connected
		// now (taken now or before).
		bool accept(int timeoutMs);
		bool connected() const;
		// Appends to `out` what the client sent, waiting up to `timeoutMs` (0: doesn't wait) for the first byte.
		// Returns the bytes read, 0 when none came in time, -1 when the client is gone (it is let go: accept takes the
		// next).
		int receive(std::vector<uint8_t>& out, int timeoutMs);
		// Sends every byte. A client that takes nothing for `stallMs` is let go, as one that is gone: a viewer that
		// stopped reading must not hold the emulator. False when it was let go.
		bool send(const uint8_t* bytes, size_t length, int stallMs = 10000);
		// Lets the client go; the endpoint keeps listening.
		void drop();
		const std::string& error() const { return error_; }

	private:
		void close();

		std::string endpoint_;
		std::string error_;
#ifdef _WIN32
		void* pipe_ = nullptr;          // the pipe's one instance (HANDLE); null when not listening
		void* connectEvent_ = nullptr;  // signalled when ConnectNamedPipe completes
		void* connectOverlapped_ = nullptr;   // ConnectNamedPipe's OVERLAPPED, alive while it is pending
		void* readEvent_ = nullptr;     // the read's overlapped event
		void* writeEvent_ = nullptr;    // the writes'
		void* readOverlapped_ = nullptr;
		std::vector<uint8_t> readBuffer_;   // where the pending read puts its bytes
		bool reading_ = false;          // a ReadFile is pending
		bool connecting_ = false;       // a ConnectNamedPipe is pending
		bool client_ = false;
#else
		int listener_ = -1;
		int client_ = -1;
#endif
	};
}
}
