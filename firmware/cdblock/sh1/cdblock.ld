/*
 * Name:         cdblock.ld
 * Description:  The SH-1's memory for our CD block firmware (#180): the 64 KB mask ROM at 0 and the 4 KB on-chip RAM
 *               at 0F000000 with the stack at its top (spec/cdblock/board.md section 2). The link fails when the
 *               image or the RAM does not fit.
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
OUTPUT_FORMAT("elf32-sh")
ENTRY(start)
MEMORY
{
	rom (rx) : ORIGIN = 0x00000000, LENGTH = 64K
	ram (rw) : ORIGIN = 0x0f000000, LENGTH = 4K
}
/* The stack's room, kept free above .bss. */
STACK_ROOM = 1K;
stack_top = ORIGIN(ram) + LENGTH(ram);
SECTIONS
{
	.vectors 0 : { KEEP(*(.vectors)) } > rom
	.text 0x400 : { *(.text.start) *(.text*) } > rom
	.rodata : { *(.rodata*) . = ALIGN(4); } > rom
	.data : { data_begin = .; *(.data*) . = ALIGN(4); data_finish = .; } > ram AT > rom
	data_load_at = LOADADDR(.data);
	.bss (NOLOAD) : { bss_begin = .; *(.bss*) *(COMMON) . = ALIGN(4); bss_finish = .; } > ram
}
ASSERT(bss_finish + STACK_ROOM <= stack_top, "no room left for the stack in the on-chip RAM")
