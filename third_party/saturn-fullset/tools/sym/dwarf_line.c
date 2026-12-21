/**
 *    Name:         dwarf_line.c
 *    Description:  A reader for DWARF's line number programs (.debug_line, versions 2 to 5): every row
 *                  of every sequence, with the file's full path.
 *    Version:      0.2.2
 *    Created:      19-11-2026
 *    Modified:     21-12-2026 (0.2.2: cheviman/saturn-chevoz#309, each row's discriminator; 0.2.1: #916, path_absolute
 *                  reads no byte past an empty name), 02-12-2026 (#398: each unit's file table, for the inlined calls'
 *                  files)
 *    Author:       Sebastian Toyos
 */

#include "dwarf_line.h"

#include "cursor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// --- the standard's numbers (DWARF 5, sections 6.2 and 7.22; the earlier versions use the same) ---

#define DWARF_LINE_VERSION_MIN		2u
#define DWARF_LINE_VERSION_MAX		5u
#define DWARF_LINE_VERSION_OPS		4u		// from this version on: maximum_operations_per_instruction
#define DWARF_LINE_VERSION_FORMATS	5u		// from this version on: address_size, and tables with entry formats
#define DWARF64_ESCAPE			0xffffffffu	// a unit_length that announces 64-bit DWARF (7.4)
#define DWARF_ADDRESS_SIZE		4u		// the SH-2's addresses

// Standard opcodes (6.2.5.2).
#define DW_LNS_copy			1u
#define DW_LNS_advance_pc		2u
#define DW_LNS_advance_line		3u
#define DW_LNS_set_file			4u
#define DW_LNS_set_column		5u
#define DW_LNS_negate_stmt		6u
#define DW_LNS_set_basic_block		7u
#define DW_LNS_const_add_pc		8u
#define DW_LNS_fixed_advance_pc		9u
#define DW_LNS_set_prologue_end		10u
#define DW_LNS_set_epilogue_begin	11u
#define DW_LNS_set_isa			12u
#define DW_LNS_LAST_OPCODE		255u		// const_add_pc advances as the special opcode 255 does

// Extended opcodes (6.2.5.3).
#define DW_LNE_end_sequence		1u
#define DW_LNE_set_address		2u
#define DW_LNE_define_file		3u
#define DW_LNE_set_discriminator	4u

// Content types of a version 5 directory or file entry (6.2.4.1).
#define DW_LNCT_path			1u
#define DW_LNCT_directory_index		2u

// Attribute forms a version 5 entry may use (7.5.6).
#define DW_FORM_data2			0x05u
#define DW_FORM_data4			0x06u
#define DW_FORM_data8			0x07u
#define DW_FORM_string			0x08u
#define DW_FORM_block			0x09u
#define DW_FORM_block1			0x0au
#define DW_FORM_data1			0x0bu
#define DW_FORM_sdata			0x0du
#define DW_FORM_strp			0x0eu
#define DW_FORM_udata			0x0fu
#define DW_FORM_data16			0x1eu
#define DW_FORM_line_strp		0x1fu

// The registers a sequence starts with (6.2.2).
#define LINE_INITIAL_FILE		1u
#define LINE_INITIAL_LINE		1u

#define TABLE_FIRST_CAPACITY		16u		// the arrays double from here
#define UNKNOWN_FILE			"?"		// the path of a file register that names no entry

// --- what one call of dwarf_line_read works with ---

typedef struct line_reader {
	dwarf_line_t *out;		// files and rows grow here
	uint32_t file_capacity;
	uint32_t row_capacity;
	const uint8_t *line_str;	// .debug_line_str, or NULL
	size_t line_str_size;
	const uint8_t *str;		// .debug_str, or NULL
	size_t str_size;
	char *error;
	size_t error_size;
} line_reader_t;

// One unit: what its header says, and its own tables.
typedef struct line_unit {
	uint16_t version;
	uint8_t min_inst_length;
	bool default_is_stmt;
	int8_t line_base;
	uint8_t line_range;		// never 0 once the header is read
	uint8_t opcode_base;
	const uint8_t *opcode_lengths;	// opcode_base - 1 bytes inside the section (none when opcode_base is 0 or 1)
	const char **dirs;		// each one points into a section (never freed one by one)
	uint32_t dir_count;
	uint32_t dir_capacity;
	uint32_t *files;		// each entry: the index of its full path in out->files
	uint32_t file_count;
	uint32_t file_capacity;
} line_unit_t;

