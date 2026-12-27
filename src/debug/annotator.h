/**
 *    Name:         annotator.h
 *    Description:  A model's note on the debugging core's events (#8, debug/event_watch.h): each event's context sent to
 *                  an OpenAI-style /v1/chat/completions server on this machine, on a thread of its own with a time
 *                  limit, so the emulation never waits for it. The answer is text to be read: nothing in it is run or
 *                  obeyed. A server that isn't there, takes too long or answers rubbish costs one line in the log.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace saturn
{
namespace debug
{
	// The server's address: this machine only, so no context leaves it.
	struct Endpoint
	{
		std::string host;       // 127.x.y.z
		uint16_t port = 80;
		std::string path = "/v1/chat/completions";
	};
	// http://127.x.y.z[:port][/path] or http://localhost..., which is taken as 127.0.0.1 with no name looked up. False,
	// with the reason, for anything else.
	bool parseEndpoint(const std::string& url, Endpoint& out, std::string& why);

	// Text from outside, fit for a terminal and for JSON: valid UTF-8, no control characters but newline and tab, at
	// most `most` bytes.
	std::string plainText(const std::string& text, size_t most);

	struct Note
	{
		int event = 0;          // the event's number
		bool ok = false;
		std::string text;       // the model's, through plainText; or why there is none
	};

	class Annotator
	{
	public:
		struct Options
		{
			Endpoint endpoint;
			std::string model;              // the request's "model"; "" leaves it to the server
			int timeoutSeconds = 120;       // for each request, from the connection to the whole answer
		};
		// `done` is called on the annotator's thread for each note.
		Annotator(const Options& options, std::function<void(const Note&)> done);
		// Gives up what is left: the request under way is dropped.
		~Annotator();
		Annotator(const Annotator&) = delete;
		Annotator& operator=(const Annotator&) = delete;

		// Queues and comes back: `context` and the screenshot (a PNG, or empty) of event `event`.
		void submit(int event, const std::string& context, const std::vector<uint8_t>& png);
		// Waits for the notes still due, at most `seconds`.
		void finish(int seconds);
		std::vector<Note> notes() const;

	private:
		struct Request { int event; std::string context; std::vector<uint8_t> png; };
		void main();
		Note ask(const Request& request);
		bool post(const std::string& body, std::chrono::steady_clock::time_point until, int& status, std::string& answer,
			std::string& why);

		Options options_;
		std::function<void(const Note&)> done_;
		mutable std::mutex m_;
		std::condition_variable work_, idle_;
		std::deque<Request> queue_;
		std::vector<Note> notes_;
		bool busy_ = false;
		std::atomic<bool> quit_{ false };
		std::thread thread_;        // last: started once the members above are made
	};
}
}
