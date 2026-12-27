/**
 *    Name:         gdb_socket.cpp
 *    Description:  The gdb remote stub's TCP socket (cheviman/saturn-fullset#688): Winsock on Windows, BSD sockets on Linux and macOS.
 *    Version:      0.1.1
 *    Created:      12-12-2026
 *    Modified:     26-12-2026 (0.1.1: #348, a client taken and written to without waiting), 12-12-2026
 *    Author:       Sebastian Toyos
 */

#include "debug/gdb_socket.h"

#include <cstring>

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>

#ifdef _MSC_VER
#pragma comment(lib, "Ws2_32.lib")
#endif

#else

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <sys/select.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>

#endif

namespace saturn
{
namespace debug
{

#ifdef _WIN32
// WSAStartup is process-wide and reference counted: one startup in the
// constructor, one cleanup in the destructor, both unconditional.
static void closeSocket(intptr_t s)
{
	if(s != -1)
	{
		::closesocket(static_cast<SOCKET>(s));
	}
}

static std::string lastError(const char* what)
{
	return std::string(what) + ": " + std::to_string(::WSAGetLastError());
}
#else
static void closeSocket(intptr_t s)
{
	if(s != -1)
	{
		::close(static_cast<int>(s));
	}
}

static std::string lastError(const char* what)
{
	return std::string(what) + ": " + std::string(std::strerror(errno));
}
#endif

GdbSocket::GdbSocket()
{
#ifdef _WIN32
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
}

GdbSocket::~GdbSocket()
{
	close();
#ifdef _WIN32
	WSACleanup();
#endif
}

bool GdbSocket::listen(const std::string& host, uint16_t port)
{
	error_.clear();

	// AF_INET/SOCK_STREAM: gdb speaks IPv4 TCP.
	intptr_t s = static_cast<intptr_t>(::socket(AF_INET, SOCK_STREAM, 0));
#ifdef _WIN32
	if(s == static_cast<intptr_t>(INVALID_SOCKET))
	{
#else
	if(s == -1)
	{
#endif
		error_ = lastError("socket");
		return false;
	}

	// Rebind after a crashed stub must not fail; on Windows SO_REUSEADDR
	// would let a second process steal the port, so use the exclusive
	// option there instead.
	{
		int yes = 1;
#ifdef _WIN32
		::setsockopt(static_cast<SOCKET>(s), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
			reinterpret_cast<const char*>(&yes), sizeof(yes));
#else
		::setsockopt(static_cast<int>(s), SOL_SOCKET, SO_REUSEADDR,
			&yes, sizeof(yes));
#endif
	}

	struct sockaddr_in addr;
	std::memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	// gdb is started with a dotted quad host, so require one.
	if(::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1)
	{
		error_ = "not a numeric IPv4 address: " + host;
		closeSocket(s);
		return false;
	}
	addr.sin_port = htons(port);

#ifdef _WIN32
	if(::bind(static_cast<SOCKET>(s), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
	{
#else
	if(::bind(static_cast<int>(s), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0)
	{
#endif
		error_ = lastError("bind");
		closeSocket(s);
		return false;
	}

	// Backlog 1: only one gdb connects at a time.
#ifdef _WIN32
	if(::listen(static_cast<SOCKET>(s), 1) == SOCKET_ERROR)
	{
#else
	if(::listen(static_cast<int>(s), 1) != 0)
	{
#endif
		error_ = lastError("listen");
		closeSocket(s);
		return false;
	}

	// Report the port actually bound: the caller may have asked for 0.
	struct sockaddr_in bound;
	std::memset(&bound, 0, sizeof(bound));
#ifdef _WIN32
	// Winsock takes the length as int, BSD sockets as socklen_t.
	int len = static_cast<int>(sizeof(bound));
	if(::getsockname(static_cast<SOCKET>(s), reinterpret_cast<struct sockaddr*>(&bound), &len) == 0)
	{
#else
	socklen_t len = static_cast<socklen_t>(sizeof(bound));
	if(::getsockname(static_cast<int>(s), reinterpret_cast<struct sockaddr*>(&bound), &len) == 0)
	{
#endif
		port_ = ntohs(bound.sin_port);
	}

	listener_ = s;
	return true;
}

bool GdbSocket::accept()
{
	error_.clear();
	if(listener_ == -1)
	{
		error_ = "not listening";
		return false;
	}

	// Blocking accept: the stub has nothing to do until gdb connects.
#ifdef _WIN32
	intptr_t c = static_cast<intptr_t>(::accept(static_cast<SOCKET>(listener_), nullptr, nullptr));
	if(c == static_cast<intptr_t>(INVALID_SOCKET))
	{
#else
	intptr_t c = static_cast<intptr_t>(::accept(static_cast<int>(listener_), nullptr, nullptr));
	if(c == -1)
	{
#endif
		error_ = lastError("accept");
		return false;
	}

	// gdb's packets are small and answered one by one: Nagle would delay
	// each one waiting for the previous acknowledgement.
	{
		int yes = 1;
#ifdef _WIN32
		::setsockopt(static_cast<SOCKET>(c), IPPROTO_TCP, TCP_NODELAY,
			reinterpret_cast<const char*>(&yes), sizeof(yes));
#else
		::setsockopt(static_cast<int>(c), IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
#ifdef SO_NOSIGPIPE
		// macOS has no MSG_NOSIGNAL: a closed client would raise SIGPIPE.
		::setsockopt(static_cast<int>(c), SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
#endif
	}

	closeSocket(listener_);
	listener_ = -1;
	client_ = c;
	return true;
}

bool GdbSocket::pollAccept()
{
	if(listener_ == -1 || client_ != -1) return false;
	fd_set waiting;
	FD_ZERO(&waiting);
	struct timeval now = { 0, 0 };
#ifdef _WIN32
	FD_SET(static_cast<SOCKET>(listener_), &waiting);
	if(::select(0, &waiting, nullptr, nullptr, &now) != 1) return false;
	const SOCKET c = ::accept(static_cast<SOCKET>(listener_), nullptr, nullptr);
	if(c == INVALID_SOCKET) return false;
	u_long yes = 1;
	::ioctlsocket(c, FIONBIO, &yes);
#else
	FD_SET(static_cast<int>(listener_), &waiting);
	if(::select(static_cast<int>(listener_) + 1, &waiting, nullptr, nullptr, &now) != 1) return false;
	const int c = ::accept(static_cast<int>(listener_), nullptr, nullptr);
	if(c == -1) return false;
	::fcntl(c, F_SETFL, ::fcntl(c, F_GETFL, 0) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
	{
		int on = 1;
		::setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
	}
#endif
#endif
	client_ = static_cast<intptr_t>(c);
	return true;
}

int GdbSocket::sendSome(const char* bytes, size_t size)
{
	if(client_ == -1) return -1;
#ifdef _WIN32
	const int n = ::send(static_cast<SOCKET>(client_), bytes, static_cast<int>(size), 0);
	if(n >= 0) return n;
	if(::WSAGetLastError() == WSAEWOULDBLOCK) return 0;
#else
#ifdef MSG_NOSIGNAL
	const int n = static_cast<int>(::send(static_cast<int>(client_), bytes, size, MSG_NOSIGNAL));
#else
	const int n = static_cast<int>(::send(static_cast<int>(client_), bytes, size, 0));
#endif
	if(n >= 0) return n;
	if(errno == EAGAIN || errno == EWOULDBLOCK) return 0;
#endif
	error_ = lastError("send");
	return -1;
}

void GdbSocket::dropClient()
{
	closeSocket(client_);
	client_ = -1;
}

bool GdbSocket::connect(const std::string& host, uint16_t port, int timeoutMs)
{
	error_.clear();
	close();
	struct sockaddr_in addr;
	std::memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	if(::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1)
	{
		error_ = "not a numeric IPv4 address: " + host;
		return false;
	}
	addr.sin_port = htons(port);
	intptr_t s = static_cast<intptr_t>(::socket(AF_INET, SOCK_STREAM, 0));
#ifdef _WIN32
	if(s == static_cast<intptr_t>(INVALID_SOCKET)) { error_ = lastError("socket"); return false; }
	const DWORD limit = static_cast<DWORD>(timeoutMs);
	::setsockopt(static_cast<SOCKET>(s), SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&limit), sizeof(limit));
	const bool connected = ::connect(static_cast<SOCKET>(s), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0;
#else
	if(s == -1) { error_ = lastError("socket"); return false; }
	struct timeval limit;
	limit.tv_sec = timeoutMs / 1000;
	limit.tv_usec = (timeoutMs % 1000) * 1000;
	::setsockopt(static_cast<int>(s), SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
#ifdef SO_NOSIGPIPE
	{
		int yes = 1;
		::setsockopt(static_cast<int>(s), SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
	}
#endif
	const bool connected = ::connect(static_cast<int>(s), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0;
#endif
	if(!connected)
	{
		error_ = lastError("connect");
		closeSocket(s);
		return false;
	}
	client_ = s;
	port_ = port;
	return true;
}

bool GdbSocket::send(const std::string& bytes)
{
	if(client_ == -1)
	{
		error_ = "no client";
		return false;
	}

	const char* p = bytes.data();
	size_t left = bytes.size();
	while(left > 0)
	{
#ifdef _WIN32
		int n = ::send(static_cast<SOCKET>(client_), p, static_cast<int>(left), 0);
#else
#ifdef MSG_NOSIGNAL
		// A client that went away must not kill the stub with SIGPIPE.
		int n = ::send(static_cast<int>(client_), p, left, MSG_NOSIGNAL);
#else
		int n = ::send(static_cast<int>(client_), p, left, 0);
#endif
#endif
		if(n <= 0)
		{
			error_ = lastError("send");
			return false;
		}
		p += n;
		left -= static_cast<size_t>(n);
	}
	return true;
}

int GdbSocket::receive(std::string& out, int timeoutMs)
{
	if(client_ == -1)
	{
		error_ = "no client";
		return -1;
	}

	fd_set readfds;
	FD_ZERO(&readfds);
#ifdef _WIN32
	FD_SET(static_cast<SOCKET>(client_), &readfds);
#else
	FD_SET(static_cast<int>(client_), &readfds);
#endif

	struct timeval tv;
	struct timeval* ptv = nullptr;
	if(timeoutMs >= 0)
	{
		tv.tv_sec = timeoutMs / 1000;
		tv.tv_usec = (timeoutMs % 1000) * 1000;
		ptv = &tv;
	}

	// select() waits for the packet; a negative timeout means wait forever.
	int r;
#ifdef _WIN32
	// Windows ignores the first argument; it must still be an int.
	r = ::select(0, &readfds, nullptr, nullptr, ptv);
#else
	r = ::select(static_cast<int>(client_) + 1, &readfds, nullptr, nullptr, ptv);
#endif
	if(r == 0)
	{
		return 0;  // timed out
	}
	if(r < 0)
	{
		error_ = lastError("select");
		return -1;
	}

	char buf[4096];
#ifdef _WIN32
	int n = ::recv(static_cast<SOCKET>(client_), buf, static_cast<int>(sizeof(buf)), 0);
#else
	int n = ::recv(static_cast<int>(client_), buf, sizeof(buf), 0);
#endif
	if(n == 0)
	{
		error_ = "the client closed the connection";
		return -1;
	}
	if(n < 0)
	{
		error_ = lastError("recv");
		return -1;
	}

	out.append(buf, static_cast<size_t>(n));
	return n;
}

void GdbSocket::close()
{
	closeSocket(client_);
	client_ = -1;
	closeSocket(listener_);
	listener_ = -1;
}

}
}