// The line number program's registers (the ones this reader keeps).
typedef struct line_state {
	uint32_t address;
	uint32_t file;			// the file register, as the program sets it
	uint32_t line;
	bool is_stmt;
	uint32_t discriminator;	// 0 again after every row (DWARF 4 6.2.5.1 and 6.2.5.2) and at a sequence's start
} line_state_t;

// --- paths and tables ---

// Writes message into the reader's error buffer (when there is one) and returns false, so a failure is
// one line: return fail(r, "...").
static bool fail(line_reader_t *r, const char *message);
// A NUL-terminated string that starts at the cursor: *out points at it and the cursor moves past its
// NUL. No NUL before the cursor's end: the cursor goes bad and it returns false.
static bool cr_string(cursor_t *c, const char **out);
// The string at offset of a string section (.debug_line_str or .debug_str): NULL when the section is
// missing, the offset is outside it, or the string has no NUL inside it.
static const char *section_string(const uint8_t *section, size_t size, uint32_t offset);
// '/' or '\\' first, or a letter and ':' (a Windows drive).
static bool path_absolute(const char *name);
// The file's full path in a malloc'd string with every '\\' turned into '/': NULL when there is no
// memory. dir_index is the entry's directory index, read by the unit's version.
static char *path_build(const line_unit_t *u, const char *name, uint32_t dir_index);
// The index of path in out->files, adding a copy of it when it is new. false: no memory (error set).
static bool files_intern(line_reader_t *r, const char *path, uint32_t *index);
// One more directory in the unit. false: no memory (error set).
static bool unit_add_dir(line_reader_t *r, line_unit_t *u, const char *dir);
// One more file in the unit: its full path built, interned, and its index appended to u->files.
// false: no memory (error set).
static bool unit_add_file(line_reader_t *r, line_unit_t *u, const char *name, uint32_t dir_index);
// Frees the unit's own tables (dirs and files) and zeroes it.
static void unit_free(line_unit_t *u);
// One more row in out->rows. false: no memory (error set).
static bool rows_append(line_reader_t *r, const dwarf_line_row_t *row);

// --- a unit's header ---

// Reads one attribute value of a version 5 entry. For the string forms *string is the string and
// *value is 0; for the numeric forms *string is NULL and *value the number (0 for the forms that are
// only skipped: data8, data16, block, block1). false with the error set: a truncated value, a string
// offset outside its section, or a form this reader doesn't know (the message names the form).
static bool form_read(line_reader_t *r, cursor_t *c, uint32_t form, const char **string, uint32_t *value);
// Reads one of version 5's two tables at the cursor: the entry formats, the count, and the entries;
// each entry goes to unit_add_dir (files false) or unit_add_file (files true).
static bool header_table_v5(line_reader_t *r, cursor_t *c, line_unit_t *u, bool files);
// Reads the include_directories and file_names of versions 2 to 4 at the cursor.
static bool header_tables_v2(line_reader_t *r, cursor_t *c, line_unit_t *u);
// Reads a unit's header from the cursor, which starts right after the version field and ends at the
// unit's end; u->version is already set. It fills u (its tables included) and sets *program to where
// the line number program starts.
static bool header_read(line_reader_t *r, cursor_t *c, line_unit_t *u, const uint8_t **program);

// --- a unit's program ---

// Appends the row the registers describe now.
static bool row_emit(line_reader_t *r, const line_unit_t *u, const line_state_t *s, bool end_sequence);
// The registers a sequence starts with.
static void state_reset(const line_unit_t *u, line_state_t *s);
// Runs one extended opcode: the cursor is right after the 0 byte that announces it.
static bool extended_run(line_reader_t *r, cursor_t *c, line_unit_t *u, line_state_t *s);
// Runs the unit's line number program: the cursor spans it, from its first opcode to the unit's end.
static bool program_run(line_reader_t *r, cursor_t *c, line_unit_t *u);

// --- paths and tables ---

// The next capacity of an array that doubles: false when it can't grow, because the count is
// uint32_t or because the bytes would not fit in size_t (a 32-bit host).
static bool capacity_next(uint32_t capacity, size_t element_size, uint32_t *next) {
	uint32_t n;
	if (capacity == 0)
		n = TABLE_FIRST_CAPACITY;
	else if (capacity > UINT32_MAX / 2u)
		return false;
	else
		n = capacity * 2u;
	if ((size_t)n > SIZE_MAX / element_size)
		return false;
	*next = n;
	return true;
}

