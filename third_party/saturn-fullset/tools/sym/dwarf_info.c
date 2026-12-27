/**
 *    Name:         dwarf_info.c
 *    Description:  A reader for the functions GCC inlined (#398): every DW_TAG_inlined_subroutine of .debug_info
 *                  (DWARF versions 2 to 5, 32-bit), with its code's ranges, its name and the line of its call.
 *                  And the source file of every function and variable that has an address (#692).
 *    Version:      0.2.0
 *    Created:      02-12-2026
 *    Modified:     24-12-2026 (0.2.0: the places, #692); 02-12-2026
 *    Author:       Sebastian Toyos
 *
 *    The numbers are DWARF 5's (sections 7.5 to 7.25), which keeps the earlier versions' ones. What binutils does
 *    (addr2line -f -i, bfd/dwarf2.c) is the reference satsym_test.py compares with, so where the standard leaves a
 *    choice the comment says which one binutils makes.
 */

#include "dwarf_info.h"

#include "cursor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// --- the standard's numbers ---

#define DWARF_INFO_VERSION_MIN		2u
#define DWARF_INFO_VERSION_MAX		5u
#define DWARF_VERSION_5			5u
#define DWARF64_ESCAPE			0xffffffffu	// a unit_length that announces 64-bit DWARF (7.4)
#define DWARF_ADDRESS_SIZE		4u		// the SH-2's addresses
#define DWARF_OFFSET_SIZE		4u		// 32-bit DWARF

// Unit types (7.5.1.1).
#define DW_UT_compile			0x01u
#define DW_UT_type			0x02u
#define DW_UT_partial			0x03u
#define DW_UT_skeleton			0x04u
#define DW_UT_split_compile		0x05u
#define DW_UT_split_type		0x06u
#define DWARF_UNIT_ID_SIZE		8u		// the dwo_id or type signature some unit types carry

// Tags (7.5.3).
#define DW_TAG_inlined_subroutine	0x1du
#define DW_TAG_subprogram		0x2eu
#define DW_TAG_variable			0x34u

// Attributes (7.5.4).
#define DW_AT_location			0x02u
#define DW_AT_name			0x03u
#define DW_AT_stmt_list			0x10u
#define DW_AT_low_pc			0x11u
#define DW_AT_high_pc			0x12u
#define DW_AT_abstract_origin		0x31u
#define DW_AT_specification		0x47u
#define DW_AT_ranges			0x55u
#define DW_AT_call_file			0x58u
#define DW_AT_call_line			0x59u
#define DW_AT_linkage_name		0x6eu
#define DW_AT_str_offsets_base		0x72u
#define DW_AT_addr_base			0x73u
#define DW_AT_rnglists_base		0x74u
#define DW_AT_MIPS_linkage_name		0x2007u		// GCC's before DWARF 4 had DW_AT_linkage_name

// Forms (7.5.6).
#define DW_FORM_addr			0x01u
#define DW_FORM_block2			0x03u
#define DW_FORM_block4			0x04u
#define DW_FORM_data2			0x05u
#define DW_FORM_data4			0x06u
#define DW_FORM_data8			0x07u
#define DW_FORM_string			0x08u
#define DW_FORM_block			0x09u
#define DW_FORM_block1			0x0au
#define DW_FORM_data1			0x0bu
#define DW_FORM_flag			0x0cu
#define DW_FORM_sdata			0x0du
#define DW_FORM_strp			0x0eu
#define DW_FORM_udata			0x0fu
#define DW_FORM_ref_addr		0x10u
#define DW_FORM_ref1			0x11u
#define DW_FORM_ref2			0x12u
#define DW_FORM_ref4			0x13u
#define DW_FORM_ref8			0x14u
#define DW_FORM_ref_udata		0x15u
#define DW_FORM_indirect		0x16u
#define DW_FORM_sec_offset		0x17u
#define DW_FORM_exprloc			0x18u
#define DW_FORM_flag_present		0x19u
#define DW_FORM_strx			0x1au
#define DW_FORM_addrx			0x1bu
#define DW_FORM_ref_sup4		0x1cu
#define DW_FORM_strp_sup		0x1du
#define DW_FORM_data16			0x1eu
#define DW_FORM_line_strp		0x1fu
#define DW_FORM_ref_sig8		0x20u
#define DW_FORM_implicit_const		0x21u
#define DW_FORM_loclistx		0x22u
#define DW_FORM_rnglistx		0x23u
#define DW_FORM_ref_sup8		0x24u
#define DW_FORM_strx1			0x25u
#define DW_FORM_strx2			0x26u
#define DW_FORM_strx3			0x27u
#define DW_FORM_strx4			0x28u
#define DW_FORM_addrx1			0x29u
#define DW_FORM_addrx2			0x2au
#define DW_FORM_addrx3			0x2bu
#define DW_FORM_addrx4			0x2cu
#define DWARF_DATA16_SIZE		16u
#define DWARF_DATA8_SIZE		8u
#define DWARF_INDIRECT_DEPTH		4u		// an indirect form naming an indirect form: no compiler writes it

// The one operation of a variable's location that is a fixed address (7.7.1).
#define DW_OP_addr			0x03u

// Range list entries (7.25).
#define DW_RLE_end_of_list		0x00u
#define DW_RLE_base_addressx		0x01u
#define DW_RLE_startx_endx		0x02u
#define DW_RLE_startx_length		0x03u
#define DW_RLE_offset_pair		0x04u
#define DW_RLE_base_address		0x05u
#define DW_RLE_start_end		0x06u
#define DW_RLE_start_length		0x07u
// In .debug_ranges (2.17.3, DWARF 4): a pair whose start is the largest address selects a new base.
#define DWARF_RANGES_BASE_SELECT	0xffffffffu

