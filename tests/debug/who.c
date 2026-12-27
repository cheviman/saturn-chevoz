/*
 *    Name:         who.c
 *    Description:  The program tests/debug/who.py names the writers of (#321): a boot ROM built with -O2 -g in which a
 *                  copy routine writes sound RAM for a loader the compiler inlines into start, and start's inlined
 *                  word loader writes sound RAM itself.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include <stdint.h>

// Sound RAM, cache-through (SCU User's Manual, figure 1.3, p. 4).
#define SOUND_RAM ((volatile uint16_t*)0x25A00000u)
// The top of work RAM high (the same figure).
#define STACK 0x06100000u
#define WORDS 16

void start(void);

// Power-on takes the PC from vector 0 and the SP from vector 1 (SH7604 hardware manual, table 4.4).
__attribute__((section(".vectors"), used)) static const uint32_t vectors[] = { (uint32_t)start, STACK };

__attribute__((noinline)) static void copy(volatile uint16_t* to, unsigned words)
{
	for(unsigned i = 0; i < words; i++) to[i] = (uint16_t)i;
}

static inline __attribute__((always_inline)) void load_driver(void)
{
	copy(SOUND_RAM, WORDS);
	__asm__ volatile("nop");    // the call isn't the loader's last instruction: no tail call
}

static inline __attribute__((always_inline)) void load_word(void)
{
	SOUND_RAM[0x100] = 0x7FFF;
}

__attribute__((section(".text.start"))) void start(void)
{
	load_driver();
	load_word();
	for(;;) __asm__ volatile("nop");
}