static bool fail(line_reader_t *r, const char *message) {
	if (r->error != NULL && r->error_size > 0)
		snprintf(r->error, r->error_size, "%s", message);
	return false;
}

static bool cr_string(cursor_t *c, const char **out) {
	if (c->bad)
		return false;
	const uint8_t *nul = memchr(c->p, 0, (size_t)(c->end - c->p));
	if (nul == NULL) {
		c->bad = true;
		return false;
	}
	*out = (const char *)c->p;
	c->p = nul + 1;
	return true;
}

static const char *section_string(const uint8_t *section, size_t size, uint32_t offset) {
	if (section == NULL || offset >= size)
		return NULL;
	const uint8_t *nul = memchr(section + offset, 0, size - offset);
	if (nul == NULL)
		return NULL;
	return (const char *)(section + offset);
}

static bool path_absolute(const char *name) {
	if (name[0] == '/' || name[0] == '\\')
		return true;
	// The letter first: for "" name[1] is past the string, and the name may be a section's last byte (#916).
	if (((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= 'A' && name[0] <= 'Z')) && name[1] == ':')
		return true;
	return false;
}

static char *path_build(const line_unit_t *u, const char *name, uint32_t dir_index) {
	const char *dir = NULL;
	size_t name_len = strlen(name);

	if (!path_absolute(name)) {
		if (u->version >= DWARF_LINE_VERSION_FORMATS) {
			// Version 5: index 0 is the compilation directory, others are in u->dirs
			if (dir_index < u->dir_count) {
				dir = u->dirs[dir_index];
			} else if (u->dir_count > 0) {
				dir = u->dirs[0];
			} else {
				dir = NULL;
			}

			if (dir != NULL && !path_absolute(dir) && dir_index != 0 && u->dir_count > 0) {
				// Relative dir: prepend compilation directory
				const char *comp_dir = u->dirs[0];
				size_t comp_len = strlen(comp_dir);
				size_t dir_len = strlen(dir);
				bool comp_slash = (comp_len > 0 && (comp_dir[comp_len - 1] == '/' || comp_dir[comp_len - 1] == '\\'));
				bool dir_slash = (dir_len > 0 && (dir[dir_len - 1] == '/' || dir[dir_len - 1] == '\\'));

				size_t slash1 = comp_slash ? 0 : 1;
				size_t slash2 = dir_slash ? 0 : 1;
				size_t total = comp_len + slash1 + dir_len + slash2 + name_len + 1;

				char *path = (char *)malloc(total);
				if (path == NULL)
					return NULL;

				size_t pos = 0;
				memcpy(path + pos, comp_dir, comp_len);
				pos += comp_len;
				if (!comp_slash) path[pos++] = '/';
				memcpy(path + pos, dir, dir_len);
				pos += dir_len;
				if (!dir_slash) path[pos++] = '/';
				memcpy(path + pos, name, name_len);
				pos += name_len;
				path[pos] = '\0';

				for (size_t i = 0; i < pos; i++)
					if (path[i] == '\\') path[i] = '/';

				return path;
			}
		} else {
			// Versions 2-4: index 0 is comp dir (not in .debug_line), index n >= 1 is u->dirs[n-1]
			if (dir_index >= 1 && dir_index <= u->dir_count) {
				dir = u->dirs[dir_index - 1];
			} else {
				//? the compilation directory is DW_AT_comp_dir in .debug_info, which this reader does not read: the path stays relative
				dir = NULL;
			}
		}
	}

	if (dir == NULL) {
		char *path = (char *)malloc(name_len + 1);
		if (path == NULL)
			return NULL;
		memcpy(path, name, name_len);
		path[name_len] = '\0';
		for (size_t i = 0; i < name_len; i++)
			if (path[i] == '\\') path[i] = '/';
		return path;
	}

	// dir is not NULL
	size_t dir_len = strlen(dir);
	bool dir_slash = (dir_len > 0 && (dir[dir_len - 1] == '/' || dir[dir_len - 1] == '\\'));
	size_t total = dir_len + (dir_slash ? 0 : 1) + name_len + 1;

	char *path = (char *)malloc(total);
	if (path == NULL)
		return NULL;

	size_t pos = 0;
	memcpy(path + pos, dir, dir_len);
	pos += dir_len;
	if (!dir_slash) path[pos++] = '/';
	memcpy(path + pos, name, name_len);
	pos += name_len;
	path[pos] = '\0';

	for (size_t i = 0; i < pos; i++)
		if (path[i] == '\\') path[i] = '/';

	return path;
}

