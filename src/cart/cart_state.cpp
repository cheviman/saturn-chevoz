/**
 *    Name:         cart_state.cpp
 *    Description:  The cartridge's part of the save state (#264): the buffer and the dirty flag, walked in one order
 *                  for saving and loading (machine/state_io.h).
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */

#include "cart/cart.h"
#include "machine/state_io.h"

namespace saturn
{
	void Cartridge::serialize(StateIo& s)
	{
		s.tag("cartridge");
		// The cartridge's type fixes the size, and dram, bupram and rom point into it: a shorter one would also move it (#333).
		s.ioFixed(buf, "cartridge's memory");
		s.io(dirty);
		// type, name, id, ctg, kind, window: config (set at construction from the disc's serial, #264).
		// dram, bupram, rom: wiring (aliases into buf, rebuilt by reset or loadBuffer).
	}
}
