/**
 *    Name:         se_live_channel.cpp
 *    Description:  Saturn Explorer's live tap's stream (#34): a named pipe on Windows, a Unix domain socket on Linux and
 *                  macOS.
 *    Version:      0.1.2
 *    Created:      21-12-2026
 *    Modified:     27-12-2026 (0.1.2: arguments and paths as UTF-8, #356), 21-12-2026 (0.1.1: #34, the pipe is the user's alone, as the socket's 0600)
 *    Author:       Sebastian Toyos
 */

#include "debug/se_live_channel.h"
#include "machine/host_text.h"

#include <cstring>

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>

#else

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>

#endif

namespace saturn
{
namespace debug
{
	namespace
	{
		// What one read takes at most: the largest request is a work RAM poke of 1 MiB (SE_LIVE_MAX_WRITE_BYTES).
		constexpr size_t READ_CHUNK = 64 * 1024;
	}

	const char* seLiveDefaultEndpoint()
	{
#ifdef _WIN32
		return "\\\\.\\pipe\\SaturnExplorer";
#else
		return "/tmp/saturn_explorer.sock";
#endif
	}

	SeLiveChannel::SeLiveChannel() {}

	SeLiveChannel::~SeLiveChannel() { close(); }

#ifdef _WIN32

	namespace
	{
		std::string lastError(const char* what)
		{
			const DWORD code = GetLastError();
			char text[256] = {};
			FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, text, sizeof(text), nullptr);
			std::string s = text;
			while(!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
			return std::string(what) + ": " + s + " (" + std::to_string(code) + ")";
		}

		// The pipe's buffers: the system's quota for the pipe, not a limit on a message (a reply of several MiB goes
		// through them as the client reads).
		constexpr DWORD PIPE_BUFFER = 1 << 20;

		// Waits for an overlapped operation on `pipe` up to `ms` (INFINITE allowed); on time out it is cancelled and
		// waited for, so the buffer it holds can be let go. True when it completed, with its bytes in `got`.
		// The pipe's DACL: all access for the user running chevoz and nobody else, protected from inheritance. Windows's
		// default DACL for a pipe gives Everyone and Anonymous read access; the socket on Linux and macOS is 0600, and
		// the pipe is made the same. Empty when the token can't be read: then listen refuses to serve.
		std::string ownerOnly()
		{
			HANDLE token = nullptr;
			if(!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return std::string();
			DWORD size = 0;
			GetTokenInformation(token, TokenUser, nullptr, 0, &size);
			std::vector<uint8_t> buffer(size ? size : 1);
			std::string sddl;
			if(size && GetTokenInformation(token, TokenUser, buffer.data(), size, &size))
			{
				char* sid = nullptr;
				if(ConvertSidToStringSidA(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid))
				{
					sddl = std::string("D:P(A;;GA;;;") + sid + ")";
					LocalFree(sid);
				}
			}
			CloseHandle(token);
			return sddl;
		}

		bool finish(HANDLE pipe, OVERLAPPED& ov, DWORD ms, DWORD& got)
		{
			if(WaitForSingleObject(ov.hEvent, ms) != WAIT_OBJECT_0)
			{
				CancelIoEx(pipe, &ov);
				GetOverlappedResult(pipe, &ov, &got, TRUE);
				return false;
			}
			return GetOverlappedResult(pipe, &ov, &got, FALSE) != 0;
		}
	}