static bool files_intern(line_reader_t *r, const char *path, uint32_t *index) {
	for (uint32_t i = 0; i < r->out->file_count; i++) {
		if (strcmp(r->out->files[i], path) == 0) {
			*index = i;
			return true;
		}
	}

	if (r->out->file_count == r->file_capacity) {
		uint32_t new_cap;
		if (!capacity_next(r->file_capacity, sizeof(char *), &new_cap))
			return fail(r, "too many files");
		char **tmp = (char **)realloc(r->out->files, new_cap * sizeof(char *));
		if (tmp == NULL)
			return fail(r, "out of memory");
		r->out->files = tmp;
		r->file_capacity = new_cap;
	}

	size_t len = strlen(path);
	char *copy = (char *)malloc(len + 1);
	if (copy == NULL)
		return fail(r, "out of memory");
	memcpy(copy, path, len + 1);

	*index = r->out->file_count;
	r->out->files[r->out->file_count] = copy;
	r->out->file_count++;
	return true;
}

static bool unit_add_dir(line_reader_t *r, line_unit_t *u, const char *dir) {
	if (u->dir_count == u->dir_capacity) {
		uint32_t new_cap;
		if (!capacity_next(u->dir_capacity, sizeof(const char *), &new_cap))
			return fail(r, "too many directories");
		const char **tmp = (const char **)realloc(u->dirs, new_cap * sizeof(const char *));
		if (tmp == NULL)
			return fail(r, "out of memory");
		u->dirs = tmp;
		u->dir_capacity = new_cap;
	}
	u->dirs[u->dir_count] = dir;
	u->dir_count++;
	return true;
}

static bool unit_add_file(line_reader_t *r, line_unit_t *u, const char *name, uint32_t dir_index) {
	char *path = path_build(u, name, dir_index);
	if (path == NULL)
		return fail(r, "out of memory");

	uint32_t index;
	bool ok = files_intern(r, path, &index);
	free(path);
	if (!ok)
		return false;

	if (u->file_count == u->file_capacity) {
		uint32_t new_cap;
		if (!capacity_next(u->file_capacity, sizeof(uint32_t), &new_cap))
			return fail(r, "too many files");
		uint32_t *tmp = (uint32_t *)realloc(u->files, new_cap * sizeof(uint32_t));
		if (tmp == NULL)
			return fail(r, "out of memory");
		u->files = tmp;
		u->file_capacity = new_cap;
	}
	u->files[u->file_count] = index;
	u->file_count++;
	return true;
}

static void unit_free(line_unit_t *u) {
	free((void *)u->dirs);
	free(u->files);
	memset(u, 0, sizeof(*u));
}

static bool rows_append(line_reader_t *r, const dwarf_line_row_t *row) {
	if (r->out->row_count == 0xFFFFFFFFu)
		return fail(r, "too many line rows");

	if (r->out->row_count == r->row_capacity) {
		uint32_t new_cap;
		if (!capacity_next(r->row_capacity, sizeof(dwarf_line_row_t), &new_cap))
			return fail(r, "too many line rows");
		dwarf_line_row_t *tmp = (dwarf_line_row_t *)realloc(r->out->rows, new_cap * sizeof(dwarf_line_row_t));
		if (tmp == NULL)
			return fail(r, "out of memory");
		r->out->rows = tmp;
		r->row_capacity = new_cap;
	}

	r->out->rows[r->out->row_count] = *row;
	r->out->row_count++;
	return true;
}

// --- a unit's header ---

static bool skip_bytes(cursor_t *c, size_t n) {
	if (n > (size_t)(c->end - c->p)) { c->bad = true; return false; }
	c->p += n;
	return true;
}

