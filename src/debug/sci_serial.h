/**
 *    Name:         sci_serial.h
 *    Description:  The PC side of the console's serial port (#348): what drives each SH-2's RxD and takes its TxD,
 *                  from a file (--sci-in), a TCP port on 127.0.0.1 (--sci-port) or another chevoz (--sci-link). All
 *                  three only put characters on the line (sh2/sci_line.h): the SH-2's receiver does the rest.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "debug/gdb_socket.h"
#include "machine/machine.h"
#include "sh2/sh2.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace saturn
{
namespace debug
{
	// --sci-in <file>: the characters on each CPU's RxD, in --sci-out's lines,
	//     <frame> <master|slave> <cycle> <byte, two hex digits> [bit=<cycles>] [format=<7|8><N|E|O><1|2>] [mpb=1] [stop=0]
	// cycle: that CPU's counter when the character's last stop bit ends (when its eighth bit does, clocked); frame:
	// the frame that cycle falls in, or any earlier one: a line is looked at from the frame before its own, and it is
	// the cycle that says when it comes. A CPU's reset starts its counter again: the lines of the frames before it
	// are not looked at again, and those after it must carry their own frames. A CPU's lines are in the order they
	// come. A character is sent as the receiver is set up
	// to take it when it comes; bit= (the bit time in CPU cycles), format=, mpb= and stop=0 (the stop bits at 0)
	// send it otherwise, for a test of the errors. Lines that start with # are comments.
	class SciFileIn
	{
	public:
		bool load(const std::string& path, std::string& error);
		// Connects both CPUs' RxD. Again after a power-on built them anew.
		void attach(Sh2& master, Sh2& slave);
		// The frame about to run.
		void beginFrame(int frame, Sh2& master, Sh2& slave);

	private:
		struct Entry
		{
			int frame = 0;
			int64_t cycle = 0;
			uint8_t value = 0;
			int64_t bit = 0;   // 0: the receiver's
			uint8_t data = 0;  // 0: the receiver's format
			SciFormat::Parity parity = SciFormat::NONE;
			uint8_t stop = 0;
			bool mpb = false;
			bool badStop = false;
		};
		struct Line : SciLineIn
		{
			std::vector<Entry> entries;   // in the file's order, frames not going back
			int frame = 0;
			int from = 0;       // the earliest frame whose lines are still looked at: past a reset of the CPU
			int64_t seen = 0;   // the CPU's counter at the last frame's start
			bool next(int64_t after, const SciFormat& own, SciChar& out) override;
		};
		Line lines_[2];   // master, slave
	};

	// --sci-port master:<port>[,slave:<port>]: a PC program over TCP on 127.0.0.1, raw bytes both ways. A byte it sends
	// goes on the CPU's RxD as soon as the line is free, at the receiver's own format, and is lost if the receiver is
	// off; a byte of TxD reaches it at the frame's end. The machine never waits for it: with no client, or once it
	// has gone, the line stays at mark and what is sent is dropped, and another client may come.
	class SciPort
	{
	public:
		// "master:<port>[,slave:<port>]", either CPU alone too; port 0 lets the system pick one (port()).
		bool listen(const std::string& spec, std::string& error);
		bool listening(int cpu) const { return lines_[cpu].on; }
		uint16_t port(int cpu) const { return lines_[cpu].socket.port(); }
		// Connects the listening CPUs' RxD and TxD. Again after a power-on built them anew; the object must outlive
		// the CPUs' use of it.
		void attach(Sh2& master, Sh2& slave);
		// Before a frame: the client's new bytes go on the line.
		void beginFrame(Sh2& master, Sh2& slave);
		// After it: what left TxD goes to the client.
		void endFrame(Sh2& master, Sh2& slave);

	private:
		struct Line : SciLineIn
		{
			bool on = false;
			GdbSocket socket;
			std::deque<SciChar> chars;   // on the line, in order, none overlapping
			std::string out;             // of TxD, still to send
			int64_t seen = 0;            // the CPU's counter at the last frame's start: back means it was reset
			bool next(int64_t after, const SciFormat& own, SciChar& out) override;
		};
		void chain(Sh2& cpu, int which);
		Line lines_[2];
	};

	// --sci-link listen:<port> | connect:<port>: two chevoz on this PC joined, each CPU's TxD to the other's same CPU's
	// RxD. Both run in step, a scanline at a time: at each H-Blank-In each sends what its TSR took up in the line
	// before and waits for the other's, which goes on its RxD as many cycles after this H-Blank-In as it started
	// after the other's last one. So every character arrives one line late, and a run repeats exactly. What a shorter
	// time than a line decides (an answer to a character within it) can't be shown.
	//? The clocked synchronous mode is not joined: SCK is not carried, so the two sides' clocks mean nothing to each
	//? other, and which mode the console's link cable uses is not known here.
	//? Which of the two SH-2's SCI reaches the console's rear connector isn't decided here: each is joined to its own.
	class SciLink : public saturn::machine::FrameHooks
	{
	public:
		~SciLink() override { this->detach(); }
		// "listen:<port>" (0: the system picks one; said by port()) or "connect:<port>". listen waits for the other
		// in join(), connect tries for ten seconds there.
		bool open(const std::string& spec, std::string& error);
		bool listens() const { return listens_; }
		uint16_t port() const { return socket_.port(); }
		bool join(std::string& error);
		// Connects both CPUs and takes machine::frameHooks. Again after a power-on built the CPUs anew.
		void attach(Sh2& master, Sh2& slave);
		void detach();
		// Characters sent and received, for the run's last line.
		long long sent() const { return sent_; }
		long long received() const { return received_; }

		void sh2Before(Sh2&) override {}
		void sh2After(Sh2&, bool) override {}
		void lineBegun(int32_t line) override;

	private:
		struct Line : SciLineIn
		{
			std::deque<SciChar> chars;
			std::vector<SciChar> out;   // TSR's since the last H-Blank-In
			int64_t mark = 0;           // the CPU's counter at it
			bool next(int64_t after, const SciFormat& own, SciChar& out) override;
		};
		bool exchange(const std::string& mine, std::string& theirs);
		GdbSocket socket_;
		bool listens_ = false;
		bool joined_ = false;
		uint16_t connectTo_ = 0;
		std::string received_bytes_;
		long long sent_ = 0, received_ = 0;
		Line lines_[2];
	};
}
}
