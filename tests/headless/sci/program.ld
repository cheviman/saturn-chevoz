/*
 *    Name:         program.ld
 *    Description:  Links sci/program.c as a boot ROM (#348): the vectors and the code at address 0, where the SH-2s
 *                  fetch their reset vector (SH7604 hardware manual, table 4.4), its zeroed data in work RAM high
 *                  (SCU User's Manual, Figure 1.3, p. 4).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
OUTPUT_FORMAT("elf32-sh")
OUTPUT_ARCH(sh)
ENTRY(_start)

MEMORY
{
	rom (rx) : ORIGIN = 0x00000000, LENGTH = 512K
	ram (rwx) : ORIGIN = 0x06004000, LENGTH = 0xE0000
}

SECTIONS
{
	.vectors : { KEEP(*(.vectors)) } > rom
	.text : { *(.text.start) *(.text*) *(.rodata*) } > rom
	.bss (NOLOAD) : { _bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); _bss_end = .; } > ram
	/DISCARD/ : { *(.comment) *(.data*) }
}