static bool form_read(line_reader_t *r, cursor_t *c, uint32_t form, const char **string, uint32_t *value) {
	*string = NULL;
	*value = 0;
	switch (form) {
	case DW_FORM_string:
		return cr_string(c, string);
	case DW_FORM_line_strp: {
		uint32_t offset;
		if (!cr_u32(c, &offset)) return false;
		*string = section_string(r->line_str, r->line_str_size, offset);
		return *string != NULL ? true : fail(r, "a string offset outside .debug_line_str");
	}
	case DW_FORM_strp: {
		uint32_t offset;
		if (!cr_u32(c, &offset)) return false;
		*string = section_string(r->str, r->str_size, offset);
		return *string != NULL ? true : fail(r, "a string offset outside .debug_str");
	}
	case DW_FORM_udata:
		return cr_uleb(c, value);
	case DW_FORM_sdata: {
		int32_t v;
		if (!cr_sleb(c, &v)) return false;
		*value = (uint32_t)v;
		return true;
	}
	case DW_FORM_data1:
		return cr_u8(c, (uint8_t *)value);
	case DW_FORM_data2:
		return cr_u16(c, (uint16_t *)value);
	case DW_FORM_data4:
		return cr_u32(c, value);
	case DW_FORM_data8:
		return skip_bytes(c, 8u);
	case DW_FORM_data16:
		return skip_bytes(c, 16u);
	case DW_FORM_block: {
		uint32_t len;
		if (!cr_uleb(c, &len)) return false;
		return skip_bytes(c, (size_t)len);
	}
	case DW_FORM_block1: {
		uint8_t len;
		if (!cr_u8(c, &len)) return false;
		return skip_bytes(c, (size_t)len);
	}
	default:
		if (r->error != NULL && r->error_size > 0)
			snprintf(r->error, r->error_size, "unknown form 0x%x in a line table entry", (unsigned)form);
		return false;
	}
}

//ok, 19-11-2026: the most a u8 count can announce (DWARF 5, 6.2.4.1)
#define FORMAT_MAX	255u

static bool header_table_v5(line_reader_t *r, cursor_t *c, line_unit_t *u, bool files) {
	uint8_t format_count;
	if (!cr_u8(c, &format_count)) return fail(r, "truncated line table");
	uint32_t types[FORMAT_MAX];
	uint32_t forms[FORMAT_MAX];
	for (uint32_t i = 0; i < format_count; i++) {
		if (!cr_uleb(c, &types[i]) || !cr_uleb(c, &forms[i]))
			return fail(r, "truncated line table");
	}
	uint32_t count;
	if (!cr_uleb(c, &count)) return fail(r, "truncated line table");
	if (count > 0 && format_count == 0)
		return fail(r, "line table entries with no format");
	for (uint32_t i = 0; i < count; i++) {
		const char *name = NULL;
		uint32_t dir_index = 0;
		for (uint32_t j = 0; j < format_count; j++) {
			const char *s = NULL;
			uint32_t v = 0;
			if (!form_read(r, c, forms[j], &s, &v)) {
				if (c->bad) return fail(r, "truncated line table");
				return false;
			}
			if (types[j] == DW_LNCT_path) {
				if (s == NULL) return fail(r, "a path that is not a string");
				name = s;
			} else if (types[j] == DW_LNCT_directory_index) {
				dir_index = v;
			}
		}
		if (!files) {
			if (!unit_add_dir(r, u, name != NULL ? name : "")) return false;
		} else {
			if (!unit_add_file(r, u, name != NULL ? name : UNKNOWN_FILE, dir_index)) return false;
		}
	}
	if (c->bad) return fail(r, "truncated line table");
	return true;
}

static bool header_tables_v2(line_reader_t *r, cursor_t *c, line_unit_t *u) {
	for (;;) {
		const char *dir;
		if (!cr_string(c, &dir)) return fail(r, "truncated line table");
		if (dir[0] == '\0') break;
		if (!unit_add_dir(r, u, dir)) return false;
	}
	for (;;) {
		const char *name;
		if (!cr_string(c, &name)) return fail(r, "truncated line table");
		if (name[0] == '\0') break;
		uint32_t dir_index, mtime, length;
		if (!cr_uleb(c, &dir_index) || !cr_uleb(c, &mtime) || !cr_uleb(c, &length))
			return fail(r, "truncated line table");
		if (!unit_add_file(r, u, name, dir_index)) return false;
	}
	if (c->bad) return fail(r, "truncated line table");
	return true;
}

