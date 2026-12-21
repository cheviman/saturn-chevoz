/*
 *    Name:         disc.ld
 *    Description:  Links tests/debug/gdb/target.c as a disc's 1st-read program (#303): code, data and all from 06004000H,
 *                  the 1st read address the SDK's IP.BIN gives (debug/program.cpp's WRAM_HIGH_FIRST), in work RAM high
 *                  (SCU User's Manual, Figure 1.3, p. 4). Only its bytes are compared with the disc's file: the boot ROM
 *                  the test runs never reads the disc, so the vectors are left out.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
OUTPUT_FORMAT("elf32-sh")
OUTPUT_ARCH(sh)
ENTRY(_start)

MEMORY
{
	ram (rwx) : ORIGIN = 0x06004000, LENGTH = 0xE0000
}

SECTIONS
{
	.text : { *(.text.start) *(.text*) *(.rodata*) } > ram
	.data : { _data_start = .; *(.data*) . = ALIGN(4); _data_end = .; } > ram
	_data_load = LOADADDR(.data);
	.bss (NOLOAD) : { _bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); _bss_end = .; } > ram
	/DISCARD/ : { *(.vectors) *(.comment) }
}