// Where a version 5 unit's .debug_str_offsets and .debug_addr entries start when the unit has no base attribute:
// right after their sections' 8-byte header (7.26, 7.27).
#define DWARF_TABLE_HEADER_SIZE		8u

// An abstract origin's or a specification's name may be one more step away; binutils follows them recursively, with
// a limit of its own. A cycle in a damaged ELF stops here.
#define NAME_HOPS_MAX			16u

#define TABLE_FIRST_CAPACITY		64u

// --- what is read ---

typedef struct attr_spec {
	uint32_t attr;
	uint32_t form;
	int32_t implicit;		// DW_FORM_implicit_const's value, from the abbreviation
} attr_spec_t;

typedef struct abbrev {
	uint32_t code;
	uint32_t tag;
	bool children;
	uint32_t spec_first;		// into the table's specs
	uint32_t spec_count;
} abbrev_t;

// One abbreviation table, by its offset in .debug_abbrev: units share them.
typedef struct abbrev_table {
	uint32_t offset;
	abbrev_t *abbrevs;
	uint32_t abbrev_count;
	attr_spec_t *specs;
	uint32_t spec_count;
} abbrev_table_t;

// The class of an attribute's value, as far as this reader needs it.
typedef enum value_kind {
	VALUE_NONE,			// a form whose value isn't kept (a block, an expression, a flag)
	VALUE_ADDRESS,			// DW_FORM_addr, or an addrx resolved
	VALUE_CONSTANT,			// data1/2/4, udata, sdata, implicit_const; data8 when it fits
	VALUE_OFFSET,			// sec_offset (a section offset)
	VALUE_REFERENCE,		// an offset in .debug_info, from the section's start
	VALUE_STRING,
	VALUE_STRX,			// an index into .debug_str_offsets, resolved once the unit's base is known
	VALUE_ADDRX,			// an index into .debug_addr, the same
	VALUE_RNGLISTX			// an index into .debug_rnglists' offsets, the same
} value_kind_t;

typedef struct value {
	value_kind_t kind;
	uint32_t number;
	const char *string;
} value_t;

// A DIE whose name an inlined call may need: kept for every DIE that has a name or points at one.
typedef struct named_die {
	uint32_t offset;
	const char *name;
	const char *linkage;
	uint32_t origin;		// DW_AT_abstract_origin, or DWARF_INFO_NONE
	uint32_t specification;	// DW_AT_specification, or DWARF_INFO_NONE
} named_die_t;

// An inlined call as it is read, before the calls with no code are dropped.
typedef struct raw_inline {
	uint32_t parent;
	uint32_t origin;
	uint32_t call_file;
	uint32_t call_line;
	uint32_t stmt_list;		// the unit's DW_AT_stmt_list, or DWARF_INFO_NONE
	uint32_t range_first;
	uint32_t range_count;
} raw_inline_t;

// A function or variable with an address, as it is read: its file is found once every unit is.
typedef struct raw_place {
	uint32_t address;
	uint32_t die;
} raw_place_t;

// Where each unit starts in .debug_info, in the section's order, and its name.
typedef struct unit_name {
	uint32_t start;
	const char *name;
} unit_name_t;

// A unit's own values (the compile unit DIE's), which its other DIEs read through.
typedef struct unit {
	uint16_t version;
	uint32_t start;			// the unit's offset in .debug_info: CU-relative references count from it
	uint32_t end;
	uint32_t base;			// DW_AT_low_pc of the compile unit: the base address of its range lists
	uint32_t stmt_list;
	uint32_t str_offsets_base;
	uint32_t addr_base;
	uint32_t rnglists_base;
	bool rnglists_base_given;
} unit_t;

typedef struct reader {
	const dwarf_info_sections_t *s;
	const dwarf_line_t *lines;
	abbrev_table_t *tables;
	uint32_t table_count;
	named_die_t *named;
	uint32_t named_count;
	uint32_t named_capacity;
	raw_inline_t *raw;
	uint32_t raw_count;
	uint32_t raw_capacity;
	dwarf_info_range_t *ranges;
	uint32_t range_count;
	uint32_t range_capacity;
	raw_place_t *places;
	uint32_t place_count;
	uint32_t place_capacity;
	unit_name_t *units;
	uint32_t unit_count;
	uint32_t unit_capacity;
	uint32_t *stack;		// for each open level of the tree, the innermost inlined call around it
	uint32_t stack_count;
	uint32_t stack_capacity;
	char *error;
	size_t error_size;
} reader_t;

// --- helpers ---

static bool fail(reader_t *r, const char *format, uint32_t a, uint32_t b) {
	if (r->error != NULL && r->error_size > 0)
		snprintf(r->error, r->error_size, format, (unsigned)a, (unsigned)b);
	return false;
}

// Makes room for one more element of an array that doubles; false when there is no memory.
static bool grow(void **array, uint32_t *capacity, uint32_t count, size_t element_size) {
	uint32_t next;
	void *p;

	if (count < *capacity)
		return true;
	if (*capacity == 0u)
		next = TABLE_FIRST_CAPACITY;
	else if (*capacity > 0x7FFFFFFFu / 2u)
		return false;
	else
		next = *capacity * 2u;
	if ((size_t)next > (size_t)-1 / element_size)
		return false;
	p = realloc(*array, (size_t)next * element_size);
	if (p == NULL)
		return false;
	*array = p;
	*capacity = next;
	return true;
}

// The NUL-terminated string at offset of a section; NULL when it isn't all inside it.
static const char *section_string(const uint8_t *section, size_t size, uint32_t offset) {
	if (section == NULL || (size_t)offset >= size)
		return NULL;
	if (memchr(section + offset, 0, size - offset) == NULL)
		return NULL;
	return (const char *)(section + offset);
}