	bool SeLiveChannel::listen(const std::string& endpoint)
	{
		close();
		endpoint_ = endpoint;
		// One instance: a second emulator on the name fails here (FILE_FLAG_FIRST_PIPE_INSTANCE) instead of sharing the
		// client's requests with this one. Byte mode, as the client reads a stream (CreateFileA with no message mode).
		const std::string sddl = ownerOnly();
		PSECURITY_DESCRIPTOR descriptor = nullptr;
		if(sddl.empty() || !ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
		{
			error_ = lastError("can't make the pipe the user's alone");
			return false;
		}
		SECURITY_ATTRIBUTES attributes = { sizeof(attributes), descriptor, FALSE };
		HANDLE h = CreateNamedPipeW(pathFromUtf8(endpoint).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
			PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, PIPE_BUFFER, PIPE_BUFFER, 0, &attributes);
		LocalFree(descriptor);
		if(h == INVALID_HANDLE_VALUE) { error_ = lastError(("can't serve " + endpoint).c_str()); return false; }
		pipe_ = h;
		connectEvent_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
		readEvent_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
		writeEvent_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
		connectOverlapped_ = new OVERLAPPED();
		readOverlapped_ = new OVERLAPPED();
		if(!connectEvent_ || !readEvent_ || !writeEvent_) { error_ = lastError("CreateEvent"); close(); return false; }
		return true;
	}

	bool SeLiveChannel::accept(int timeoutMs)
	{
		if(!pipe_) return false;
		if(client_) return true;
		OVERLAPPED& ov = *static_cast<OVERLAPPED*>(connectOverlapped_);
		if(!connecting_)
		{
			std::memset(&ov, 0, sizeof(ov));
			ov.hEvent = connectEvent_;
			ResetEvent(connectEvent_);
			if(ConnectNamedPipe(pipe_, &ov)) { client_ = true; return true; }
			const DWORD e = GetLastError();
			if(e == ERROR_PIPE_CONNECTED) { client_ = true; return true; }   // it came between CreateNamedPipe and here
			if(e != ERROR_IO_PENDING) { error_ = lastError("ConnectNamedPipe"); return false; }
			connecting_ = true;
		}
		if(WaitForSingleObject(connectEvent_, timeoutMs < 0 ? INFINITE : static_cast<DWORD>(timeoutMs)) != WAIT_OBJECT_0)
			return false;
		DWORD ignored = 0;
		connecting_ = false;
		if(!GetOverlappedResult(pipe_, &ov, &ignored, FALSE)) { error_ = lastError("ConnectNamedPipe"); DisconnectNamedPipe(pipe_); return false; }
		client_ = true;
		return true;
	}

	bool SeLiveChannel::connected() const { return client_; }

	int SeLiveChannel::receive(std::vector<uint8_t>& out, int timeoutMs)
	{
		if(!client_) return -1;
		// One overlapped read at a time, left pending across calls when nothing came in time: its event is what the
		// wait waits on (a sleep between peeks would wait the system timer's 15.6 ms, not 1 ms).
		OVERLAPPED& ov = *static_cast<OVERLAPPED*>(readOverlapped_);
		DWORD got = 0;
		if(!reading_)
		{
			std::memset(&ov, 0, sizeof(ov));
			ov.hEvent = readEvent_;
			ResetEvent(readEvent_);
			readBuffer_.resize(READ_CHUNK);
			if(!ReadFile(pipe_, readBuffer_.data(), static_cast<DWORD>(READ_CHUNK), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING)
			{
				error_ = lastError("client gone");
				drop();
				return -1;
			}
			reading_ = true;
		}
		if(WaitForSingleObject(readEvent_, timeoutMs < 0 ? INFINITE : static_cast<DWORD>(timeoutMs)) != WAIT_OBJECT_0) return 0;
		reading_ = false;
		if(!GetOverlappedResult(pipe_, &ov, &got, FALSE) || got == 0) { error_ = lastError("client gone"); drop(); return -1; }
		out.insert(out.end(), readBuffer_.begin(), readBuffer_.begin() + got);
		return static_cast<int>(got);
	}

	bool SeLiveChannel::send(const uint8_t* bytes, size_t length, int stallMs)
	{
		if(!client_) return false;
		size_t done = 0;
		while(done < length)
		{
			const size_t left = length - done;
			const DWORD chunk = left < PIPE_BUFFER ? static_cast<DWORD>(left) : PIPE_BUFFER;
			OVERLAPPED ov;
			std::memset(&ov, 0, sizeof(ov));
			ov.hEvent = writeEvent_;
			ResetEvent(writeEvent_);
			DWORD wrote = 0;
			bool ok = WriteFile(pipe_, bytes + done, chunk, &wrote, &ov) != 0;
			if(!ok && GetLastError() == ERROR_IO_PENDING) ok = finish(pipe_, ov, static_cast<DWORD>(stallMs), wrote);
			if(!ok || wrote == 0) { error_ = lastError("client gone or stalled"); drop(); return false; }
			done += wrote;
		}
		return true;
	}

	void SeLiveChannel::drop()
	{
		if(pipe_ && reading_)
		{
			// The pending read is cancelled and waited for: its buffer and OVERLAPPED are let go or used again after.
			DWORD ignored = 0;
			CancelIoEx(pipe_, static_cast<OVERLAPPED*>(readOverlapped_));
			GetOverlappedResult(pipe_, static_cast<OVERLAPPED*>(readOverlapped_), &ignored, TRUE);
		}
		if(pipe_ && (client_ || connecting_))
		{
			if(connecting_)
			{
				DWORD ignored = 0;
				CancelIoEx(pipe_, static_cast<OVERLAPPED*>(connectOverlapped_));
				GetOverlappedResult(pipe_, static_cast<OVERLAPPED*>(connectOverlapped_), &ignored, TRUE);
			}
			DisconnectNamedPipe(pipe_);
		}
		reading_ = false;
		client_ = false;
		connecting_ = false;
	}

	void SeLiveChannel::close()
	{
		drop();
		if(pipe_) { CloseHandle(pipe_); pipe_ = nullptr; }
		if(connectEvent_) { CloseHandle(connectEvent_); connectEvent_ = nullptr; }
		if(readEvent_) { CloseHandle(readEvent_); readEvent_ = nullptr; }
		if(writeEvent_) { CloseHandle(writeEvent_); writeEvent_ = nullptr; }
		delete static_cast<OVERLAPPED*>(connectOverlapped_);
		delete static_cast<OVERLAPPED*>(readOverlapped_);
		connectOverlapped_ = nullptr;
		readOverlapped_ = nullptr;
	}

#else

	namespace
	{
		std::string lastError(const std::string& what) { return what + ": " + std::strerror(errno); }

		bool socketAddress(const std::string& path, sockaddr_un& addr, std::string& error)
		{
			std::memset(&addr, 0, sizeof(addr));
			addr.sun_family = AF_UNIX;
			if(path.size() >= sizeof(addr.sun_path)) { error = path + ": longer than a socket path can be"; return false; }
			std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
			return true;
		}

		// A send that never raises SIGPIPE when the client has gone: the flag on Linux, the socket's option on macOS.
#ifdef MSG_NOSIGNAL
		constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#else
		constexpr int SEND_FLAGS = 0;
#endif
		void noSigpipe(int fd)
		{
#ifdef SO_NOSIGPIPE
			int on = 1;
			setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#else
			(void)fd;
#endif
		}
	}

	bool SeLiveChannel::listen(const std::string& endpoint)
	{
		close();
		endpoint_ = endpoint;
		sockaddr_un addr;
		if(!socketAddress(endpoint, addr, error_)) return false;
		// A socket file someone answers on is another server's: refused. One nobody answers on is a dead server's,
		// which a bind would trip on: it is removed.
		struct stat st;
		if(lstat(endpoint.c_str(), &st) == 0)
		{
			if(!S_ISSOCK(st.st_mode)) { error_ = endpoint + ": there and not a socket"; return false; }
			const int probe = ::socket(AF_UNIX, SOCK_STREAM, 0);
			const bool answered = probe >= 0 && ::connect(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
			if(probe >= 0) ::close(probe);
			if(answered) { error_ = endpoint + ": another server is serving it"; return false; }
			::unlink(endpoint.c_str());
		}
		listener_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
		if(listener_ < 0) { error_ = lastError("socket"); return false; }
		// The user's alone from its creation: the umask is narrowed around bind, then the mode is set again.
		const mode_t was = umask(0177);
		const int bound = ::bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
		umask(was);
		if(bound != 0) { error_ = lastError("can't serve " + endpoint); ::close(listener_); listener_ = -1; return false; }
		chmod(endpoint.c_str(), 0600);
		if(::listen(listener_, 1) != 0) { error_ = lastError("listen"); close(); return false; }
		return true;
	}

	bool SeLiveChannel::accept(int timeoutMs)
	{
		if(listener_ < 0) return false;
		if(client_ >= 0) return true;
		pollfd p = { listener_, POLLIN, 0 };
		if(::poll(&p, 1, timeoutMs) <= 0) return false;
		const int fd = ::accept(listener_, nullptr, nullptr);
		if(fd < 0) { error_ = lastError("accept"); return false; }
		noSigpipe(fd);
		client_ = fd;
		return true;
	}

	bool SeLiveChannel::connected() const { return client_ >= 0; }

	int SeLiveChannel::receive(std::vector<uint8_t>& out, int timeoutMs)
	{
		if(client_ < 0) return -1;
		pollfd p = { client_, POLLIN, 0 };
		const int ready = ::poll(&p, 1, timeoutMs);
		if(ready < 0) { if(errno == EINTR) return 0; error_ = lastError("poll"); drop(); return -1; }
		if(ready == 0) return 0;
		const size_t at = out.size();
		out.resize(at + READ_CHUNK);
		const ssize_t got = ::recv(client_, out.data() + at, READ_CHUNK, 0);
		if(got <= 0)
		{
			out.resize(at);
			if(got < 0 && errno == EINTR) return 0;
			error_ = got == 0 ? std::string("client closed the connection") : lastError("recv");
			drop();
			return -1;
		}
		out.resize(at + static_cast<size_t>(got));
		return static_cast<int>(got);
	}

	bool SeLiveChannel::send(const uint8_t* bytes, size_t length, int stallMs)
	{
		if(client_ < 0) return false;
		size_t done = 0;
		while(done < length)
		{
			pollfd p = { client_, POLLOUT, 0 };
			const int ready = ::poll(&p, 1, stallMs);
			if(ready < 0 && errno == EINTR) continue;
			if(ready <= 0) { error_ = "client stalled"; drop(); return false; }
			const ssize_t n = ::send(client_, bytes + done, length - done, SEND_FLAGS);
			if(n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
			if(n <= 0) { error_ = lastError("client gone"); drop(); return false; }
			done += static_cast<size_t>(n);
		}
		return true;
	}

	void SeLiveChannel::drop()
	{
		if(client_ >= 0) { ::close(client_); client_ = -1; }
	}

	void SeLiveChannel::close()
	{
		drop();
		if(listener_ >= 0)
		{
			::close(listener_);
			listener_ = -1;
			::unlink(endpoint_.c_str());
		}
	}

#endif
}
}
