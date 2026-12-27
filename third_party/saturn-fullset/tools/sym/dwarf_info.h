/**
 *    Name:         dwarf_info.h
 *    Description:  A reader for the functions GCC inlined (#398): every DW_TAG_inlined_subroutine of .debug_info
 *                  (DWARF versions 2 to 5, 32-bit), with its code's ranges, its name and the line of its call.
 *                  And the source file of every function and variable that has an address (#692).
 *    Version:      0.2.0
 *    Created:      02-12-2026
 *    Modified:     24-12-2026 (0.2.0: the places, #692); 02-12-2026
 *    Author:       Sebastian Toyos
 */

#ifndef SATSYM_DWARF_INFO_H
#define SATSYM_DWARF_INFO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dwarf_line.h"

#define DWARF_INFO_NONE		0xFFFFFFFFu

// From low up to high, not included.
typedef struct dwarf_info_range {
	uint32_t low;
	uint32_t high;
} dwarf_info_range_t;

// One inlined call: the code of an inlined function at the place it was inlined into.
typedef struct dwarf_info_inline {
	uint32_t parent;		// the inlined call it is inside of (an index before its own), or DWARF_INFO_NONE
	const char *name;		// its function's name (DW_AT_linkage_name before DW_AT_name, as binutils), or NULL
	uint32_t call_file;		// where it is called: an index into dwarf_line_t.files, or DWARF_INFO_NONE
	uint32_t call_line;		// 0: the compiler gave no line
	uint32_t range_first;		// its ranges in dwarf_info_t.ranges, none empty
	uint32_t range_count;
} dwarf_info_inline_t;

// A function or a variable with an address of its own: the source file of the compile unit that declares it. After
// link-time optimisation its code is in a unit named <artificial>, whose DIE points at the one of its own unit.
typedef struct dwarf_info_place {
	uint32_t address;		// two overlays' (#905) may be one address
	const char *name;		// as dwarf_info_inline's; NULL when it has none
	const char *file;		// the unit's DW_AT_name, as the compiler was given it
} dwarf_info_place_t;

// Every inlined call of every compile unit, in the order of the section, so a call's parent comes before it.
typedef struct dwarf_info {
	dwarf_info_inline_t *inlines;
	uint32_t inline_count;
	dwarf_info_range_t *ranges;
	uint32_t range_count;
	dwarf_info_place_t *places;	// by address
	uint32_t place_count;
} dwarf_info_t;

// The sections it reads; any of them may be NULL with size 0 when the ELF has none.
typedef struct dwarf_info_sections {
	const uint8_t *info;
	size_t info_size;
	const uint8_t *abbrev;
	size_t abbrev_size;
	const uint8_t *str;
	size_t str_size;
	const uint8_t *line_str;
	size_t line_str_size;
	const uint8_t *str_offsets;
	size_t str_offsets_size;
	const uint8_t *addr;
	size_t addr_size;
	const uint8_t *ranges;		// .debug_ranges, versions 2 to 4
	size_t ranges_size;
	const uint8_t *rnglists;	// .debug_rnglists, version 5
	size_t rnglists_size;
} dwarf_info_sections_t;

// Reads every unit of .debug_info; lines is what dwarf_line_read read from the same ELF, for the call files. On
// failure it returns false with a message in error and leaves out empty; dwarf_info_free is safe on it either way.
bool dwarf_info_read(dwarf_info_t *out, const dwarf_info_sections_t *sections, const dwarf_line_t *lines,
	char *error, size_t error_size);
void dwarf_info_free(dwarf_info_t *info);

#endif