static bool header_read(line_reader_t *r, cursor_t *c, line_unit_t *u, const uint8_t **program) {
	if (u->version >= DWARF_LINE_VERSION_FORMATS) {
		uint8_t address_size, segment_selector_size;
		if (!cr_u8(c, &address_size)) return fail(r, "truncated line program header");
		if (address_size != DWARF_ADDRESS_SIZE)
			return fail(r, "a line table with an address size that is not 4");
		if (!cr_u8(c, &segment_selector_size)) return fail(r, "truncated line program header");
	}
	uint32_t header_length;
	if (!cr_u32(c, &header_length)) return fail(r, "truncated line program header");
	if ((size_t)header_length > (size_t)(c->end - c->p))
		return fail(r, "a line program header longer than its unit");
	*program = c->p + header_length;
	cursor_t h = { c->p, *program, false };
	uint8_t min_inst_length;
	if (!cr_u8(&h, &min_inst_length)) return fail(r, "truncated line program header");
	u->min_inst_length = min_inst_length;
	if (u->version >= DWARF_LINE_VERSION_OPS) {
		uint8_t max_ops;
		if (!cr_u8(&h, &max_ops)) return fail(r, "truncated line program header");
	}
	uint8_t default_is_stmt;
	if (!cr_u8(&h, &default_is_stmt)) return fail(r, "truncated line program header");
	u->default_is_stmt = default_is_stmt != 0;
	uint8_t line_base_u8, line_range, opcode_base;
	if (!cr_u8(&h, &line_base_u8)) return fail(r, "truncated line program header");
	u->line_base = (int8_t)line_base_u8;
	if (!cr_u8(&h, &line_range)) return fail(r, "truncated line program header");
	u->line_range = line_range;
	if (!cr_u8(&h, &opcode_base)) return fail(r, "truncated line program header");
	u->opcode_base = opcode_base;
	u->opcode_lengths = h.p;
	if (opcode_base >= 1) {
		size_t n = (size_t)opcode_base - 1u;
		if (n > (size_t)(h.end - h.p)) { h.bad = true; }
		else h.p += n;
	}
	if (h.bad) return fail(r, "truncated line program header");
	if (line_range == 0) return fail(r, "a line table with line_range 0");
	if (u->version >= DWARF_LINE_VERSION_FORMATS) {
		if (!header_table_v5(r, &h, u, false)) return false;
		if (!header_table_v5(r, &h, u, true)) return false;
	} else {
		if (!header_tables_v2(r, &h, u)) return false;
	}
	return true;
}

// --- a unit's program ---

static bool row_emit(line_reader_t *r, const line_unit_t *u, const line_state_t *s, bool end_sequence) {
	dwarf_line_row_t row;
	uint32_t file_index;
	bool v5 = u->version >= DWARF_LINE_VERSION_FORMATS;
	uint32_t reg = s->file;
	uint32_t table_index;

	if (v5)
		table_index = reg;
	else
		table_index = reg - 1;

	if (table_index < u->file_count)
		file_index = u->files[table_index];
	else {
		if (!files_intern(r, UNKNOWN_FILE, &file_index))
			return false;
	}

	row.address = s->address;
	row.file = file_index;
	row.line = s->line;
	row.is_stmt = s->is_stmt;
	row.end_sequence = end_sequence;
	row.discriminator = s->discriminator;
	return rows_append(r, &row);
}

static void state_reset(const line_unit_t *u, line_state_t *s) {
	s->address = 0;
	s->file = LINE_INITIAL_FILE;
	s->line = LINE_INITIAL_LINE;
	s->is_stmt = u->default_is_stmt;
	s->discriminator = 0;
}

