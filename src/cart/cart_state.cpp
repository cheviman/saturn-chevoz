/**
 *    Name:         cart_state.cpp
 *    Description:  The cartridge's part of the save state (#91): the buffer and the dirty flag, the Action Replay's
 *                  flash chips and Comms Link (#295), walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.5.0
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (0.5.0: the half-word of a cartridge that holds WAIT, #228), 27-12-2026 (0.4.0: the NetLink, #355, STATE_VERSION 64), 21-12-2026 (0.3.0: the Action Replay, #295, STATE_VERSION 46), 02-12-2026
 *    Author:       Sebastian Toyos
 */

#include "cart/cart.h"
#include "machine/state_io.h"

namespace saturn
{
	void Cartridge::serialize(StateIo& s)
	{
		s.tag("cartridge");
		// The cartridge's type fixes the size, and dram, bupram and rom point into it: a shorter one would also move it (#131).
		s.ioFixed(buf, "cartridge's memory");
		s.io(dirty);
		// The Action Replay's (#295): its two chips, none in the other cartridges, which the type fixes.
		uint32_t chips = static_cast<uint32_t>(flash.size());
		s.io(chips);
		s.require(chips == flash.size(), "cartridge's flash chips");
		for(At29c010a& chip : flash) chip.serialize(s);
		s.io(linkInput);
		s.io(linkOutput);
		s.io(linkByteReady);
		if(netlink) netlink->serialize(s);   // the NetLink's (#355), none in the other cartridges
		// The half-word a held read takes (#228), only in a cartridge that holds WAIT: no cartridge the machine makes,
		// so their states are as they were.
		// (RAM_4M_SAROO is the one that does, and only its states carry it.)
		if(holdsWait) s.io(heldData);
		// The SAROO's line, which only its own type has.
		if(type == Cartridge::RAM_4M_SAROO) s.io(saroo.heldLine);
		// type, name, id, ctg, kind, window: config (set at construction from the disc's serial, #91).
		// dram, bupram, rom: wiring (aliases into buf, rebuilt by reset or loadBuffer); clock: wiring (putCartridge);
		// holdsWait: the SAROO's or a test's wiring; linkFromPc, linkToPc: the host's PC side (--comms-link), its bytes in flight not the machine's.
	}
}
