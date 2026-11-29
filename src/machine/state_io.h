/**
 *    Name:         state_io.h
 *    Description:  The save state's stream (#264): one function per chip walks its members in order, and the same
 *                  walk writes them or reads them back, so a member saved and a member loaded can't drift apart.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace saturn
{
	// A state that can't be read: another version, another machine's chips, or cut short. The window says it and
	// keeps the machine as it was before the load (machine::loadState restores the bytes it took first).
	struct StateError : std::runtime_error
	{
		explicit StateError(const std::string& what) : std::runtime_error(what) {}
	};

	// The bytes are the host's, as the members hold them: a state is read back by the same build on the same kind
	// of machine. The three platforms the emulator builds for (x86-64 and ARM64) are all little-endian, so a state
	// moves between them; a build of another version refuses it by STATE_VERSION and by the tags.
	class StateIo
	{
	public:
		// Saving: the stream grows from empty. Loading: it is read from `bytes`.
		StateIo() : loading(false) {}
		explicit StateIo(const std::vector<uint8_t>& bytes) : loading(true), data(bytes) {}

		const bool loading;
		std::vector<uint8_t> data;
		size_t pos = 0;

		// Every byte of a T is its value: a float, or a type with no padding. A padded struct copied raw writes
		// the host's uninitialized memory into the state: CdTrack (12 bytes, 7 of them its own) made two equal runs'
		// states differ in 404 bytes of the CD's table of contents, 4 in each of 101 tracks (29-11-2026, Linux).
		// A struct with padding, or with a float in it, walks its own members.
		template<class T>
		static constexpr bool wholeBytes = std::is_floating_point<T>::value || std::has_unique_object_representations<T>::value;

		// A plain value: integers, floats, enums, bools, and the structs without padding (trivially copyable, no
		// pointer). A pointer is refused at compile time: its address means nothing in another run (wiring is
		// build()'s).
		template<class T>
		typename std::enable_if<std::is_trivially_copyable<T>::value>::type io(T& v)
		{
			static_assert(!std::is_pointer<T>::value, "a pointer is wiring, not state");
			static_assert(wholeBytes<T>, "a struct with padding (or floats) walks its own members");
			raw(&v, sizeof(T));
		}

		template<class T, size_t N>
		void io(T (&v)[N]) { for(size_t i = 0; i < N; i++) io(v[i]); }

		template<class T, size_t N>
		void io(std::array<T, N>& v) { for(auto& e : v) io(e); }

		// libstdc++'s pair isn't trivially copyable (its assignment is user-provided): its two halves.
		template<class A, class B>
		void io(std::pair<A, B>& v) { io(v.first); io(v.second); }

		// A vector keeps its length in the state: a loaded one is resized first.
		template<class T>
		void io(std::vector<T>& v)
		{
			uint64_t n = v.size();
			raw(&n, sizeof(n));
			if(loading) { fits(n); v.resize(static_cast<size_t>(n)); }
			if constexpr(std::is_trivially_copyable<T>::value && wholeBytes<T>)
				rawVector(v);
			else
				for(auto& e : v) io(e);
		}

		// A vector of a struct that walks its own members (`void state(StateIo&)`).
		template<class T>
		void ioStates(std::vector<T>& v)
		{
			uint64_t n = v.size();
			raw(&n, sizeof(n));
			if(loading) { fits(n); v.resize(static_cast<size_t>(n)); }
			for(auto& e : v) e.state(*this);
		}

		// A vector of a struct with a walk function of its own file: `walk(StateIo&, T&)` for each element.
		template<class T, class Walk>
		void ioEach(std::vector<T>& v, Walk walk)
		{
			uint64_t n = v.size();
			raw(&n, sizeof(n));
			if(loading) { fits(n); v.resize(static_cast<size_t>(n)); }
			for(auto& e : v) walk(*this, e);
		}

		template<class T>
		void io(std::deque<T>& v)
		{
			uint64_t n = v.size();
			raw(&n, sizeof(n));
			if(loading) { fits(n); v.resize(static_cast<size_t>(n)); }
			for(auto& e : v) io(e);
		}

		void io(std::vector<bool>& v)
		{
			uint64_t n = v.size();
			raw(&n, sizeof(n));
			if(loading) { fits(n); v.resize(static_cast<size_t>(n)); }
			for(size_t i = 0; i < v.size(); i++) { bool b = v[i]; raw(&b, sizeof(b)); if(loading) v[i] = b; }
		}

		void io(std::string& s)
		{
			uint64_t n = s.size();
			raw(&n, sizeof(n));
			if(loading) { fits(n); s.resize(static_cast<size_t>(n)); }
			if(n) raw(&s[0], static_cast<size_t>(n));
		}

		// A section's name, written before its members: a load that meets another name stops there and says where
		// the two builds part, instead of reading one chip's bytes into the next.
		void tag(const char* name)
		{
			std::string t = name;
			if(!loading) { io(t); return; }
			std::string read;
			io(read);
			if(read != t) throw StateError(std::string("the state's section is '") + read + "', this build expects '" + t + "'");
		}

	private:
		// A length read from the file can't promise more elements than the file has bytes left (each takes one at
		// least): a cut or crafted state is refused before it allocates. //? #333: the walks don't yet check every
		// index and fixed buffer they load against its container, so a crafted state can still put one out of range.
		void fits(uint64_t n) const
		{
			if(n > data.size() - pos) throw StateError("the state names more elements than it holds");
		}

		void raw(void* p, size_t n)
		{
			if(!loading)
			{
				const uint8_t* b = static_cast<const uint8_t*>(p);
				data.insert(data.end(), b, b + n);
				return;
			}
			if(pos + n > data.size()) throw StateError("the state ends before its last section");
			std::memcpy(p, data.data() + pos, n);
			pos += n;
		}

		template<class T>
		void rawVector(std::vector<T>& v) { if(!v.empty()) raw(v.data(), v.size() * sizeof(T)); }
	};
}