static bool read_be(const uint8_t *section, size_t size, uint32_t offset, uint32_t bytes, uint32_t *out) {
	uint32_t v = 0;

	if (section == NULL || (size_t)offset > size || bytes > size - offset)
		return false;
	for (uint32_t i = 0; i < bytes; i++)
		v = (v << 8) | section[offset + i];
	*out = v;
	return true;
}

static bool cr_skip(cursor_t *c, uint32_t n) {
	if (c->bad || (size_t)(c->end - c->p) < n) {
		c->bad = true;
		return false;
	}
	c->p += n;
	return true;
}

static bool cr_be(cursor_t *c, uint32_t bytes, uint32_t *out) {
	uint32_t v = 0;

	for (uint32_t i = 0; i < bytes; i++) {
		uint8_t b;

		if (!cr_u8(c, &b))
			return false;
		v = (v << 8) | b;
	}
	*out = v;
	return true;
}

// --- abbreviations ---

static abbrev_table_t *abbrev_table_get(reader_t *r, uint32_t offset) {
	abbrev_table_t t;
	cursor_t c;
	uint32_t abbrev_capacity = 0;
	uint32_t spec_capacity = 0;

	for (uint32_t i = 0; i < r->table_count; i++) {
		if (r->tables[i].offset == offset)
			return &r->tables[i];
	}
	if (r->s->abbrev == NULL || (size_t)offset >= r->s->abbrev_size) {
		fail(r, "an abbreviation table at 0x%x, past .debug_abbrev", offset, 0);
		return NULL;
	}

	memset(&t, 0, sizeof(t));
	t.offset = offset;
	c.p = r->s->abbrev + offset;
	c.end = r->s->abbrev + r->s->abbrev_size;
	c.bad = false;
	for (;;) {
		abbrev_t a;
		uint8_t children;

		if (!cr_uleb(&c, &a.code))
			break;
		if (a.code == 0u)
			break;
		if (!cr_uleb(&c, &a.tag) || !cr_u8(&c, &children))
			break;
		a.children = (children != 0u);
		a.spec_first = t.spec_count;
		a.spec_count = 0;
		for (;;) {
			attr_spec_t sp;

			sp.implicit = 0;
			if (!cr_uleb(&c, &sp.attr) || !cr_uleb(&c, &sp.form))
				break;
			if (sp.attr == 0u && sp.form == 0u)
				break;
			if (sp.form == DW_FORM_implicit_const && !cr_sleb(&c, &sp.implicit))
				break;
			if (!grow((void **)&t.specs, &spec_capacity, t.spec_count, sizeof(*t.specs))) {
				free(t.specs);
				free(t.abbrevs);
				fail(r, "no memory for the abbreviations", 0, 0);
				return NULL;
			}
			t.specs[t.spec_count++] = sp;
			a.spec_count++;
		}
		if (c.bad)
			break;
		if (!grow((void **)&t.abbrevs, &abbrev_capacity, t.abbrev_count, sizeof(*t.abbrevs))) {
			free(t.specs);
			free(t.abbrevs);
			fail(r, "no memory for the abbreviations", 0, 0);
			return NULL;
		}
		t.abbrevs[t.abbrev_count++] = a;
	}
	if (c.bad) {
		free(t.specs);
		free(t.abbrevs);
		fail(r, "a truncated abbreviation table at 0x%x", offset, 0);
		return NULL;
	}

	{
		abbrev_table_t *tables = realloc(r->tables, (r->table_count + 1u) * sizeof(*tables));

		if (tables == NULL) {
			free(t.specs);
			free(t.abbrevs);
			fail(r, "no memory for the abbreviations", 0, 0);
			return NULL;
		}
		r->tables = tables;
		r->tables[r->table_count] = t;
		return &r->tables[r->table_count++];
	}
}

// GCC numbers a table's abbreviations from 1 in order, so the code is first tried as the index.
static const abbrev_t *abbrev_find(const abbrev_table_t *t, uint32_t code) {
	if (code >= 1u && code <= t->abbrev_count && t->abbrevs[code - 1u].code == code)
		return &t->abbrevs[code - 1u];
	for (uint32_t i = 0; i < t->abbrev_count; i++) {
		if (t->abbrevs[i].code == code)
			return &t->abbrevs[i];
	}
	return NULL;
}

// --- values ---

