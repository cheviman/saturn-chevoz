/**
 *    Name:         dwarf_line.h
 *    Description:  A reader for DWARF's line number programs (.debug_line, versions 2 to 5): every row
 *                  of every sequence, with the file's full path.
 *    Version:      0.2.1
 *    Created:      18-11-2026
 *    Modified:     21-12-2026 (0.2.1: cheviman/saturn-chevoz#309, each row's discriminator)
 *    Author:       Sebastian Toyos
 */

#ifndef SATSYM_DWARF_LINE_H
#define SATSYM_DWARF_LINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct dwarf_line_row {
	uint32_t address;
	uint32_t file;			// index into dwarf_line_t.files
	uint32_t line;
	bool is_stmt;
	bool end_sequence;		// the row DW_LNE_end_sequence makes: its address is the first one past the sequence
	uint32_t discriminator;	// DW_LNE_set_discriminator's value for this row, 0 when none (DWARF 4 6.2.5.3): gdb
							// records a line again only while it has had none (cheviman/saturn-chevoz#309)
} dwarf_line_row_t;

// A unit's own file table, kept so a DW_AT_call_file (#398), an index into the table of the unit a compile unit's
// DW_AT_stmt_list names, can be turned into one of dwarf_line_t.files.
typedef struct dwarf_line_unit {
	uint32_t offset;		// of the unit in .debug_line: what DW_AT_stmt_list holds
	uint16_t version;		// 5 numbers the files from 0, the earlier versions from 1
	uint32_t *files;		// the unit's file entries, each the index of its path in dwarf_line_t.files
	uint32_t file_count;
} dwarf_line_unit_t;

typedef struct dwarf_line {
	char **files;			// full paths with '/' separators, each one once (the units' tables merged)
	uint32_t file_count;
	dwarf_line_row_t *rows;	// every row of every sequence of every unit, in the order the programs make them
	uint32_t row_count;
	dwarf_line_unit_t *units;	// every unit, in the section's order (so sorted by offset)
	uint32_t unit_count;
} dwarf_line_t;

// Reads every unit of .debug_line. line_str is .debug_line_str and str is .debug_str: both may be NULL
// with size 0 when the ELF has none. On failure it returns false with a message in error and leaves
// out empty; dwarf_line_free is safe on it either way.
bool dwarf_line_read(dwarf_line_t *out,
	const uint8_t *debug_line, size_t debug_line_size,
	const uint8_t *line_str, size_t line_str_size,
	const uint8_t *str, size_t str_size,
	char *error, size_t error_size);
void dwarf_line_free(dwarf_line_t *lines);

// The index in lines->files of the file a unit numbers file (a DW_AT_call_file or a DW_AT_decl_file of the compile
// unit whose DW_AT_stmt_list is unit_offset), by the unit's version. false when no unit starts at unit_offset or the
// unit has no such file (0 in a version before 5 means none).
bool dwarf_line_unit_file(const dwarf_line_t *lines, uint32_t unit_offset, uint32_t file, uint32_t *index);

#endif