static bool extended_run(line_reader_t *r, cursor_t *c, line_unit_t *u, line_state_t *s) {
	uint32_t length;
	cursor_t e;
	uint8_t sub;

	if (!cr_uleb(c, &length))
		return fail(r, "a truncated extended opcode");
	if (length < 1 || length > (uint32_t)(c->end - c->p))
		return fail(r, "a truncated extended opcode");

	e.p = c->p;
	e.end = c->p + length;
	e.bad = false;
	c->p += length;

	if (!cr_u8(&e, &sub))
		return fail(r, "a truncated extended opcode");

	switch (sub) {
	case DW_LNE_end_sequence:
		if (!row_emit(r, u, s, true))
			return false;
		state_reset(u, s);
		break;
	case DW_LNE_set_address:
		if (length != 1 + DWARF_ADDRESS_SIZE)
			return fail(r, "DW_LNE_set_address with an address that is not 4 bytes");
		if (!cr_u32(&e, &s->address))
			return fail(r, "a truncated DW_LNE_set_address");
		break;
	case DW_LNE_set_discriminator:
		if (!cr_uleb(&e, &s->discriminator))
			return fail(r, "a truncated DW_LNE_set_discriminator");
		break;
	case DW_LNE_define_file:
		if (u->version < DWARF_LINE_VERSION_FORMATS) {
			const char *name;
			uint32_t dir_index;
			uint32_t mtime;
			uint32_t file_length;
			if (!cr_string(&e, &name))
				return fail(r, "a truncated DW_LNE_define_file");
			if (!cr_uleb(&e, &dir_index) || !cr_uleb(&e, &mtime) || !cr_uleb(&e, &file_length))
				return fail(r, "a truncated DW_LNE_define_file");
			if (!unit_add_file(r, u, name, dir_index))
				return false;
		}
		break;
	default:
		break;
	}
	return true;
}

static bool program_run(line_reader_t *r, cursor_t *c, line_unit_t *u) {
	line_state_t s;
	state_reset(u, &s);

	while (c->p < c->end) {
		uint8_t opcode;
		if (!cr_u8(c, &opcode))
			return fail(r, "a truncated line number program");

		if (opcode == 0) {
			if (!extended_run(r, c, u, &s))
				return false;
		} else if (opcode >= u->opcode_base) {
			uint32_t adj = (uint32_t)(opcode - u->opcode_base);
			s.address += (adj / u->line_range) * u->min_inst_length;
			s.line += (uint32_t)(u->line_base + (int32_t)(adj % u->line_range));
			if (!row_emit(r, u, &s, false))
				return false;
			s.discriminator = 0;
		} else {
			switch (opcode) {
			case DW_LNS_copy:
				if (!row_emit(r, u, &s, false))
					return false;
				s.discriminator = 0;
				break;
			case DW_LNS_advance_pc: {
				uint32_t adv;
				if (!cr_uleb(c, &adv))
					return fail(r, "a truncated line number program");
				s.address += adv * u->min_inst_length;
				break;
			}
			case DW_LNS_advance_line: {
				int32_t adv;
				if (!cr_sleb(c, &adv))
					return fail(r, "a truncated line number program");
				s.line += (uint32_t)adv;
				break;
			}
			case DW_LNS_set_file: {
				uint32_t f;
				if (!cr_uleb(c, &f))
					return fail(r, "a truncated line number program");
				s.file = f;
				break;
			}
			case DW_LNS_set_column: {
				uint32_t col;
				if (!cr_uleb(c, &col))
					return fail(r, "a truncated line number program");
				break;
			}
			case DW_LNS_negate_stmt:
				s.is_stmt = !s.is_stmt;
				break;
			case DW_LNS_set_basic_block:
			case DW_LNS_set_prologue_end:
			case DW_LNS_set_epilogue_begin:
				break;
			case DW_LNS_const_add_pc:
				s.address += ((uint32_t)(DW_LNS_LAST_OPCODE - u->opcode_base) / u->line_range) * u->min_inst_length;
				break;
			case DW_LNS_fixed_advance_pc: {
				uint16_t adv;
				if (!cr_u16(c, &adv))
					return fail(r, "a truncated line number program");
				s.address += adv;
				break;
			}
			case DW_LNS_set_isa: {
				uint32_t isa;
				if (!cr_uleb(c, &isa))
					return fail(r, "a truncated line number program");
				break;
			}
			default: {
				uint32_t n = u->opcode_lengths[opcode - 1];
				for (uint32_t i = 0; i < n; i++) {
					uint32_t operand;
					if (!cr_uleb(c, &operand))
						return fail(r, "a truncated line number program");
				}
				break;
			}
			}
		}

		if (c->bad)
			return fail(r, "a truncated line number program");
	}
	return true;
}