// Reads one attribute's value at the cursor into v. A form this reader can't size fails, naming it: skipping it
// wrongly would read every DIE after it as something else.
static bool value_read(reader_t *r, cursor_t *c, const unit_t *u, uint32_t form, int32_t implicit, value_t *v,
	uint32_t depth) {
	uint32_t n = 0;
	uint8_t b8;
	uint16_t b16;

	v->kind = VALUE_NONE;
	v->number = 0;
	v->string = NULL;
	switch (form) {
	case DW_FORM_addr:
		v->kind = VALUE_ADDRESS;
		return cr_u32(c, &v->number);
	case DW_FORM_data1:
	case DW_FORM_ref1:
	case DW_FORM_flag:
	case DW_FORM_strx1:
	case DW_FORM_addrx1:
		if (!cr_u8(c, &b8))
			return false;
		n = b8;
		break;
	case DW_FORM_data2:
	case DW_FORM_ref2:
	case DW_FORM_strx2:
	case DW_FORM_addrx2:
		if (!cr_u16(c, &b16))
			return false;
		n = b16;
		break;
	case DW_FORM_strx3:
	case DW_FORM_addrx3:
		if (!cr_be(c, 3u, &n))
			return false;
		break;
	case DW_FORM_data4:
	case DW_FORM_ref4:
	case DW_FORM_strx4:
	case DW_FORM_addrx4:
	case DW_FORM_ref_sup4:
	case DW_FORM_strp_sup:
		if (!cr_u32(c, &n))
			return false;
		break;
	case DW_FORM_data8:
	case DW_FORM_ref8:
	case DW_FORM_ref_sig8:
	case DW_FORM_ref_sup8: {
		uint32_t high;

		if (!cr_u32(c, &high) || !cr_u32(c, &n))
			return false;
		if (form == DW_FORM_data8 && high == 0u) {
			v->kind = VALUE_CONSTANT;
			v->number = n;
		} else if (form == DW_FORM_ref8 && high == 0u) {
			v->kind = VALUE_REFERENCE;
			v->number = u->start + n;
		}
		return true;
	}
	case DW_FORM_data16:
		return cr_skip(c, DWARF_DATA16_SIZE);
	case DW_FORM_sdata: {
		int32_t s;

		if (!cr_sleb(c, &s))
			return false;
		v->kind = VALUE_CONSTANT;
		v->number = (uint32_t)s;
		return true;
	}
	case DW_FORM_udata:
	case DW_FORM_ref_udata:
	case DW_FORM_strx:
	case DW_FORM_addrx:
	case DW_FORM_rnglistx:
	case DW_FORM_loclistx:
		if (!cr_uleb(c, &n))
			return false;
		break;
	case DW_FORM_implicit_const:
		v->kind = VALUE_CONSTANT;
		v->number = (uint32_t)implicit;
		return true;
	case DW_FORM_string: {
		const uint8_t *start = c->p;
		const uint8_t *nul = (c->p < c->end) ? memchr(c->p, 0, (size_t)(c->end - c->p)) : NULL;

		if (nul == NULL) {
			c->bad = true;
			return false;
		}
		c->p = nul + 1;
		v->kind = VALUE_STRING;
		v->string = (const char *)start;
		return true;
	}
	case DW_FORM_strp:
	case DW_FORM_line_strp:
		if (!cr_u32(c, &n))
			return false;
		v->kind = VALUE_STRING;
		v->string = (form == DW_FORM_strp)
			? section_string(r->s->str, r->s->str_size, n)
			: section_string(r->s->line_str, r->s->line_str_size, n);
		if (v->string == NULL)
			return fail(r, "a string at 0x%x, outside its section (form 0x%x)", n, form);
		return true;
	case DW_FORM_ref_addr:
		// An offset from .debug_info's start: the address's size in version 2, the offset's after it (7.5.4).
		if (!cr_u32(c, &n))
			return false;
		v->kind = VALUE_REFERENCE;
		v->number = n;
		return true;
	case DW_FORM_sec_offset:
		if (!cr_u32(c, &n))
			return false;
		v->kind = VALUE_OFFSET;
		v->number = n;
		return true;
	case DW_FORM_block1:
		if (!cr_u8(c, &b8))
			return false;
		return cr_skip(c, b8);
	case DW_FORM_block2:
		if (!cr_u16(c, &b16))
			return false;
		return cr_skip(c, b16);
	case DW_FORM_block4:
		if (!cr_u32(c, &n))
			return false;
		return cr_skip(c, n);
	case DW_FORM_block:
	case DW_FORM_exprloc:
		if (!cr_uleb(c, &n))
			return false;
		return cr_skip(c, n);
	case DW_FORM_flag_present:
		return true;
	case DW_FORM_indirect:
		if (depth >= DWARF_INDIRECT_DEPTH || !cr_uleb(c, &n))
			return fail(r, "an indirect form in unit 0x%x that can't be read", u->start, 0);
		return value_read(r, c, u, n, implicit, v, depth + 1u);
	default:
		return fail(r, "a form this reader doesn't know: 0x%x, in the unit at 0x%x", form, u->start);
	}

	switch (form) {
	case DW_FORM_ref1:
	case DW_FORM_ref2:
	case DW_FORM_ref4:
	case DW_FORM_ref_udata:
		v->kind = VALUE_REFERENCE;
		v->number = u->start + n;
		break;
	case DW_FORM_strx:
	case DW_FORM_strx1:
	case DW_FORM_strx2:
	case DW_FORM_strx3:
	case DW_FORM_strx4:
		v->kind = VALUE_STRX;
		v->number = n;
		break;
	case DW_FORM_addrx:
	case DW_FORM_addrx1:
	case DW_FORM_addrx2:
	case DW_FORM_addrx3:
	case DW_FORM_addrx4:
		v->kind = VALUE_ADDRX;
		v->number = n;
		break;
	case DW_FORM_rnglistx:
		v->kind = VALUE_RNGLISTX;
		v->number = n;
		break;
	case DW_FORM_data1:
	case DW_FORM_data2:
	case DW_FORM_data4:
	case DW_FORM_udata:
		v->kind = VALUE_CONSTANT;
		v->number = n;
		break;
	default:
		break;			// flag, loclistx, the supplementary forms: read past, not kept
	}
	return true;
}

// The string of a value of a string class, the unit's base applied; NULL when it has none.
static const char *value_string(reader_t *r, const unit_t *u, const value_t *v) {
	uint32_t offset;

	if (v->kind == VALUE_STRING)
		return v->string;
	if (v->kind != VALUE_STRX)
		return NULL;
	if (v->number > 0x3FFFFFFFu ||
	    !read_be(r->s->str_offsets, r->s->str_offsets_size, u->str_offsets_base + v->number * DWARF_OFFSET_SIZE,
	    DWARF_OFFSET_SIZE, &offset))
		return NULL;
	return section_string(r->s->str, r->s->str_size, offset);
}

// The address of a value of the address class; false when it has none.
static bool value_address(reader_t *r, const unit_t *u, const value_t *v, uint32_t *out) {
	if (v->kind == VALUE_ADDRESS) {
		*out = v->number;
		return true;
	}
	if (v->kind != VALUE_ADDRX || v->number > 0x3FFFFFFFu)
		return false;
	return read_be(r->s->addr, r->s->addr_size, u->addr_base + v->number * DWARF_ADDRESS_SIZE, DWARF_ADDRESS_SIZE,
		out);
}

