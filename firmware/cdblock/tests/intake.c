/*
 * Name:         intake.c
 * Description:  The sector's interrupt against the main loop (#180): an Initialize and a selector reset with a sector
 *               just moved, the interrupt taken between the reads of the two slots it swaps, leave the buffer whole:
 *               every block free, and neither of the two on the free list.
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include <stdio.h>

#include "../cdfw.h"
#include "../hal.h"
#include "fake_hal.h"

static int failures;

static void check(int ok, const char *what)
{
	if (!ok)
	{
		printf("FAIL %s\n", what);
		failures++;
	}
}

static void command(uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4)
{
	const uint16_t cr[4] = { cr1, cr2, cr3, cr4 };
	uint16_t answer[4];
	int i;
	fake_command(cr);
	for (i = 0; i < 1000 && fake_command_waiting(); i++)
		cdfw_step();
	fake_response(answer);
}

static void whole(const char *after)
{
	int n = 0, held = 0;
	uint8_t slot;
	for (slot = cdfw.free_head; slot != NONE && n <= SLOTS; slot = cdfw.next[slot])
	{
		held += slot == cdfw.intake || slot == cdfw.spare;
		n++;
	}
	printf("after %s: %d blocks free, %d listed, %d of the read's two among them\n", after, cdfw.free_count, n, held);
	check(cdfw.free_count == SECTORS && n == SECTORS, "the free blocks are what they were");
	check(!held, "neither of the read's slots is free");
}

/* A read under way: the channel armed on the intake slot, the next sector to move as the slots are read. */
static void filling(void)
{
	hal_sector_arm(cdfw_slot(cdfw.intake) + 12);
	cdfw.play.ready = 0;
	fake_interrupt_next_slot_read();
}

int main(void)
{
	uint16_t answer[4];
	uint8_t intake;

	fake_reset();
	cdfw_boot();
	fake_response(answer);
	whole("the boot");

	filling();
	intake = cdfw.intake;
	command(0x0401, 0x0000, 0x0000, 0x040f);   /* Initialize with the software reset */
	check(cdfw.intake != intake, "the control: the interrupt was taken and swapped the slots");
	whole("Initialize");

	filling();
	command(0x48fc, 0x0000, 0x0000, 0x0000);   /* Reset Selector, everything */
	whole("Reset Selector");

	return failures != 0;
}