static bool dwarf_line_read_unit(line_reader_t *r, const uint8_t *debug_line, size_t debug_line_size, size_t *pos) {
	uint32_t unit_length;
	cursor_t header_cursor;
	uint16_t version;
	line_unit_t u;
	const uint8_t *program;
	bool ok;

	if (debug_line_size - *pos < 4)
		return fail(r, "a truncated unit in .debug_line");

	header_cursor.p = debug_line + *pos;
	header_cursor.end = debug_line + debug_line_size;
	header_cursor.bad = false;
	if (!cr_u32(&header_cursor, &unit_length))
		return fail(r, "a truncated unit in .debug_line");
	if (unit_length == DWARF64_ESCAPE)
		return fail(r, "64-bit DWARF is not supported");
	if (unit_length > (uint32_t)(debug_line_size - *pos - 4))
		return fail(r, "a unit longer than .debug_line");

	{
		cursor_t c;
		c.p = debug_line + *pos + 4;
		c.end = c.p + unit_length;
		c.bad = false;

		if (!cr_u16(&c, &version))
			return fail(r, "a truncated unit in .debug_line");
		if (version < DWARF_LINE_VERSION_MIN || version > DWARF_LINE_VERSION_MAX) {
			if (r->error != NULL && r->error_size > 0)
				snprintf(r->error, r->error_size, "unsupported .debug_line version %u", (unsigned)version);
			return false;
		}

		memset(&u, 0, sizeof(u));
		u.version = version;

		ok = header_read(r, &c, &u, &program);
		if (ok) {
			cursor_t pc;
			pc.p = program;
			pc.end = c.end;
			pc.bad = false;
			ok = program_run(r, &pc, &u);
		}
		// The unit's file table outlives it (#398): DW_AT_call_file numbers its entries.
		if (ok) {
			dwarf_line_unit_t *units = realloc(r->out->units, (r->out->unit_count + 1u) * sizeof(*units));

			if (units == NULL) {
				ok = fail(r, "no memory for the units' file tables");
			} else {
				r->out->units = units;
				units[r->out->unit_count].offset = (uint32_t)*pos;
				units[r->out->unit_count].version = version;
				units[r->out->unit_count].files = u.files;
				units[r->out->unit_count].file_count = u.file_count;
				r->out->unit_count++;
				u.files = NULL;
			}
		}
		unit_free(&u);
	}

	*pos += 4 + (size_t)unit_length;
	return ok;
}

bool dwarf_line_read(dwarf_line_t *out,
	const uint8_t *debug_line, size_t debug_line_size,
	const uint8_t *line_str, size_t line_str_size,
	const uint8_t *str, size_t str_size,
	char *error, size_t error_size) {
	line_reader_t r;
	size_t pos;
	bool ok;

	memset(out, 0, sizeof(*out));
	if (debug_line == NULL || debug_line_size == 0)
		return true;

	r.out = out;
	r.file_capacity = 0;
	r.row_capacity = 0;
	r.line_str = line_str;
	r.line_str_size = line_str_size;
	r.str = str;
	r.str_size = str_size;
	r.error = error;
	r.error_size = error_size;

	pos = 0;
	ok = true;
	while (ok && pos < debug_line_size)
		ok = dwarf_line_read_unit(&r, debug_line, debug_line_size, &pos);

	if (!ok)
		dwarf_line_free(out);
	return ok;
}

void dwarf_line_free(dwarf_line_t *lines) {
	uint32_t i;

	if (lines == NULL)
		return;
	for (i = 0; i < lines->file_count; i++)
		free(lines->files[i]);
	free(lines->files);
	free(lines->rows);
	for (i = 0; i < lines->unit_count; i++)
		free(lines->units[i].files);
	free(lines->units);
	memset(lines, 0, sizeof(*lines));
}

bool dwarf_line_unit_file(const dwarf_line_t *lines, uint32_t unit_offset, uint32_t file, uint32_t *index) {
	uint32_t lo = 0, hi = lines->unit_count;

	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2u;

		if (lines->units[mid].offset < unit_offset)
			lo = mid + 1u;
		else
			hi = mid;
	}
	if (lo == lines->unit_count || lines->units[lo].offset != unit_offset)
		return false;
	{
		const dwarf_line_unit_t *u = &lines->units[lo];
		uint32_t entry;

		// Version 5 numbers the file entries from 0, the earlier versions from 1 (6.2.4, item 20; 6.2.5.1).
		if (u->version >= DWARF_LINE_VERSION_FORMATS)
			entry = file;
		else if (file == 0u)
			return false;
		else
			entry = file - 1u;
		if (entry >= u->file_count)
			return false;
		*index = u->files[entry];
	}
	return true;
}