// --- ranges ---

static bool range_add(reader_t *r, uint32_t low, uint32_t high) {
	if (high <= low)
		return true;			// an empty range (high_pc 0, or a range GCC left empty) holds no code
	if (!grow((void **)&r->ranges, &r->range_capacity, r->range_count, sizeof(*r->ranges)))
		return fail(r, "no memory for the ranges", 0, 0);
	r->ranges[r->range_count].low = low;
	r->ranges[r->range_count].high = high;
	r->range_count++;
	return true;
}

// The ranges of a version 5 range list at offset in .debug_rnglists (2.17.3, 7.25).
static bool rnglist_read(reader_t *r, const unit_t *u, uint32_t offset) {
	cursor_t c;
	uint32_t base = u->base;

	if (r->s->rnglists == NULL || (size_t)offset >= r->s->rnglists_size)
		return fail(r, "a range list at 0x%x, past .debug_rnglists (unit 0x%x)", offset, u->start);
	c.p = r->s->rnglists + offset;
	c.end = r->s->rnglists + r->s->rnglists_size;
	c.bad = false;
	for (;;) {
		uint8_t kind;
		uint32_t a, b;
		value_t va, vb;

		if (!cr_u8(&c, &kind))
			break;
		switch (kind) {
		case DW_RLE_end_of_list:
			return true;
		case DW_RLE_base_addressx:
			va.kind = VALUE_ADDRX;
			if (!cr_uleb(&c, &va.number) || !value_address(r, u, &va, &base))
				return fail(r, "a range list's base in unit 0x%x that can't be read", u->start, 0);
			break;
		case DW_RLE_startx_endx:
		case DW_RLE_startx_length:
			va.kind = VALUE_ADDRX;
			vb.kind = VALUE_ADDRX;
			if (!cr_uleb(&c, &va.number) || !cr_uleb(&c, &vb.number) || !value_address(r, u, &va, &a))
				return fail(r, "a range list entry in unit 0x%x that can't be read", u->start, 0);
			if (kind == DW_RLE_startx_endx) {
				if (!value_address(r, u, &vb, &b))
					return fail(r, "a range list entry in unit 0x%x that can't be read", u->start, 0);
			} else {
				b = a + vb.number;
			}
			if (!range_add(r, a, b))
				return false;
			break;
		case DW_RLE_offset_pair:
			if (!cr_uleb(&c, &a) || !cr_uleb(&c, &b))
				break;
			if (!range_add(r, base + a, base + b))
				return false;
			break;
		case DW_RLE_base_address:
			if (!cr_u32(&c, &base))
				break;
			break;
		case DW_RLE_start_end:
			if (!cr_u32(&c, &a) || !cr_u32(&c, &b))
				break;
			if (!range_add(r, a, b))
				return false;
			break;
		case DW_RLE_start_length:
			if (!cr_u32(&c, &a) || !cr_uleb(&c, &b))
				break;
			if (!range_add(r, a, a + b))
				return false;
			break;
		default:
			return fail(r, "a range list entry of kind 0x%x in unit 0x%x", kind, u->start);
		}
		if (c.bad)
			break;
	}
	return fail(r, "a truncated range list at 0x%x (unit 0x%x)", offset, u->start);
}

// The ranges of a version 2 to 4 range list at offset in .debug_ranges (2.17.3 of DWARF 4).
static bool ranges_read(reader_t *r, const unit_t *u, uint32_t offset) {
	cursor_t c;
	uint32_t base = u->base;

	if (r->s->ranges == NULL || (size_t)offset >= r->s->ranges_size)
		return fail(r, "a range list at 0x%x, past .debug_ranges (unit 0x%x)", offset, u->start);
	c.p = r->s->ranges + offset;
	c.end = r->s->ranges + r->s->ranges_size;
	c.bad = false;
	for (;;) {
		uint32_t a, b;

		if (!cr_u32(&c, &a) || !cr_u32(&c, &b))
			return fail(r, "a truncated range list at 0x%x (unit 0x%x)", offset, u->start);
		if (a == 0u && b == 0u)
			return true;
		if (a == DWARF_RANGES_BASE_SELECT) {
			base = b;
			continue;
		}
		if (!range_add(r, base + a, base + b))
			return false;
	}
}

// --- names ---

static bool named_add(reader_t *r, const named_die_t *d) {
	if (!grow((void **)&r->named, &r->named_capacity, r->named_count, sizeof(*r->named)))
		return fail(r, "no memory for the names", 0, 0);
	r->named[r->named_count++] = *d;
	return true;
}

// The DIEs are kept in the section's order, so by offset.
static const named_die_t *named_find(const reader_t *r, uint32_t offset) {
	uint32_t lo = 0, hi = r->named_count;

	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2u;

		if (r->named[mid].offset < offset)
			lo = mid + 1u;
		else
			hi = mid;
	}
	if (lo < r->named_count && r->named[lo].offset == offset)
		return &r->named[lo];
	return NULL;
}

// The name of the function a DIE's abstract origin is: binutils (find_abstract_instance) follows abstract origins
// and specifications, and takes a DW_AT_linkage_name over a DW_AT_name wherever it finds one.
static const char *name_resolve(const reader_t *r, uint32_t offset) {
	const char *name = NULL;

	for (uint32_t hop = 0; hop < NAME_HOPS_MAX && offset != DWARF_INFO_NONE; hop++) {
		const named_die_t *d = named_find(r, offset);

		if (d == NULL)
			break;
		if (d->linkage != NULL)
			return d->linkage;
		if (name == NULL)
			name = d->name;
		offset = (d->origin != DWARF_INFO_NONE) ? d->origin : d->specification;
	}
	return name;
}

