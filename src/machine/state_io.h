/**
 *    Name:         state_io.h
 *    Description:  The save state's stream (#91): one function per chip walks its members in order, and the same
 *                  walk writes them or reads them back, so a member saved and a member loaded can't drift apart.
 *    Version:      0.2.3
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (0.2.3: #390, part(), a section's name for a test), 21-12-2026 (0.2.2: #266, a load that reads the caller's bytes uncopied), 12-12-2026 (0.2.1: #6, arrays of plain values copied in one go)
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
		// Saving: the stream grows from empty. Loading: it is read from a copy of `bytes`, or (#266) from `size` bytes at
		// `bytes` that the caller keeps alive and unchanged while it walks: a 10 MB state's copy took 8 ms of a load.
		StateIo() : loading(false) {}
		explicit StateIo(const std::vector<uint8_t>& bytes) : loading(true), data(bytes), in(data.data()), inSize(data.size()) {}
		StateIo(const uint8_t* bytes, size_t size) : loading(true), in(bytes), inSize(size) {}
		StateIo(const StateIo&) = delete;
		StateIo& operator=(const StateIo&) = delete;

		const bool loading;
		std::vector<uint8_t> data;      // saving: the stream; loading from a copy: the copy
		size_t pos = 0;

		// The bytes a load reads, all of them; saving, the stream so far.
		size_t size() const { return loading ? inSize : data.size(); }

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

		// A bool is read as its byte and only 0 or 1 is one: any other value in a bool is undefined behavior (#131).
		// Saved as 0 or 1 too: a bool its owner never set would otherwise put its byte in the state.
		void io(bool& v)
		{
			uint8_t b = 0;
			if(!loading) { std::memcpy(&b, &v, sizeof(b)); b = b != 0; }
			raw(&b, sizeof(b));
			if(!loading) return;
			require(b <= 1, "a bool");
			v = b != 0;
		}

		// A state is a file players pass around (#131): what a walk reads and a chip later uses as an index, a count,
		// a position or a length is checked against its container with these, and a value outside it refuses the
		// load (machine::loadState puts the machine back). Saving they check nothing.
		void require(bool ok, const char* field) const
		{
			if(loading && !ok) throw StateError(std::string("the state's ") + field + " is out of range");
		}

		// v indexes a container of `size` elements: 0 <= v < size.
		template<class T>
		void ioIndex(T& v, uint64_t size, const char* field)
		{
			io(v);
			require(inside(v, 0, size), field);
		}

		// v is a position or a count in a container of `size`: 0 <= v <= size.
		template<class T>
		void ioCount(T& v, uint64_t size, const char* field)
		{
			io(v);
			require(inside(v, 0, size + 1), field);
		}

		// A buffer the machine built with one length: the state's must be that one. Checked before anything is
		// resized, so the rollback finds the buffer as it was.
		template<class T>
		void ioFixed(std::vector<T>& v, const char* field)
		{
			peekLength(v.size(), v.size(), field);
			io(v);
		}

		// A buffer whose length follows from what the walk already read (the geometry): the state's must be `size`.
		template<class T>
		void ioSized(std::vector<T>& v, size_t size, const char* field)
		{
			peekLength(size, size, field);
			io(v);
		}

		// A list whose length the run changes, up to the most the chip can hold.
		template<class C>
		void ioMax(C& v, size_t most, const char* field)
		{
			peekLength(0, most, field);
			io(v);
		}

		template<class T, class Walk>
		void ioEachFixed(std::vector<T>& v, Walk walk, const char* field)
		{
			peekLength(v.size(), v.size(), field);
			ioEach(v, walk);
		}

		template<class T, class Walk>
		void ioEachMax(std::vector<T>& v, Walk walk, size_t most, const char* field)
		{
			peekLength(0, most, field);
			ioEach(v, walk);
		}

		// An array of plain values is its elements' bytes one after the other (an element with unique object
		// representations leaves no padding between two), so it is copied in one go: the same bytes as a walk of each,
		// a hundred times faster on the work RAMs (#6: 9.6 MB walked a byte at a time took 125 ms to save). A bool
		// keeps its walk, which saves it as 0 or 1 and checks it on loading; a pointer keeps its, which refuses it.
		template<class T>
		static constexpr bool bulk = std::is_trivially_copyable<T>::value && wholeBytes<T>
			&& !std::is_same<typename std::remove_all_extents<T>::type, bool>::value
			&& !std::is_pointer<typename std::remove_all_extents<T>::type>::value;

		template<class T, size_t N>
		void io(T (&v)[N])
		{
			if constexpr(bulk<T>) raw(v, sizeof(v));
			else for(size_t i = 0; i < N; i++) io(v[i]);
		}

		template<class T, size_t N>
		void io(std::array<T, N>& v)
		{
			if constexpr(bulk<T>) { if(N) raw(v.data(), sizeof(T) * N); }
			else for(auto& e : v) io(e);
		}

		// libstdc++'s pair isn't trivially copyable (its assignment is user-provided): its two halves.
		template<class A, class B>
		void io(std::pair<A, B>& v) { io(v.first); io(v.second); }

		// A vector keeps its length in the state: a loaded one is resized first.
		template<class T>
		void io(std::vector<T>& v)
		{
			uint64_t n = v.size();
			raw(&n, sizeof(n));
			if(loading) { fits(n, wholeBytes<T> ? sizeof(T) : 1); v.resize(static_cast<size_t>(n)); }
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
			for(size_t i = 0; i < v.size(); i++) { bool b = v[i]; io(b); if(loading) v[i] = b; }
		}

		void io(std::string& s)
		{
			uint64_t n = s.size();
			raw(&n, sizeof(n));
			if(loading) { fits(n); s.resize(static_cast<size_t>(n)); }
			if(n) raw(&s[0], static_cast<size_t>(n));
		}

		// Names what the members from here on are, for a test that says where two states differ (#390). Nothing is
		// written; with no `parts` it is not kept.
		void part(const char* name)
		{
			if(parts) parts->emplace_back(data.size(), name);
		}
		std::vector<std::pair<size_t, const char*>>* parts = nullptr;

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
		// A length read from the file can't promise more elements than the file has bytes left, each taking
		// `bytesEach` at least: a cut or crafted state is refused before it allocates.
		void fits(uint64_t n, size_t bytesEach = 1) const
		{
			if(n > (inSize - pos) / bytesEach) throw StateError("the state names more elements than it holds");
		}

		// The length the next walk is about to read, within [least, most], looked at without taking it.
		void peekLength(size_t least, size_t most, const char* field) const
		{
			if(!loading) return;
			uint64_t n = 0;
			if(inSize - pos < sizeof(n)) throw StateError("the state ends before its last section");
			std::memcpy(&n, in + pos, sizeof(n));
			require(n >= least && n <= most, field);
		}

		// lo <= v < hi, for signed and unsigned v alike.
		template<class T>
		static bool inside(T v, uint64_t lo, uint64_t hi)
		{
			if constexpr(std::is_signed<T>::value) { if(v < 0) return false; }
			return static_cast<uint64_t>(v) >= lo && static_cast<uint64_t>(v) < hi;
		}

		void raw(void* p, size_t n)
		{
			if(!loading)
			{
				const uint8_t* b = static_cast<const uint8_t*>(p);
				data.insert(data.end(), b, b + n);
				return;
			}
			if(n > inSize - pos) throw StateError("the state ends before its last section");
			std::memcpy(p, in + pos, n);
			pos += n;
		}

		template<class T>
		void rawVector(std::vector<T>& v) { if(!v.empty()) raw(v.data(), v.size() * sizeof(T)); }

		const uint8_t* in = nullptr;    // loading: what is read
		size_t inSize = 0;
	};
}