// Whether an attribute at the cursor is an expression that is one fixed address, which it then gives; the cursor stays.
static bool location_address(cursor_t c, uint32_t form, uint32_t *address) {
	uint32_t length = 0;
	uint8_t b;

	if (form == DW_FORM_exprloc || form == DW_FORM_block) {
		if (!cr_uleb(&c, &length))
			return false;
	} else if (form == DW_FORM_block1) {
		if (!cr_u8(&c, &b))
			return false;
		length = b;
	} else {
		return false;
	}
	return length == 1u + DWARF_ADDRESS_SIZE && cr_u8(&c, &b) && b == DW_OP_addr && cr_u32(&c, address);
}

// The name of the unit that holds the DIE at offset; NULL when there is none.
static const char *unit_name_at(const reader_t *r, uint32_t offset) {
	uint32_t lo = 0, hi = r->unit_count;

	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2u;

		if (r->units[mid].start <= offset)
			lo = mid + 1u;
		else
			hi = mid;
	}
	return (lo > 0u) ? r->units[lo - 1u].name : NULL;
}

static int place_compare(const void *a, const void *b) {
	uint32_t x = ((const dwarf_info_place_t *)a)->address;
	uint32_t y = ((const dwarf_info_place_t *)b)->address;

	return (x > y) - (x < y);
}

// --- the units ---

static bool stack_push(reader_t *r, uint32_t value) {
	if (!grow((void **)&r->stack, &r->stack_capacity, r->stack_count, sizeof(*r->stack)))
		return fail(r, "no memory for the tree", 0, 0);
	r->stack[r->stack_count++] = value;
	return true;
}

// Reads one DIE's attributes, keeps what it names, and for an inlined call its ranges and call. first: the unit's
// first DIE, whose attributes are the unit's bases.
static bool die_read(reader_t *r, cursor_t *c, unit_t *u, const abbrev_table_t *t, const abbrev_t *a,
	uint32_t offset, bool first) {
	named_die_t named;
	value_t low = { 0 }, high = { 0 }, ranges = { 0 };
	bool inlined = (a->tag == DW_TAG_inlined_subroutine);
	uint32_t call_file = DWARF_INFO_NONE;
	uint32_t call_line = 0;
	uint32_t address = 0;
	bool placed = false;
	value_t name_value, linkage_value;

	named.offset = offset;
	named.name = NULL;
	named.linkage = NULL;
	named.origin = DWARF_INFO_NONE;
	named.specification = DWARF_INFO_NONE;
	low.kind = VALUE_NONE;
	high.kind = VALUE_NONE;
	ranges.kind = VALUE_NONE;
	name_value.kind = VALUE_NONE;
	linkage_value.kind = VALUE_NONE;

	for (uint32_t i = 0; i < a->spec_count; i++) {
		const attr_spec_t *sp = &t->specs[a->spec_first + i];
		value_t v;

		if (sp->attr == DW_AT_location && a->tag == DW_TAG_variable)
			placed = location_address(*c, sp->form, &address);
		if (!value_read(r, c, u, sp->form, sp->implicit, &v, 0u)) {
			if (c->bad)
				return fail(r, "a truncated DIE at 0x%x", offset, 0);
			return false;
		}
		switch (sp->attr) {
		case DW_AT_name:
			name_value = v;
			break;
		case DW_AT_linkage_name:
		case DW_AT_MIPS_linkage_name:
			linkage_value = v;
			break;
		case DW_AT_abstract_origin:
			if (v.kind == VALUE_REFERENCE)
				named.origin = v.number;
			break;
		case DW_AT_specification:
			if (v.kind == VALUE_REFERENCE)
				named.specification = v.number;
			break;
		case DW_AT_low_pc:
			low = v;
			break;
		case DW_AT_high_pc:
			high = v;
			break;
		case DW_AT_ranges:
			ranges = v;
			break;
		case DW_AT_call_file:
			if (v.kind == VALUE_CONSTANT)
				call_file = v.number;
			break;
		case DW_AT_call_line:
			if (v.kind == VALUE_CONSTANT)
				call_line = v.number;
			break;
		case DW_AT_stmt_list:
			if (first && (v.kind == VALUE_OFFSET || v.kind == VALUE_CONSTANT))
				u->stmt_list = v.number;
			break;
		case DW_AT_str_offsets_base:
			if (first)
				u->str_offsets_base = v.number;
			break;
		case DW_AT_addr_base:
			if (first)
				u->addr_base = v.number;
			break;
		case DW_AT_rnglists_base:
			if (first) {
				u->rnglists_base = v.number;
				u->rnglists_base_given = true;
			}
			break;
		default:
			break;
		}
	}

	// The unit's bases come first in a compile unit's DIE when GCC writes them; its low_pc may be an addrx, read
	// once they are all known.
	if (first) {
		uint32_t base;

		if (value_address(r, u, &low, &base))
			u->base = base;
	}

	named.name = value_string(r, u, &name_value);
	named.linkage = value_string(r, u, &linkage_value);
	if (first) {
		if (!grow((void **)&r->units, &r->unit_capacity, r->unit_count, sizeof(*r->units)))
			return fail(r, "no memory for the units", 0, 0);
		r->units[r->unit_count].start = u->start;
		r->units[r->unit_count++].name = named.name;
	}
	if (a->tag == DW_TAG_subprogram)
		placed = value_address(r, u, &low, &address);
	if (placed) {
		if (!grow((void **)&r->places, &r->place_capacity, r->place_count, sizeof(*r->places)))
			return fail(r, "no memory for the places", 0, 0);
		r->places[r->place_count].address = address;
		r->places[r->place_count++].die = offset;
	}
	if ((named.name != NULL || named.linkage != NULL || named.origin != DWARF_INFO_NONE ||
	    named.specification != DWARF_INFO_NONE) && !named_add(r, &named))
		return false;

	if (inlined) {
		raw_inline_t in;
		uint32_t lowpc;

		in.parent = (r->stack_count > 0u) ? r->stack[r->stack_count - 1u] : DWARF_INFO_NONE;
		in.origin = named.origin;
		in.call_file = call_file;
		in.call_line = call_line;
		in.stmt_list = u->stmt_list;
		in.range_first = r->range_count;
		if (ranges.kind == VALUE_OFFSET || (u->version < DWARF_VERSION_5 && ranges.kind == VALUE_CONSTANT)) {
			if (u->version >= DWARF_VERSION_5) {
				if (!rnglist_read(r, u, ranges.number))
					return false;
			} else if (!ranges_read(r, u, ranges.number)) {
				return false;
			}
		} else if (ranges.kind == VALUE_RNGLISTX) {
			uint32_t at;
			uint32_t base = u->rnglists_base_given ? u->rnglists_base : DWARF_TABLE_HEADER_SIZE + 4u;

			if (ranges.number > 0x3FFFFFFFu ||
			    !read_be(r->s->rnglists, r->s->rnglists_size, base + ranges.number * DWARF_OFFSET_SIZE,
			    DWARF_OFFSET_SIZE, &at) || !rnglist_read(r, u, base + at))
				return fail(r, "a range list index in the DIE at 0x%x that can't be read", offset, 0);
		} else if (value_address(r, u, &low, &lowpc)) {
			// binutils takes a high_pc of the constant class as an offset from low_pc (DWARF 4 on), and of the
			// address class as the address.
			uint32_t highpc;

			if (high.kind == VALUE_CONSTANT) {
				if (!range_add(r, lowpc, lowpc + high.number))
					return false;
			} else if (value_address(r, u, &high, &highpc)) {
				if (!range_add(r, lowpc, highpc))
					return false;
			}
		}
		in.range_count = r->range_count - in.range_first;
		if (!grow((void **)&r->raw, &r->raw_capacity, r->raw_count, sizeof(*r->raw)))
			return fail(r, "no memory for the inlined calls", 0, 0);
		r->raw[r->raw_count++] = in;
	}
	return true;
}

static bool unit_read(reader_t *r, size_t *pos) {
	const uint8_t *info = r->s->info;
	size_t size = r->s->info_size;
	uint32_t unit_length, abbrev_offset;
	uint16_t version;
	uint8_t unit_type = DW_UT_compile;
	uint8_t address_size;
	cursor_t c;
	unit_t u;
	const abbrev_table_t *t;
	bool first = true;

	if (size - *pos < 4u)
		return fail(r, "a truncated unit at 0x%x of .debug_info", (uint32_t)*pos, 0);
	c.p = info + *pos;
	c.end = info + size;
	c.bad = false;
	if (!cr_u32(&c, &unit_length))
		return false;
	if (unit_length == DWARF64_ESCAPE)
		return fail(r, "64-bit DWARF is not supported (the unit at 0x%x)", (uint32_t)*pos, 0);
	if (unit_length > size - *pos - 4u)
		return fail(r, "a unit at 0x%x longer than .debug_info", (uint32_t)*pos, 0);
	c.end = info + *pos + 4u + unit_length;

	memset(&u, 0, sizeof(u));
	u.start = (uint32_t)*pos;
	u.end = (uint32_t)(*pos + 4u + unit_length);
	u.stmt_list = DWARF_INFO_NONE;
	u.str_offsets_base = DWARF_TABLE_HEADER_SIZE;
	u.addr_base = DWARF_TABLE_HEADER_SIZE;
	*pos = u.end;

	if (!cr_u16(&c, &version))
		return fail(r, "a truncated unit at 0x%x of .debug_info", u.start, 0);
	if (version < DWARF_INFO_VERSION_MIN || version > DWARF_INFO_VERSION_MAX)
		return fail(r, "a unit of DWARF version %u at 0x%x", version, u.start);
	u.version = version;
	if (version >= DWARF_VERSION_5) {
		if (!cr_u8(&c, &unit_type) || !cr_u8(&c, &address_size) || !cr_u32(&c, &abbrev_offset))
			return fail(r, "a truncated unit at 0x%x of .debug_info", u.start, 0);
		if (unit_type == DW_UT_skeleton || unit_type == DW_UT_split_compile)
			cr_skip(&c, DWARF_UNIT_ID_SIZE);
		else if (unit_type == DW_UT_type || unit_type == DW_UT_split_type)
			return true;		// a type unit: no code, so no inlined calls
		else if (unit_type != DW_UT_compile && unit_type != DW_UT_partial)
			return fail(r, "a unit of type 0x%x at 0x%x", unit_type, u.start);
	} else {
		if (!cr_u32(&c, &abbrev_offset) || !cr_u8(&c, &address_size))
			return fail(r, "a truncated unit at 0x%x of .debug_info", u.start, 0);
	}
	if (c.bad)
		return fail(r, "a truncated unit at 0x%x of .debug_info", u.start, 0);
	if (address_size != DWARF_ADDRESS_SIZE)
		return fail(r, "a unit with %u-byte addresses at 0x%x", address_size, u.start);

	t = abbrev_table_get(r, abbrev_offset);
	if (t == NULL)
		return false;

	r->stack_count = 0;
	while (c.p < c.end) {
		uint32_t offset = (uint32_t)(c.p - info);
		uint32_t code;
		const abbrev_t *a;
		uint32_t around;

		if (!cr_uleb(&c, &code))
			return fail(r, "a truncated DIE at 0x%x", offset, 0);
		if (code == 0u) {
			// The end of a level's children; a 0 with no level open is padding.
			if (r->stack_count > 0u)
				r->stack_count--;
			continue;
		}
		a = abbrev_find(t, code);
		if (a == NULL)
			return fail(r, "the DIE at 0x%x has abbreviation %u, which its table hasn't", offset, code);
		around = (r->stack_count > 0u) ? r->stack[r->stack_count - 1u] : DWARF_INFO_NONE;
		if (!die_read(r, &c, &u, t, a, offset, first))
			return false;
		first = false;
		if (a->children) {
			// Its children's innermost inlined call: itself when it is one, else the one around it.
			uint32_t inner = (a->tag == DW_TAG_inlined_subroutine) ? r->raw_count - 1u : around;

			if (!stack_push(r, inner))
				return false;
		}
	}
	return true;
}

// --- the result ---

// Drops the inlined calls with no code of their own and none inside them (an abstract instance's, a call GCC kept
// only for its variables), numbers the rest again and names them.
static bool result_make(reader_t *r, dwarf_info_t *out) {
	bool *keep;
	uint32_t *index;
	uint32_t ranges = 0;

	if (r->raw_count == 0u)
		return true;
	keep = calloc(r->raw_count, sizeof(*keep));
	index = malloc(r->raw_count * sizeof(*index));
	if (keep == NULL || index == NULL) {
		free(keep);
		free(index);
		return fail(r, "no memory for the inlined calls", 0, 0);
	}
	for (uint32_t i = r->raw_count; i-- > 0u;) {
		if (r->raw[i].range_count > 0u)
			keep[i] = true;
		if (keep[i] && r->raw[i].parent != DWARF_INFO_NONE)
			keep[r->raw[i].parent] = true;
	}
	for (uint32_t i = 0; i < r->raw_count; i++) {
		index[i] = DWARF_INFO_NONE;
		if (keep[i]) {
			index[i] = out->inline_count++;
			ranges += r->raw[i].range_count;
		}
	}
	out->inlines = malloc((out->inline_count > 0u ? out->inline_count : 1u) * sizeof(*out->inlines));
	out->ranges = malloc((ranges > 0u ? ranges : 1u) * sizeof(*out->ranges));
	if (out->inlines == NULL || out->ranges == NULL) {
		free(keep);
		free(index);
		return fail(r, "no memory for the inlined calls", 0, 0);
	}
	for (uint32_t i = 0; i < r->raw_count; i++) {
		const raw_inline_t *in = &r->raw[i];
		dwarf_info_inline_t *o;
		uint32_t file;

		if (!keep[i])
			continue;
		o = &out->inlines[index[i]];
		o->parent = (in->parent != DWARF_INFO_NONE) ? index[in->parent] : DWARF_INFO_NONE;
		o->name = name_resolve(r, in->origin);
		o->call_line = in->call_line;
		o->call_file = DWARF_INFO_NONE;
		if (in->call_file != DWARF_INFO_NONE && in->stmt_list != DWARF_INFO_NONE &&
		    dwarf_line_unit_file(r->lines, in->stmt_list, in->call_file, &file))
			o->call_file = file;
		o->range_first = out->range_count;
		o->range_count = in->range_count;
		memcpy(&out->ranges[out->range_count], &r->ranges[in->range_first], in->range_count * sizeof(*out->ranges));
		out->range_count += in->range_count;
	}
	free(keep);
	free(index);
	return true;
}

// Each place's file: its DIE's unit, or, by its abstract origins and specifications, the unit where it was declared.
static bool places_make(reader_t *r, dwarf_info_t *out) {
	if (r->place_count == 0u)
		return true;
	out->places = malloc(r->place_count * sizeof(*out->places));
	if (out->places == NULL)
		return fail(r, "no memory for the places", 0, 0);
	for (uint32_t i = 0; i < r->place_count; i++) {
		uint32_t offset = r->places[i].die;

		for (uint32_t hop = 0; hop < NAME_HOPS_MAX; hop++) {
			const named_die_t *d = named_find(r, offset);
			uint32_t next;

			if (d == NULL)
				break;
			next = (d->origin != DWARF_INFO_NONE) ? d->origin : d->specification;
			if (next == DWARF_INFO_NONE)
				break;
			offset = next;
		}
		out->places[i].address = r->places[i].address;
		out->places[i].name = name_resolve(r, r->places[i].die);
		out->places[i].file = unit_name_at(r, offset);
	}
	out->place_count = r->place_count;
	qsort(out->places, out->place_count, sizeof(*out->places), place_compare);
	return true;
}

bool dwarf_info_read(dwarf_info_t *out, const dwarf_info_sections_t *sections, const dwarf_line_t *lines,
	char *error, size_t error_size) {
	reader_t r;
	size_t pos = 0;
	bool ok = true;

	memset(out, 0, sizeof(*out));
	if (sections->info == NULL || sections->info_size == 0u)
		return true;
	memset(&r, 0, sizeof(r));
	r.s = sections;
	r.lines = lines;
	r.error = error;
	r.error_size = error_size;

	while (ok && pos < sections->info_size)
		ok = unit_read(&r, &pos);
	if (ok)
		ok = result_make(&r, out) && places_make(&r, out);

	for (uint32_t i = 0; i < r.table_count; i++) {
		free(r.tables[i].abbrevs);
		free(r.tables[i].specs);
	}
	free(r.tables);
	free(r.named);
	free(r.raw);
	free(r.ranges);
	free(r.places);
	free(r.units);
	free(r.stack);
	if (!ok)
		dwarf_info_free(out);
	return ok;
}

void dwarf_info_free(dwarf_info_t *info) {
	if (info == NULL)
		return;
	free(info->inlines);
	free(info->ranges);
	free(info->places);
	memset(info, 0, sizeof(*info));
}
