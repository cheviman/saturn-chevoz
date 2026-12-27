/**
 *    Name:         satdisc_iso.c
 *    Description:  The Saturn disc image's ISO 9660 builder, split out of satdisc.c (#70) with its code as it was:
 *                  the folder's tree, its Level 1 and Joliet names, the layout and the sectors, now written to a
 *                  sink so the emulator can build the image in memory. Errors return to the caller instead of
 *                  ending the process. The audio tracks' files and the cue, moved from satdisc.c, and a disc's kit
 *                  made into its image (#918), for a game's disc maker that compiles these sources in. MIT, as the
 *                  rest of tools/ (satdisc_iso.h).
 *    Version:      0.10.0
 *    Created:      17-11-2026
 *    Modified:     27-12-2026 (0.10.0: satdisc_kit_image_without, #1099);
 *                  24-12-2026 (0.9.0: the files in the order the game reads them, and a root file that would be read
 *                  as the program refused, #912);
 *                  21-12-2026 (0.8.0: a WAV's samples for an audio track, not its header, #494);
 *                  21-12-2026 (0.7.0: satdisc_track_file, satdisc_cue_file and satdisc_kit_image, #918; their first
 *                  draft was the local worker's, reviewed); 30-11-2026
 *    Author:       Sebastian Toyos
 */

#include "satdisc_iso.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <setjmp.h>
#include <errno.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define SECTOR_SIZE SATDISC_SECTOR_SIZE
#define SYSTEM_AREA_SECTORS 16
#define PVD_SECTOR 16

#define MAX_FILENAME 256
#define MAX_FILES 4096
#define SATDISC_MAX_PATH 1024

/* ---- Errors: the message, and a jump back to the entry point, which frees what the build holds ---- */

static jmp_buf fail_jump;
static char fail_message[SATDISC_ERROR_MAX];

_Noreturn static void fail(const char *fmt, ...) {
	va_list args;
	va_start(args, fmt);
	vsnprintf(fail_message, sizeof fail_message, fmt, args);
	va_end(args);
	longjmp(fail_jump, 1);
}

/* ECMA-119 8.4.2: value stored little-endian then big-endian (8 bytes) */
static void put_s32(unsigned char *p, uint32_t v) {
	p[0] = (unsigned char)(v & 0xFF);
	p[1] = (unsigned char)((v >> 8) & 0xFF);
	p[2] = (unsigned char)((v >> 16) & 0xFF);
	p[3] = (unsigned char)((v >> 24) & 0xFF);
	p[4] = (unsigned char)((v >> 24) & 0xFF);
	p[5] = (unsigned char)((v >> 16) & 0xFF);
	p[6] = (unsigned char)((v >> 8) & 0xFF);
	p[7] = (unsigned char)(v & 0xFF);
}

/* ECMA-119 8.4.3: value stored little-endian then big-endian (4 bytes) */
static void put_s16(unsigned char *p, uint16_t v) {
	p[0] = (unsigned char)(v & 0xFF);
	p[1] = (unsigned char)((v >> 8) & 0xFF);
	p[2] = (unsigned char)((v >> 8) & 0xFF);
	p[3] = (unsigned char)(v & 0xFF);
}

static void put_le32(unsigned char *p, uint32_t v) {
	p[0] = (unsigned char)(v & 0xFF);
	p[1] = (unsigned char)((v >> 8) & 0xFF);
	p[2] = (unsigned char)((v >> 16) & 0xFF);
	p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static void put_be32(unsigned char *p, uint32_t v) {
	p[0] = (unsigned char)((v >> 24) & 0xFF);
	p[1] = (unsigned char)((v >> 16) & 0xFF);
	p[2] = (unsigned char)((v >> 8) & 0xFF);
	p[3] = (unsigned char)(v & 0xFF);
}

/* SOURCE_DATE_EPOCH as reproducible-builds.org's specification gives it: an ASCII integer with no fractional part, the
   seconds since 1970-01-01 00:00:00 UTC as `date +%s` writes them, and a build that SHOULD exit with an error when it
   is malformed. So a '-' (a date before 1970) or nothing, then decimal digits and nothing else: no space, no '+', no
   fraction, none of what strtoll lets through. It is read by hand into 64 bits. Until #336 it was atol: on Windows
   long is 32 bits and MSVC's atol gives LONG_MAX on overflow, so every date past 2038-01-19 03:14:07 UTC mastered as
   that date (measured 29-11-2026), and a string that isn't a number read as 0, 1970, without a word. */
#define EPOCH_RADIX 10
#define EPOCH_SHOWN_MAX 64 /* the characters of a refused value the message repeats, so it fits SATDISC_ERROR_MAX */

//ok, 30-11-2026
int satdisc_iso_date(time_t fallback, time_t *date, char *error, size_t error_size) {
	const char *epoch = getenv("SOURCE_DATE_EPOCH");
	if (!epoch) {
		*date = fallback;
		return 0;
	}
	const char *p = epoch;
	const int negative = *p == '-';
	if (negative) p++;
	/* INT64_MIN's magnitude is one more than INT64_MAX's. */
	const uint64_t limit = negative ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
	uint64_t magnitude = 0;
	const char *reason = *p ? NULL : "no digits";
	for (; *p && !reason; p++) {
		if (*p < '0' || *p > '9') {
			reason = "a character that isn't a decimal digit";
			break;
		}
		const unsigned digit = (unsigned)(*p - '0');
		if (magnitude > (limit - digit) / EPOCH_RADIX) {
			reason = "more than 64 bits hold";
			break;
		}
		magnitude = magnitude * EPOCH_RADIX + digit;
	}
	const int64_t value = !negative ? (int64_t)magnitude
		: magnitude ? -(int64_t)(magnitude - 1) - 1 : 0;
	/* time_t is 64 bits on Windows (MSVC), Linux and macOS; a 32-bit one is refused rather than cut. */
	if (!reason && (int64_t)(time_t)value != value) reason = "more than this system's time_t holds";
	if (reason) {
		if (error && error_size)
			snprintf(error, error_size, "SOURCE_DATE_EPOCH '%.*s%s' is no date: %s; it must be the seconds since "
				"1970-01-01 00:00:00 UTC as `date +%%s` writes them, digits with a '-' before them or nothing",
				EPOCH_SHOWN_MAX, epoch, strlen(epoch) > EPOCH_SHOWN_MAX ? "..." : "", reason);
		return 1;
	}
	*date = (time_t)value;
	return 0;
}

/* ECMA-119 8.4.1: 16 ASCII digits YYYYMMDDHHMMSScc + 1 timezone byte */
static void write_dec_datetime(unsigned char *p, const struct tm *tm) {
	char buf[17];
	int year = tm->tm_year + 1900;
	int mon = tm->tm_mon + 1;
	int mday = tm->tm_mday;
	int hour = tm->tm_hour;
	int min = tm->tm_min;
	int sec = tm->tm_sec;

	if (year < 1900) year = 1900;
	if (year > 9999) year = 9999;
	if (mon < 1) mon = 1;
	if (mon > 12) mon = 12;
	if (mday < 1) mday = 1;
	if (mday > 31) mday = 31;
	if (hour < 0) hour = 0;
	if (hour > 23) hour = 23;
	if (min < 0) min = 0;
	if (min > 59) min = 59;
	if (sec < 0) sec = 0;
	if (sec > 59) sec = 59;

	int len = snprintf(buf, sizeof(buf), "%04d%02d%02d%02d%02d%02d00",
		year, mon, mday, hour, min, sec);
	if (len < 0 || len >= (int)sizeof(buf)) fail("datetime format error");
	memcpy(p, buf, 16);
	p[16] = 0; /* timezone: UTC */
}

/* The directory record's year (ECMA-119 9.1.5): one unsigned byte (7.1.1) of the years since 1900, 1900 to 2155, which
   is what struct tm's tm_year counts (C11 7.27.1). A date outside it keeps the nearest year the byte holds instead of
   wrapping (2156 would be 0, 1900). */
#define DIR_DATE_YEAR_MIN 0
#define DIR_DATE_YEAR_MAX 255

/* ECMA-119 9.1 byte 18-24: 7-byte directory record date */
//ok, 29-11-2026
static void write_dir_date(unsigned char *p, const struct tm *tm) {
	/* tm_year as it is: until #315 it was tm_year - 100 clamped to 0-99, years since 2000, so a 2026 disc read 1926 in
	   its directories and one of 1996 read 1900. satdisc_test.py reads it back with its own ECMA-119 reader and osirrox. */
	int year = tm->tm_year;
	int mon = tm->tm_mon + 1;
	int mday = tm->tm_mday;
	int hour = tm->tm_hour;
	int min = tm->tm_min;
	int sec = tm->tm_sec;

	if (year < DIR_DATE_YEAR_MIN) year = DIR_DATE_YEAR_MIN;
	if (year > DIR_DATE_YEAR_MAX) year = DIR_DATE_YEAR_MAX;
	if (mon < 1) mon = 1;
	if (mon > 12) mon = 12;
	if (mday < 1) mday = 1;
	if (mday > 31) mday = 31;
	if (hour < 0) hour = 0;
	if (hour > 23) hour = 23;
	if (min < 0) min = 0;
	if (min > 59) min = 59;
	if (sec < 0) sec = 0;
	if (sec > 59) sec = 59;

	p[0] = (unsigned char)year;
	p[1] = (unsigned char)mon;
	p[2] = (unsigned char)mday;
	p[3] = (unsigned char)hour;
	p[4] = (unsigned char)min;
	p[5] = (unsigned char)sec;
	p[6] = 0; /* UTC offset */
}

/*
 * ECMA-119 9.1 directory record layout (byte offsets within the record):
 *   0       length
 *   1       extended attribute length (0)
 *   2-9     extent location, both-endian 32 (LE at 2, BE at 6)
 *   10-17   data length, both-endian 32 (LE at 10, BE at 14)
 *   18-24   date (7 bytes)
 *   25      flags
 *   26      file unit size (0)
 *   27      inter-file gap size (0)
 *   28-31   volume sequence number, both-endian 16 (LE at 28, BE at 30)
 *   32      file identifier length
 *   33+     file identifier
 *   pad     one zero byte if identifier length is even (record must be even-length)
 *
 * For directories the data length is the extent size in bytes (a multiple
 * of the logical block size), not the sum of record lengths.
 */
static int write_dir_record(unsigned char *p, uint32_t extent, uint32_t data_len,
	const struct tm *tm, unsigned char flags,
	const unsigned char *identifier, int id_len) {
	int rec_len = 33 + id_len;
	if (id_len % 2 == 0) rec_len++;

	p[0] = (unsigned char)rec_len;
	p[1] = 0;
	put_s32(p + 2, extent);
	put_s32(p + 10, data_len);
	write_dir_date(p + 18, tm);
	p[25] = flags;
	p[26] = 0;
	p[27] = 0;
	put_s16(p + 28, 1);
	p[32] = (unsigned char)id_len;
	memcpy(p + 33, identifier, (size_t)id_len);
	if (id_len % 2 == 0) p[33 + id_len] = 0;

	return rec_len;
}

static void safe_snprintf(char *buf, size_t size, const char *fmt, ...) {
	va_list args;
	va_start(args, fmt);
	int ret = vsnprintf(buf, size, fmt, args);
	va_end(args);
	if (ret < 0 || (size_t)ret >= size) fail("path too long");
}

/* ---- The disc's tree (#195): folders, ISO 9660 Level 1 names and a Joliet tree ----
 *
 * The primary volume stays ISO 9660 Level 1 (8.3 names of A-Z, 0-9 and _), the tree the BIOS reads. A name that
 * isn't one is given one made from it: lower case to upper case, any other character to '_', the name cut to 8
 * and the extension to 3. The names as they are in the folder, lower case and up to JOLIET_NAME_MAX characters,
 * go in a Joliet tree (a supplementary volume descriptor with its own path tables and directories, pointing at
 * the same files), which is written only when some name needs it, so that a disc of 8.3 names keeps the layout it
 * had. Why Joliet, and not Rock Ridge or Level 2, is in docs/decisions.md (#195).
 *
 * With SATDISC_NAMES_FULL (satdisc iso --full-names, #248) the primary volume takes full ISO 9660 names instead:
 * the same d-characters, a file's name and extension up to 30 together (31 with the '.') and a folder's up to 30,
 * cut as xorriso 1.5.6's -full-iso9660-filenames cuts them, the line SaturnRingLib makes its discs with. Why a
 * switch and not SaturnRingLib's own tool is in docs/decisions.md (#248).
 */

/* Level 1 (ECMA-119 10.1): a file's name 8 d-characters at most, its extension 3, a folder's name 8. */
#define ISO_L1_NAME_CHARS 8
#define ISO_L1_EXT_CHARS 3
#define ISO_L1_DIR_CHARS 8
/* A full name's file (#248): its name and extension 30 d-characters at most together (ECMA-119 7.5.1). */
#define ISO_FULL_FILE_CHARS 30
/* A full name's extension is cut first when the two pass ISO_FULL_FILE_CHARS, but not below 3, and then the name:
   xorriso 1.5.6's -full-iso9660-filenames, measured 28-11-2026 on names of 1 to 36 characters with extensions of
   0 to 36 (docs/decisions.md, #248). */
#define ISO_FULL_EXT_KEPT 3
/* A full name's folder: 30 d-characters, as xorriso 1.5.6 cuts them (measured, #248); ECMA-119 7.6.3 allows 31. */
#define ISO_FULL_DIR_CHARS 30

/* The SDK's program in the disc's root (saturn_add_disc, step d), as its record names it. */
#define PROGRAM_ISO_NAME "A.BIN;1"

/* Joliet's longest name: 64 characters (the Joliet specification, Microsoft, 1995). */
#define JOLIET_NAME_MAX 64
/* ECMA-119 6.8.2.1: a directory hierarchy is at most 8 levels deep, the root's included. */
#define ISO_DEPTH_MAX 8
/* Joliet's escape sequence for UCS-2 Level 3 (the Joliet specification), in the SVD's escape sequences field
 * (ECMA-119 8.5.6, bytes 89-120). */
#define JOLIET_ESCAPE "%/E"

typedef struct {
	char name[MAX_FILENAME];                        /* as in the folder, UTF-8 */
	char iso[ISO_FULL_FILE_CHARS + 4];              /* "NAME.EXT;1" for a file, "NAME" for a folder */
	unsigned char joliet[JOLIET_NAME_MAX * 2 + 4];  /* UCS-2 big-endian, ";1" after a file's name */
	int joliet_len;                                 /* in bytes */
	int needs_joliet;                               /* the name isn't its Level 1 name */
	int is_dir;
	int placed;                                     /* a file that has its place in file_order (#912) */
	int parent;                                     /* the folder that holds it; the root is its own */
	int depth;                                      /* a folder's level: the root is 1 */
	uint32_t size;                                  /* a file's bytes */
	uint32_t extent;                                /* a file's first sector; a folder's primary directory */
	uint32_t jextent;                               /* a folder's Joliet directory */
	uint32_t dir_bytes;                             /* a folder's primary directory, whole sectors */
	uint32_t jdir_bytes;                            /* and its Joliet directory */
	uint16_t pt;                                    /* a folder's number in the primary path tables, from 1 */
	uint16_t jpt;                                   /* and in the Joliet ones */
	int first_child;                                /* a folder's entries are nodes [first_child, +child_count) */
	int child_count;
	int *children;                                  /* those, in the primary directory's order */
	int *jchildren;                                 /* and in the Joliet directory's */
} Node;

/* On the heap for the build, not on the stack: 4096 nodes are about 2 MB. */
static Node *nodes;
static int node_count;
/* The build's names (#248): full ISO 9660 names in the primary volume, not Level 1. */
static int full_names;
/* The primary volume's names, as the messages call them. */
#define ISO_NAMES (full_names ? "full ISO 9660 names" : "ISO 9660 Level 1")
static int pt_order[MAX_FILES];   /* the folders in the primary path tables' order */
static int jpt_order[MAX_FILES];  /* and in the Joliet path tables' */
static int folder_count;
/* The files in the order of their sectors (#912), and the caller's order, NULL for none. */
static int file_order[MAX_FILES];
static int file_count;
static const SatdiscOrder *disc_order;

/* What a build holds, freed by build_free whether it ends or fails. */
static unsigned char *ip_data;
static unsigned char *file_buf;
static FILE *file_in;

/* The sink, and the first message it returned: writing stops there. */
static const SatdiscSink *out_sink;
static const char *out_error;

static void out_write(const void *data, size_t size) {
	if (!out_error) out_error = out_sink->write(out_sink->context, data, size);
}

/* Dotfiles and ~ backups stay off the disc, as before. */
static int skip_name(const char *name) {
	size_t len = strlen(name);
	return len == 0 || name[0] == '.' || name[len - 1] == '~';
}

/* The root's IP.BIN is the system area's, not a file of the disc (#70): a disc folder holds it there. */
static int skip_entry(int folder, const char *name) {
	return skip_name(name) || (folder == 0 && strcmp(name, SATDISC_IP_NAME) == 0);
}

static int node_add(const char *name, int parent, int is_dir, uint64_t size) {
	if (node_count >= MAX_FILES) fail("too many files");
	Node *n = &nodes[node_count];
	memset(n, 0, sizeof *n);
	size_t len = strlen(name);
	if (len >= MAX_FILENAME) fail("name too long: %s", name);
	memcpy(n->name, name, len + 1);
	n->is_dir = is_dir;
	n->parent = parent;
	n->depth = nodes[parent].depth + (is_dir ? 1 : 0);
	if (is_dir && n->depth > ISO_DEPTH_MAX)
		fail("the folder %s is past ISO 9660's 8 levels (ECMA-119 6.8.2.1, the root's included)", name);
	if (!is_dir && size >= 0x100000000ULL) fail("file too large: %s", name);
	n->size = (uint32_t)size;
	return node_count++;
}

/* The node's path on the PC: the disc folder, then each folder down to it. */
static void node_path(int i, const char *cd_dir, char *buf, size_t size) {
	if (i == 0) {
		safe_snprintf(buf, size, "%s", cd_dir);
		return;
	}
	char parent[SATDISC_MAX_PATH];
	node_path(nodes[i].parent, cd_dir, parent, sizeof parent);
	safe_snprintf(buf, size, "%s/%s", parent, nodes[i].name);
}

#ifdef _WIN32
/* The folder being listed. */
static HANDLE scan_handle = INVALID_HANDLE_VALUE;

static void scan_close(void) {
	if (scan_handle != INVALID_HANDLE_VALUE) FindClose(scan_handle);
	scan_handle = INVALID_HANDLE_VALUE;
}

/* Paths are UTF-8 inside satdisc, and go to Windows as UTF-16: a name outside the ANSI code page reaches the
   Joliet tree whole. */
static wchar_t *to_wide(const char *utf8) {
	int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
	if (n <= 0) fail("not UTF-8: %s", utf8);
	wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
	if (!w) fail("out of memory");
	MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n);
	return w;
}

static FILE *open_mode(const char *path, const wchar_t *mode) {
	wchar_t *w = to_wide(path);
	FILE *f = _wfopen(w, mode);
	free(w);
	return f;
}

static FILE *open_rb(const char *path) {
	return open_mode(path, L"rb");
}

static FILE *open_wb(const char *path) {
	return open_mode(path, L"wb");
}

/* Adds the folder's entries as nodes, then each subfolder's. The listing is closed before the subfolders' (and by
   build_free when a name is refused), so one is open at a time. */
static void scan(int folder, const char *cd_dir) {
	char path[SATDISC_MAX_PATH], pattern[SATDISC_MAX_PATH];
	node_path(folder, cd_dir, path, sizeof path);
	safe_snprintf(pattern, sizeof pattern, "%s\\*", path);
	wchar_t *w = to_wide(pattern);
	WIN32_FIND_DATAW fd;
	scan_handle = FindFirstFileW(w, &fd);
	free(w);
	if (scan_handle == INVALID_HANDLE_VALUE) fail("cannot open %s", path);
	int first = node_count;
	do {
		char name[MAX_FILENAME * 4];
		if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, (int)sizeof name, NULL, NULL) <= 0)
			fail("a name doesn't convert to UTF-8");
		if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || skip_entry(folder, name)) continue;
		int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		node_add(name, folder, is_dir, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
	} while (FindNextFileW(scan_handle, &fd) != 0);
	scan_close();
	nodes[folder].first_child = first;
	nodes[folder].child_count = node_count - first;
	for (int i = first; i < first + nodes[folder].child_count; i++)
		if (nodes[i].is_dir) scan(i, cd_dir);
}
#else
/* The folder being listed. */
static DIR *scan_dir;

static void scan_close(void) {
	if (scan_dir) closedir(scan_dir);
	scan_dir = NULL;
}

static FILE *open_rb(const char *path) {
	return fopen(path, "rb");
}

static FILE *open_wb(const char *path) {
	return fopen(path, "wb");
}

/* Adds the folder's entries as nodes, then each subfolder's. Anything but files and folders is left out. The listing
   is closed before the subfolders' (and by build_free when a name is refused), so one is open at a time. */
static void scan(int folder, const char *cd_dir) {
	char path[SATDISC_MAX_PATH];
	node_path(folder, cd_dir, path, sizeof path);
	scan_dir = opendir(path);
	if (!scan_dir) fail("cannot open %s", path);
	int first = node_count;
	struct dirent *ent;
	while ((ent = readdir(scan_dir)) != NULL) {
		if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0 || skip_entry(folder, ent->d_name)) continue;
		char full_path[SATDISC_MAX_PATH];
		safe_snprintf(full_path, sizeof(full_path), "%s/%s", path, ent->d_name);
		struct stat st;
		if (stat(full_path, &st) != 0) fail("stat failed: %s", full_path);
		if (S_ISDIR(st.st_mode))
			node_add(ent->d_name, folder, 1, 0);
		else if (S_ISREG(st.st_mode))
			node_add(ent->d_name, folder, 0, (uint64_t)st.st_size);
	}
	scan_close();
	nodes[folder].first_child = first;
	nodes[folder].child_count = node_count - first;
	for (int i = first; i < first + nodes[folder].child_count; i++)
		if (nodes[i].is_dir) scan(i, cd_dir);
}
#endif

/* A d-character (ECMA-119 7.4.1): A-Z, 0-9 and _. A lower-case letter becomes its capital; anything else, each
   byte of a UTF-8 sequence included, becomes '_'. Returns the length written, at most max. */
static size_t d_chars(const char *src, size_t len, char *dst, size_t max) {
	size_t o = 0;
	for (size_t i = 0; i < len && o < max; i++) {
		char c = src[i];
		if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
		else if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) c = '_';
		dst[o++] = c;
	}
	dst[o] = 0;
	return o;
}

/* The node's primary volume name (ECMA-119 7.5 and 7.6): Level 1, or a full one (#248); and whether it differs
   from the name in the folder. A file's is "NAME.EXT;1", with the '.' even when there is no extension (SEPARATOR 1
   is not optional, 7.5.1). The lengths are the folder name's bytes, each of which d_chars() makes one character. */
static void iso_name_make(Node *n) {
	char base[ISO_FULL_FILE_CHARS + 1], ext[ISO_FULL_FILE_CHARS + 1], plain[sizeof n->iso];
	const char *dot = n->is_dir ? NULL : strrchr(n->name, '.');
	size_t name_len = strlen(n->name);
	size_t base_len = dot ? (size_t)(dot - n->name) : name_len;
	size_t ext_len = dot ? name_len - base_len - 1 : 0;
	size_t base_max, ext_max;
	if (!full_names) {
		base_max = n->is_dir ? ISO_L1_DIR_CHARS : ISO_L1_NAME_CHARS;
		ext_max = ISO_L1_EXT_CHARS;
	} else if (n->is_dir) {
		base_max = ISO_FULL_DIR_CHARS;
		ext_max = 0;
	} else {
		/* The extension first, not below ISO_FULL_EXT_KEPT; then the name takes what is left. */
		ext_max = ext_len;
		if (ext_len > ISO_FULL_EXT_KEPT && base_len + ext_len > ISO_FULL_FILE_CHARS)
			ext_max = base_len + ISO_FULL_EXT_KEPT < ISO_FULL_FILE_CHARS ? ISO_FULL_FILE_CHARS - base_len : ISO_FULL_EXT_KEPT;
		base_max = ISO_FULL_FILE_CHARS - ext_max;
	}
	if (d_chars(n->name, base_len, base, base_max) == 0)
		fail("%s has no name before its extension for %s", n->name, ISO_NAMES);
	d_chars(dot ? dot + 1 : "", ext_len, ext, ext_max);
	if (n->is_dir) {
		safe_snprintf(n->iso, sizeof n->iso, "%s", base);
		safe_snprintf(plain, sizeof plain, "%s", base);
	} else {
		safe_snprintf(n->iso, sizeof n->iso, "%s.%s;1", base, ext);
		safe_snprintf(plain, sizeof plain, dot ? "%s.%s" : "%s", base, ext);
	}
	n->needs_joliet = strcmp(plain, n->name) != 0;
}

/* The node's Joliet name: its UTF-8 name as UCS-2 big-endian (the Joliet specification), ";1" after a
   file's. Refused: a name that isn't UTF-8, a character outside UCS-2, one Joliet excludes (control characters and
   * / : ; ? \) and a name of more than JOLIET_NAME_MAX characters. */
static void joliet_name_make(Node *n) {
	const unsigned char *p = (const unsigned char *)n->name;
	int chars = 0, o = 0;
	while (*p) {
		uint32_t c;
		int len;
		if (p[0] < 0x80) { c = p[0]; len = 1; }
		else if ((p[0] & 0xE0) == 0xC0) { c = p[0] & 0x1Fu; len = 2; }
		else if ((p[0] & 0xF0) == 0xE0) { c = p[0] & 0x0Fu; len = 3; }
		else if ((p[0] & 0xF8) == 0xF0) { c = p[0] & 0x07u; len = 4; }
		else fail("not UTF-8: %s", n->name);
		for (int i = 1; i < len; i++) {
			if ((p[i] & 0xC0) != 0x80) fail("not UTF-8: %s", n->name);
			c = (c << 6) | (p[i] & 0x3Fu);
		}
		/* Overlong forms and the surrogates are not UTF-8 (RFC 3629, section 3). */
		if ((len == 2 && c < 0x80) || (len == 3 && c < 0x800) || (len == 4 && c < 0x10000) ||
			(c >= 0xD800 && c <= 0xDFFF))
			fail("not UTF-8: %s", n->name);
		if (c > 0xFFFF) fail("%s has a character outside UCS-2, which Joliet can't hold", n->name);
		if (c < 0x20 || c == '*' || c == '/' || c == ':' || c == ';' || c == '?' || c == '\\')
			fail("%s has a character Joliet doesn't allow (control, * / : ; ? or \\)", n->name);
		if (++chars > JOLIET_NAME_MAX) fail("%s is longer than Joliet's 64 characters", n->name);
		n->joliet[o++] = (unsigned char)(c >> 8);
		n->joliet[o++] = (unsigned char)(c & 0xFF);
		p += len;
	}
	if (!n->is_dir) {
		n->joliet[o++] = 0; n->joliet[o++] = ';';
		n->joliet[o++] = 0; n->joliet[o++] = '1';
	}
	n->joliet_len = o;
}

/* Directory records in byte order of their identifiers (ECMA-119 9.3, as before: strcmp of "NAME.EXT;1"). */
static int cmp_iso(const void *a, const void *b) {
	return strcmp(nodes[*(const int *)a].iso, nodes[*(const int *)b].iso);
}

/* The Joliet directory's order: the identifiers' bytes, a shorter one first when one begins the other. */
static int cmp_joliet(const void *a, const void *b) {
	const Node *na = &nodes[*(const int *)a], *nb = &nodes[*(const int *)b];
	int len = na->joliet_len < nb->joliet_len ? na->joliet_len : nb->joliet_len;
	int c = memcmp(na->joliet, nb->joliet, (size_t)len);
	return c ? c : (na->joliet_len > nb->joliet_len) - (na->joliet_len < nb->joliet_len);
}

/* Each folder's entries in both orders. Two entries of a folder with the same primary name are refused, naming
   both; so is a root whose first entry would be a folder: the BIOS boots the root's first file, A.BIN. */
static void tree_sort(void) {
	for (int f = 0; f < node_count; f++) {
		Node *n = &nodes[f];
		if (!n->is_dir) continue;
		n->children = (int *)malloc(sizeof(int) * (size_t)(n->child_count + 1));
		n->jchildren = (int *)malloc(sizeof(int) * (size_t)(n->child_count + 1));
		if (!n->children || !n->jchildren) fail("out of memory");
		for (int i = 0; i < n->child_count; i++)
			n->children[i] = n->jchildren[i] = n->first_child + i;
		qsort(n->children, (size_t)n->child_count, sizeof(int), cmp_iso);
		qsort(n->jchildren, (size_t)n->child_count, sizeof(int), cmp_joliet);
		for (int i = 1; i < n->child_count; i++) {
			const Node *a = &nodes[n->children[i - 1]], *b = &nodes[n->children[i]];
			if (strcmp(a->iso, b->iso) == 0)
				fail("%s and %s are both %s in %s: rename one", a->name, b->name, a->iso, ISO_NAMES);
		}
	}
	//? The 1st read file is the root's first file record as libyaul's make-iso and the emulators' CD blocks take
	//  it; the console's rule is not measured. A folder there would be read instead, so it is refused.
	if (nodes[0].child_count > 0 && nodes[nodes[0].children[0]].is_dir)
		fail("the folder %s comes before every file of the disc's root in ISO 9660 order, where the BIOS reads "
			"the first file (A.BIN): rename it", nodes[nodes[0].children[0]].name);
	/* So is a file before the SDK's program (#912): a name that starts with a digit sorts before A.BIN. A disc whose
	   program has another name has no A.BIN. */
	for (int i = 1; i < nodes[0].child_count; i++)
		if (strcmp(nodes[nodes[0].children[i]].iso, PROGRAM_ISO_NAME) == 0)
			fail("%s comes before A.BIN in the disc's root, in ISO 9660 order, and the BIOS would read it as the program: "
				"rename it, or put it in a folder", nodes[nodes[0].children[0]].name);
}

/* The file of the disc a path of the order names, or -1. */
static int node_find(const char *path) {
	int at = 0;
	while (at >= 0) {
		const char *end = strchr(path, '/');
		size_t len = end ? (size_t)(end - path) : strlen(path);
		int found = -1;
		for (int i = 0; i < nodes[at].child_count && found < 0; i++) {
			const Node *n = &nodes[nodes[at].first_child + i];
			if (strncmp(n->name, path, len) == 0 && n->name[len] == 0 && n->is_dir == (end != NULL))
				found = nodes[at].first_child + i;
		}
		if (!end) return found;
		at = found;
		path = end + 1;
	}
	return -1;
}

/* The files in the order their sectors go in: the program, the order's and the rest (satdisc_iso.h, SatdiscOrder). An
   extent is 0 until its file is laid out, so it says here which ones have a place. */
static void files_order(int folders) {
	file_count = 0;
	if (disc_order) {
		static int listed[MAX_FILES];
		const int program = nodes[0].child_count > 0 ? nodes[0].children[0] : -1;
		int program_listed = program < 0;
		if (disc_order->count > MAX_FILES) fail("the files' order names more files than a disc holds");
		for (int i = 0; i < disc_order->count; i++) {
			listed[i] = node_find(disc_order->paths[i]);
			if (listed[i] < 0)
				fail("the files' order names %s, which is not a file of the disc", disc_order->paths[i]);
			program_listed |= listed[i] == program;
			for (int j = 0; j < i; j++)
				if (listed[j] == listed[i]) fail("the files' order names %s twice", disc_order->paths[i]);
		}
		if (!program_listed) file_order[file_count++] = program;
		for (int i = 0; i < disc_order->count; i++) file_order[file_count++] = listed[i];
		for (int i = 0; i < file_count; i++) nodes[file_order[i]].placed = 1;
	}
	for (int k = 0; k < folders; k++) {
		const Node *d = &nodes[pt_order[k]];
		for (int i = 0; i < d->child_count; i++) {
			const Node *n = &nodes[d->children[i]];
			if (!n->is_dir && !n->placed) file_order[file_count++] = d->children[i];
		}
	}
}

/* The folders in path table order (ECMA-119 6.9.1): by level, then by parent's number, then by
   identifier, which is breadth first with each folder's entries in its directory's order. */
static void path_table_order(int joliet) {
	int *order = joliet ? jpt_order : pt_order;
	int n = 0;
	order[n++] = 0;
	if (joliet) nodes[0].jpt = 1; else nodes[0].pt = 1;
	for (int k = 0; k < n; k++) {
		const Node *f = &nodes[order[k]];
		const int *ch = joliet ? f->jchildren : f->children;
		for (int i = 0; i < f->child_count; i++) {
			if (!nodes[ch[i]].is_dir) continue;
			order[n] = ch[i];
			if (n + 1 > 0xFFFF) fail("too many folders for a path table's 16-bit numbers");
			if (joliet) nodes[ch[i]].jpt = (uint16_t)(n + 1); else nodes[ch[i]].pt = (uint16_t)(n + 1);
			n++;
		}
	}
	folder_count = n;
}

/* A directory record's length: 33 bytes, the identifier, and a byte to make it even (ECMA-119 9.1.12). */
static int record_len(int id_len) {
	return 33 + id_len + (id_len % 2 == 0 ? 1 : 0);
}

static const unsigned char *node_id(const Node *n, int joliet, int *len) {
	if (joliet) { *len = n->joliet_len; return n->joliet; }
	*len = (int)strlen(n->iso);
	return (const unsigned char *)n->iso;
}

/* A folder's directory in whole sectors: "." and "..", then its entries, none crossing a sector (ECMA-119
   6.8.1.1). */
static uint32_t dir_bytes(const Node *f, int joliet) {
	uint32_t off = 34 + 34;
	const int *ch = joliet ? f->jchildren : f->children;
	for (int i = 0; i < f->child_count; i++) {
		int id_len;
		node_id(&nodes[ch[i]], joliet, &id_len);
		uint32_t rec = (uint32_t)record_len(id_len);
		if (off % SECTOR_SIZE + rec > SECTOR_SIZE) off += SECTOR_SIZE - off % SECTOR_SIZE;
		off += rec;
	}
	return (off + SECTOR_SIZE - 1) / SECTOR_SIZE * SECTOR_SIZE;
}

/* A path table's bytes: per folder its identifier's length, 0, the extent, the parent's number and the identifier,
   padded to even (ECMA-119 9.4). The root's identifier is one 0 byte and it is its own parent. */
static uint32_t path_table_bytes(int joliet) {
	uint32_t size = 0;
	const int *order = joliet ? jpt_order : pt_order;
	for (int k = 0; k < folder_count; k++) {
		int id_len = 1;
		if (k > 0) node_id(&nodes[order[k]], joliet, &id_len);
		size += 8 + (uint32_t)id_len + (uint32_t)(id_len & 1);
	}
	return size;
}

static void path_table_write(int joliet, int big_endian, uint32_t sectors) {
	unsigned char *buf = (unsigned char *)calloc(sectors, SECTOR_SIZE);
	if (!buf) fail("out of memory");
	const int *order = joliet ? jpt_order : pt_order;
	uint32_t off = 0;
	for (int k = 0; k < folder_count; k++) {
		const Node *n = &nodes[order[k]];
		int id_len = 1;
		const unsigned char *id = (const unsigned char *)"";
		if (k > 0) id = node_id(n, joliet, &id_len);
		uint32_t extent = joliet ? n->jextent : n->extent;
		uint16_t parent = joliet ? nodes[n->parent].jpt : nodes[n->parent].pt;
		buf[off] = (unsigned char)id_len;
		buf[off + 1] = 0;
		if (big_endian) {
			put_be32(buf + off + 2, extent);
			buf[off + 6] = (unsigned char)(parent >> 8);
			buf[off + 7] = (unsigned char)(parent & 0xFF);
		} else {
			put_le32(buf + off + 2, extent);
			buf[off + 6] = (unsigned char)(parent & 0xFF);
			buf[off + 7] = (unsigned char)(parent >> 8);
		}
		memcpy(buf + off + 8, id, (size_t)id_len);
		off += 8 + (uint32_t)id_len + (uint32_t)(id_len & 1);
	}
	out_write(buf, (size_t)sectors * SECTOR_SIZE);
	free(buf);
}

static void dir_write(const Node *d, int joliet, const struct tm *tm) {
	uint32_t bytes = joliet ? d->jdir_bytes : d->dir_bytes;
	unsigned char *buf = (unsigned char *)calloc(1, bytes);
	if (!buf) fail("out of memory");
	const Node *parent = &nodes[d->parent];
	uint32_t off = 0;
	off += (uint32_t)write_dir_record(buf + off, joliet ? d->jextent : d->extent, bytes, tm, 0x02,
		(const unsigned char[]){ 0x00 }, 1);
	off += (uint32_t)write_dir_record(buf + off, joliet ? parent->jextent : parent->extent,
		joliet ? parent->jdir_bytes : parent->dir_bytes, tm, 0x02, (const unsigned char[]){ 0x01 }, 1);
	const int *ch = joliet ? d->jchildren : d->children;
	for (int i = 0; i < d->child_count; i++) {
		const Node *n = &nodes[ch[i]];
		int id_len;
		const unsigned char *id = node_id(n, joliet, &id_len);
		uint32_t rec = (uint32_t)record_len(id_len);
		if (off % SECTOR_SIZE + rec > SECTOR_SIZE) off += SECTOR_SIZE - off % SECTOR_SIZE;
		if (n->is_dir)
			write_dir_record(buf + off, joliet ? n->jextent : n->extent, joliet ? n->jdir_bytes : n->dir_bytes,
				tm, 0x02, id, id_len);
		else
			write_dir_record(buf + off, n->extent, n->size, tm, 0x00, id, id_len);
		off += rec;
	}
	out_write(buf, bytes);
	free(buf);
}

/* An a-character field of the Joliet SVD: the text as UCS-2 big-endian, then UCS-2 spaces; the last byte of a
   field of odd length, which no character fills, stays 0. */
static void put_ucs2(unsigned char *p, size_t field, const char *ascii) {
	size_t len = strlen(ascii);
	for (size_t i = 0; i + 1 < field; i += 2) {
		p[i] = 0;
		p[i + 1] = (unsigned char)(i / 2 < len ? ascii[i / 2] : ' ');
	}
	if (field % 2) p[field - 1] = 0;
}

static void build_free(void) {
	if (nodes) {
		for (int i = 0; i < node_count; i++) {
			free(nodes[i].children);
			free(nodes[i].jchildren);
		}
		free(nodes);
		nodes = NULL;
	}
	node_count = 0;
	free(ip_data);
	ip_data = NULL;
	free(file_buf);
	file_buf = NULL;
	if (file_in) fclose(file_in);
	file_in = NULL;
	scan_close();
}

/* The IP.BIN in a 32768-byte buffer, zero-padded (xorrisofs -generic-boot). */
static void ip_read(const char *ip_path) {
	FILE *f_ip = open_rb(ip_path);
	if (!f_ip) fail("cannot open IP.BIN");
	fseek(f_ip, 0, SEEK_END);
	long ip_size = ftell(f_ip);
	fseek(f_ip, 0, SEEK_SET);
	if (ip_size <= 0 || ip_size > SYSTEM_AREA_SECTORS * SECTOR_SIZE) {
		fclose(f_ip);
		fail("IP.BIN must be 1-32768 bytes");
	}
	ip_data = (unsigned char *)calloc(SYSTEM_AREA_SECTORS, SECTOR_SIZE);
	if (!ip_data) { fclose(f_ip); fail("out of memory"); }
	if (fread(ip_data, 1, (size_t)ip_size, f_ip) != (size_t)ip_size) {
		fclose(f_ip);
		fail("failed to read IP.BIN");
	}
	fclose(f_ip);
}

/* The three files the PVD names (xorrisofs -abstract/-biblio/-copyright) must be in the root. */
static void text_files_check(const char *cd_dir) {
	static const char *const names[] = { "ABS.TXT", "BIB.TXT", "CPY.TXT" };
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
		char path[SATDISC_MAX_PATH];
		safe_snprintf(path, sizeof path, "%s/%s", cd_dir, names[i]);
		FILE *f = open_rb(path);
		if (!f) fail("%s not found", names[i]);
		fclose(f);
	}
}

/* The build itself, between the entry point's setjmp and its build_free. */
static void build(const char *cd_dir, const char *ip_path, time_t date) {
	ip_read(ip_path);
	text_files_check(cd_dir);

	struct tm *utc = gmtime(&date);
	/* gmtime gives NULL past what it converts: on Windows (MSVC, measured 30-11-2026) the last second it takes is
	   32536850399, 3001-01-19 21:59:59 UTC, and 32536850400 fails; satdisc then stops instead of writing a date. */
	if (!utc) fail("the date %lld (seconds since 1970) is past what this system's gmtime converts", (long long)date);
	struct tm tm = *utc;

	/* The disc's tree: every file and folder under cd_dir (#195), dotfiles and ~ backups left out. */
	nodes = (Node *)calloc(MAX_FILES, sizeof(Node));
	if (!nodes) fail("out of memory");
	nodes[0].is_dir = 1;
	nodes[0].depth = 1;
	node_count = 1;
	scan(0, cd_dir);

	int joliet = 0;
	for (int i = 1; i < node_count; i++) {
		iso_name_make(&nodes[i]);
		joliet_name_make(&nodes[i]);
		joliet |= nodes[i].needs_joliet;
	}
	tree_sort();

	/* The layout: the system area, the volume descriptors (the PVD, the Joliet SVD when there is one, the
	   terminator), the path tables, the directories and the files, each folder's files in its directory's
	   order, or the caller's first (files_order, #912).
	   A disc of 8.3 names in one folder gets the sectors it had before: PVD 16, terminator 17, path
	   tables 18 and 19, root directory from 20, then the files. */
	path_table_order(0);
	uint32_t pt_size = path_table_bytes(0);
	uint32_t pt_sectors = (pt_size + SECTOR_SIZE - 1) / SECTOR_SIZE;
	uint32_t jpt_size = 0, jpt_sectors = 0;
	int folders = folder_count;
	if (joliet) {
		path_table_order(1);
		jpt_size = path_table_bytes(1);
		jpt_sectors = (jpt_size + SECTOR_SIZE - 1) / SECTOR_SIZE;
	}
	uint32_t s = PVD_SECTOR + 1 + (uint32_t)joliet + 1;
	uint32_t pt_l = s; s += pt_sectors;
	uint32_t pt_m = s; s += pt_sectors;
	uint32_t jpt_l = s; s += jpt_sectors;
	uint32_t jpt_m = s; s += jpt_sectors;
	for (int k = 0; k < folders; k++) {
		Node *d = &nodes[pt_order[k]];
		d->dir_bytes = dir_bytes(d, 0);
		d->extent = s;
		s += d->dir_bytes / SECTOR_SIZE;
	}
	if (joliet) {
		for (int k = 0; k < folders; k++) {
			Node *d = &nodes[jpt_order[k]];
			d->jdir_bytes = dir_bytes(d, 1);
			d->jextent = s;
			s += d->jdir_bytes / SECTOR_SIZE;
		}
	}
	files_order(folders);
	for (int k = 0; k < file_count; k++) {
		Node *n = &nodes[file_order[k]];
		n->extent = s;
		uint32_t file_sectors = (n->size + SECTOR_SIZE - 1) / SECTOR_SIZE;
		s += file_sectors ? file_sectors : 1;
	}
	uint32_t total_sectors = s;

	/* Sectors 0-15: IP.BIN zero-padded to 32768 bytes (system area) */
	out_write(ip_data, SYSTEM_AREA_SECTORS * SECTOR_SIZE);

	/* Sector 16: Primary Volume Descriptor (ECMA-119 8.4); with a Joliet tree, sector 17 is its
	   Supplementary Volume Descriptor (ECMA-119 8.5): the same fields with its own path tables and root, its
	   escape sequence, and its text fields in UCS-2. */
	unsigned char sector[SECTOR_SIZE];
	for (int vd = 0; vd <= joliet; vd++) {
		memset(sector, 0, SECTOR_SIZE);
		sector[0] = vd ? 2 : 1;
		memcpy(sector + 1, "CD001", 5);
		sector[6] = 1;

		if (vd) {
			put_ucs2(sector + 8, 32, "SEGA SEGASATURN");
			put_ucs2(sector + 40, 32, "");
			memcpy(sector + 88, JOLIET_ESCAPE, 3);
		} else {
			memcpy(sector + 8, "SEGA SEGASATURN", 15);
			memset(sector + 23, ' ', 32 - 15);
			memset(sector + 40, ' ', 32); /* volid "" -> 32 spaces */
		}

		put_s32(sector + 80, total_sectors);

		put_s16(sector + 120, 1);
		put_s16(sector + 124, 1);
		put_s16(sector + 128, SECTOR_SIZE);

		/* The path tables: their size, then the L table's sector, little-endian, and the M table's,
		   big-endian (8.4.14-8.4.18); the optional copies stay 0. */
		put_s32(sector + 132, vd ? jpt_size : pt_size);
		put_le32(sector + 140, vd ? jpt_l : pt_l);
		put_be32(sector + 148, vd ? jpt_m : pt_m);

		/* 156-189: the root directory's record (34 bytes, identifier = single 0x00 byte) */
		write_dir_record(sector + 156, vd ? nodes[0].jextent : nodes[0].extent,
			vd ? nodes[0].jdir_bytes : nodes[0].dir_bytes, &tm, 0x02, (const unsigned char[]){ 0x00 }, 1);

		if (vd) {
			put_ucs2(sector + 190, 128, "");
			put_ucs2(sector + 318, 128, "SEGA ENTERPRISES, LTD.");
			put_ucs2(sector + 446, 128, "SEGA ENTERPRISES, LTD.");
			put_ucs2(sector + 574, 128, "SEGA ENTERPRISES, LTD.");
			put_ucs2(sector + 702, 37, "CPY.TXT");
			put_ucs2(sector + 739, 37, "ABS.TXT");
			put_ucs2(sector + 776, 37, "BIB.TXT");
		} else {
			memset(sector + 190, ' ', 128); /* volume set id */

			memcpy(sector + 318, "SEGA ENTERPRISES, LTD.", 22);
			memset(sector + 340, ' ', 128 - 22);

			memcpy(sector + 446, "SEGA ENTERPRISES, LTD.", 22);
			memset(sector + 468, ' ', 128 - 22);

			memcpy(sector + 574, "SEGA ENTERPRISES, LTD.", 22);
			memset(sector + 596, ' ', 128 - 22);

			memcpy(sector + 702, "CPY.TXT", 7);
			memset(sector + 709, ' ', 37 - 7);

			memcpy(sector + 739, "ABS.TXT", 7);
			memset(sector + 746, ' ', 37 - 7);

			memcpy(sector + 776, "BIB.TXT", 7);
			memset(sector + 783, ' ', 37 - 7);
		}

		write_dec_datetime(sector + 813, &tm);
		write_dec_datetime(sector + 830, &tm);

		memset(sector + 847, '0', 16);
		sector[863] = 0;

		memset(sector + 864, '0', 16);
		sector[880] = 0;

		sector[881] = 1; /* file structure version */

		out_write(sector, SECTOR_SIZE);
	}

	/* Volume Descriptor Set Terminator */
	memset(sector, 0, SECTOR_SIZE);
	sector[0] = 255;
	memcpy(sector + 1, "CD001", 5);
	sector[6] = 1;
	out_write(sector, SECTOR_SIZE);

	/* The path tables (ECMA-119 9.4), L then M, the Joliet tree's after the primary's. Before #195 the one
	   entry began with the root's sector where the identifier's length goes, so the tables read as an entry
	   with a 20-byte name (L) or none (M); no reader we had used them. */
	path_table_write(0, 0, pt_sectors);
	path_table_write(0, 1, pt_sectors);
	if (joliet) {
		path_table_write(1, 0, jpt_sectors);
		path_table_write(1, 1, jpt_sectors);
	}

	/* The directories, in path table order: the primary tree's, then the Joliet tree's. */
	for (int k = 0; k < folders; k++)
		dir_write(&nodes[pt_order[k]], 0, &tm);
	if (joliet)
		for (int k = 0; k < folders; k++)
			dir_write(&nodes[jpt_order[k]], 1, &tm);

	/* File data: each file starts on a new sector, zero-padded; an empty one takes a sector */
	file_buf = (unsigned char *)malloc(SECTOR_SIZE);
	if (!file_buf) fail("out of memory");
	for (int k = 0; k < file_count; k++) {
		const Node *n = &nodes[file_order[k]];
		char full_path[SATDISC_MAX_PATH];
		node_path(file_order[k], cd_dir, full_path, sizeof full_path);
		file_in = open_rb(full_path);
		if (!file_in) fail("cannot open %s", full_path);

		size_t remaining = n->size;
		while (remaining > 0) {
			size_t to_read = (remaining < SECTOR_SIZE) ? remaining : SECTOR_SIZE;
			if (fread(file_buf, 1, to_read, file_in) != to_read)
				fail("read error: %s", full_path);
			if (to_read < SECTOR_SIZE)
				memset(file_buf + to_read, 0, SECTOR_SIZE - to_read);
			out_write(file_buf, SECTOR_SIZE);
			remaining -= to_read;
		}
		if (n->size == 0) {
			memset(file_buf, 0, SECTOR_SIZE);
			out_write(file_buf, SECTOR_SIZE);
		}
		fclose(file_in);
		file_in = NULL;
	}
	if (out_error) fail("%s", out_error);
}

int satdisc_iso_write_ordered(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const SatdiscOrder *order, const SatdiscSink *sink, char *error, size_t error_size) {
	full_names = names == SATDISC_NAMES_FULL;
	disc_order = order && order->count ? order : NULL;
	out_sink = sink;
	out_error = NULL;
	/* No local is written between the setjmp and a longjmp back to it, so none can be clobbered (C11 7.13.2.1). */
	if (setjmp(fail_jump) != 0) {
		build_free();
		if (error && error_size) snprintf(error, error_size, "%s", fail_message);
		return 1;
	}
	build(cd_dir, ip_path, date);
	build_free();
	return 0;
}

int satdisc_iso_write(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const SatdiscSink *sink, char *error, size_t error_size) {
	return satdisc_iso_write_ordered(cd_dir, ip_path, date, names, NULL, sink, error, error_size);
}

/* ---- The file sink: the file is created at the first write, once the tree has been accepted ---- */

typedef struct {
	const char *path;
	FILE *f;
} FileSink;

static const char *file_sink_write(void *context, const void *data, size_t size) {
	FileSink *fs = (FileSink *)context;
	if (!fs->f) {
		fs->f = open_wb(fs->path);
		if (!fs->f) return "cannot create output file";
	}
	return fwrite(data, 1, size, fs->f) == size ? NULL : "cannot write the image";
}

int satdisc_iso_file_ordered(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const SatdiscOrder *order, const char *out_path, char *error, size_t error_size) {
	FileSink fs = { out_path, NULL };
	SatdiscSink sink = { file_sink_write, &fs };
	int failed = satdisc_iso_write_ordered(cd_dir, ip_path, date, names, order, &sink, error, error_size);
	if (fs.f && fclose(fs.f) != 0 && !failed) {
		if (error && error_size) snprintf(error, error_size, "cannot write the image");
		failed = 1;
	}
	return failed;
}

int satdisc_iso_file(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const char *out_path, char *error, size_t error_size) {
	return satdisc_iso_file_ordered(cd_dir, ip_path, date, names, NULL, out_path, error, error_size);
}

/* ---- The audio tracks, the cue and a disc's kit (#177, #918): satdisc's track and cue commands as functions, and
 * the image step of saturn_add_disc made from a kit, for a host program that compiles these sources in ---- */

/* The mode a file is opened with: wide on Windows, where _wfopen wants UTF-16, narrow elsewhere. */
#ifdef _WIN32
#define PLAIN_MODE_READ L"rb"
#define PLAIN_MODE_WRITE L"wb"
#else
#define PLAIN_MODE_READ "rb"
#define PLAIN_MODE_WRITE "wb"
#endif

/* UTF-8 to UTF-16 for the Windows API, as to_wide does but returning NULL instead of longjmp: the kit's functions
 * run outside satdisc_iso_write's jmp_buf. */
#ifdef _WIN32
static wchar_t *plain_to_wide(const char *utf8) {
	int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
	if (n <= 0) return NULL;
	wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
	if (!w) return NULL;
	MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n);
	return w;
}

static FILE *plain_open(const char *path, const wchar_t *mode) {
	wchar_t *w = plain_to_wide(path);
	if (!w) return NULL;
	FILE *f = _wfopen(w, mode);
	free(w);
	return f;
}

static int plain_is_file(const char *path) {
	wchar_t *w = plain_to_wide(path);
	if (!w) return 0;
	DWORD attr = GetFileAttributesW(w);
	free(w);
	return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static int plain_make_dir(const char *path) {
	wchar_t *w = plain_to_wide(path);
	if (!w) return -1;
	int r = _wmkdir(w);
	free(w);
	return r;
}

static void plain_remove(const char *path) {
	wchar_t *w = plain_to_wide(path);
	if (w) {
		_wremove(w);
		free(w);
	}
}
#else
static FILE *plain_open(const char *path, const char *mode) {
	return fopen(path, mode);
}

static int plain_is_file(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int plain_make_dir(const char *path) {
	return mkdir(path, 0777);
}

static void plain_remove(const char *path) {
	remove(path);
}
#endif

/* Takes snprintf's result and refuses when the path did not fit: what says what was being built, for the message. */
static int plain_fits(size_t size, int n, const char *what, char *error, size_t error_size) {
	if (n < 0 || (size_t)n >= size) {
		if (error && error_size) snprintf(error, error_size, "path too long: %s", what);
		return -1;
	}
	return 0;
}

/* The pregap's INDEX 01 time: SATDISC_AUDIO_PREGAP_SECTORS sectors at 75 a second, as minutes:seconds:frames,
 * written from the macro so the cue and the track's silence cannot drift apart (#177). */
static void cue_pregap_time(char *buf, size_t size) {
	int frames = SATDISC_AUDIO_PREGAP_SECTORS % 75;
	int total = SATDISC_AUDIO_PREGAP_SECTORS / 75;
	int seconds = total % 60;
	int minutes = total / 60;
	snprintf(buf, size, "%02d:%02d:%02d", minutes, seconds, frames);
}

/* A WAV's format tags (RIFF/WAVE): PCM, and WAVE_FORMAT_EXTENSIBLE, whose own tag is the first word of its
 * sub-format, at byte 24 of the fmt chunk. */
#define WAV_TAG_PCM 1
#define WAV_TAG_EXTENSIBLE 0xFFFE
#define WAV_FMT_SIZE 16
#define WAV_FMT_EXTENSIBLE_SIZE 40
#define WAV_FMT_SUBTAG 24
/* The only samples a CD's audio sector holds (the Red Book's). */
#define CD_AUDIO_CHANNELS 2
#define CD_AUDIO_RATE 44100
#define CD_AUDIO_BITS 16

static unsigned get_le16(const unsigned char *p) {
	return p[0] | (unsigned)p[1] << 8;
}

static uint32_t get_le32(const unsigned char *p) {
	return get_le16(p) | (uint32_t)get_le16(p + 2) << 16;
}

/* Where a source's samples are (#494): the whole file, or a WAV's data chunk. A WAV was taken as raw samples whenever
 * its size was a multiple of 4, and the track began with its header, played. Leaves f at the first sample and their
 * bytes in *size, the file's size on entry. Returns 0, or 1 with the reason in error: a WAV that isn't CD audio, or
 * that ends before its chunks do. */
static int track_samples_find(FILE *f, const char *path, long *size, char *error, size_t error_size) {
	unsigned char head[12];
	size_t got = fread(head, 1, sizeof head, f);
	if (got != sizeof head || memcmp(head, "RIFF", 4) != 0 || memcmp(head + 8, "WAVE", 4) != 0) {
		fseek(f, 0, SEEK_SET);
		return 0;
	}
	long at = (long)sizeof head;
	int cd_audio = 0;
	unsigned char chunk[8];
	while (*size - at >= (long)sizeof chunk && fread(chunk, 1, sizeof chunk, f) == sizeof chunk) {
		uint32_t bytes = get_le32(chunk + 4);
		at += (long)sizeof chunk;
		if (bytes > (uint32_t)(*size - at)) {
			if (error && error_size) snprintf(error, error_size, "%s: a WAV cut short", path);
			return 1;
		}
		if (memcmp(chunk, "fmt ", 4) == 0 && bytes >= WAV_FMT_SIZE) {
			unsigned char fmt[WAV_FMT_EXTENSIBLE_SIZE] = { 0 };
			size_t want = bytes < sizeof fmt ? bytes : sizeof fmt;
			if (fread(fmt, 1, want, f) != want) break;
			unsigned tag = get_le16(fmt);
			if (tag == WAV_TAG_EXTENSIBLE) tag = get_le16(fmt + WAV_FMT_SUBTAG);
			cd_audio = tag == WAV_TAG_PCM && get_le16(fmt + 2) == CD_AUDIO_CHANNELS &&
				get_le32(fmt + 4) == CD_AUDIO_RATE && get_le16(fmt + 14) == CD_AUDIO_BITS;
		} else if (memcmp(chunk, "data", 4) == 0) {
			if (!cd_audio) {
				if (error && error_size)
					snprintf(error, error_size, "%s: a WAV that isn't CD audio (PCM, 2 channels, 44100 Hz, 16 bits)", path);
				return 1;
			}
			*size = (long)bytes;
			return 0;
		}
		/* A chunk of an odd size is followed by a byte of padding (RIFF). */
		at += (long)bytes + (long)(bytes & 1);
		if (fseek(f, at, SEEK_SET) != 0) break;
	}
	if (error && error_size) snprintf(error, error_size, "%s: a WAV with no samples", path);
	return 1;
}

/* An audio track's file as the cue names it: the pregap's silence, the audio as it is, and its last sector padded
 * with silence (#177), as satdisc's track command wrote it. */
int satdisc_track_file(const char *in_path, const char *out_path, char *error, size_t error_size) {
	FILE *f_in = plain_open(in_path, PLAIN_MODE_READ);
	if (!f_in) {
		if (error && error_size) snprintf(error, error_size, "cannot open %s", in_path);
		return 1;
	}
	fseek(f_in, 0, SEEK_END);
	long size = ftell(f_in);
	fseek(f_in, 0, SEEK_SET);
	if (size < 0) {
		fclose(f_in);
		if (error && error_size) snprintf(error, error_size, "cannot read %s", in_path);
		return 1;
	}
	if (track_samples_find(f_in, in_path, &size, error, error_size) != 0) {
		fclose(f_in);
		return 1;
	}
	if (size == 0) {
		fclose(f_in);
		if (error && error_size) snprintf(error, error_size, "%s: an audio track can't be empty", in_path);
		return 1;
	}
	if (size % SATDISC_AUDIO_FRAME_SIZE) {
		fclose(f_in);
		if (error && error_size)
			snprintf(error, error_size, "%s: not whole stereo samples of 16 bits", in_path);
		return 1;
	}
	FILE *f_out = plain_open(out_path, PLAIN_MODE_WRITE);
	if (!f_out) {
		fclose(f_in);
		if (error && error_size) snprintf(error, error_size, "cannot create %s", out_path);
		return 1;
	}
	unsigned char buf[SATDISC_AUDIO_SECTOR_SIZE];
	int failed = 0;
	memset(buf, 0, sizeof(buf));
	for (int i = 0; i < SATDISC_AUDIO_PREGAP_SECTORS; i++)
		failed |= fwrite(buf, 1, sizeof(buf), f_out) != sizeof(buf);
	size_t n;
	long total = 0;
	/* Up to the samples' end, not the file's: a WAV may have more chunks after them. */
	while (total < size && (n = fread(buf, 1, size - total < (long)sizeof(buf) ? (size_t)(size - total) : sizeof(buf),
		f_in)) > 0) {
		failed |= fwrite(buf, 1, n, f_out) != n;
		total += (long)n;
	}
	failed |= ferror(f_in) || total != size;
	memset(buf, 0, sizeof(buf));
	long pad = (SATDISC_AUDIO_SECTOR_SIZE - total % SATDISC_AUDIO_SECTOR_SIZE) % SATDISC_AUDIO_SECTOR_SIZE;
	if (pad) failed |= fwrite(buf, 1, (size_t)pad, f_out) != (size_t)pad;
	fclose(f_in);
	failed |= fclose(f_out) != 0;
	/* A track cut short would play as a shorter one: nothing is left behind. */
	if (failed) {
		plain_remove(out_path);
		if (error && error_size) snprintf(error, error_size, "cannot write %s", out_path);
		return 1;
	}
	return 0;
}

/* The cue as satdisc's cue command wrote it (#177): track 1 the image, then the audio files in their order, each
 * with its pregap. LF line ends on every system, so the file is opened in binary mode. */
int satdisc_cue_file(const char *cue_path, const char *image_name, const char *audio_name,
	const char *const *tracks, int track_count, char *error, size_t error_size) {
	if (track_count < 0 || track_count > SATDISC_AUDIO_TRACKS_MAX) {
		if (error && error_size)
			snprintf(error, error_size, "%d audio tracks; a disc holds tracks 1 to 99, so 98 at most",
				track_count);
		return 1;
	}
	FILE *f = plain_open(cue_path, PLAIN_MODE_WRITE);
	if (!f) {
		if (error && error_size) snprintf(error, error_size, "cannot create %s", cue_path);
		return 1;
	}
	int failed = 0;
	failed |= fprintf(f, "FILE \"%s\" BINARY\n", image_name) < 0;
	failed |= fprintf(f, "  TRACK 01 MODE1/2048\n") < 0;
	failed |= fprintf(f, "    INDEX 01 00:00:00\n") < 0;
	char gap[16];
	cue_pregap_time(gap, sizeof(gap));
	for (int i = 0; i < track_count; i++) {
		failed |= fprintf(f, "FILE \"%s/%s\" BINARY\n", audio_name, tracks[i]) < 0;
		failed |= fprintf(f, "  TRACK %02d AUDIO\n", i + 2) < 0;
		failed |= fprintf(f, "    INDEX 00 00:00:00\n") < 0;
		failed |= fprintf(f, "    INDEX 01 %s\n", gap) < 0;
	}
	failed |= fclose(f) != 0;
	if (failed) {
		plain_remove(cue_path);
		if (error && error_size) snprintf(error, error_size, "cannot write %s", cue_path);
		return 1;
	}
	return 0;
}

/* One line of the kit: the key up to the first space, the value the rest of the line as it is, or NULL when the
 * line holds no space. The line ends are already '\0', so the key is ended in place and the value points into the
 * buffer that was read: no fixed-size copies of names. */
static char *kit_split(char *line, char **value) {
	char *sp = strchr(line, ' ');
	if (!sp) return NULL;
	*sp = '\0';
	*value = sp + 1;
	return line;
}

/* A kit's player or track name: no folder separator and not empty, since it is a name in the folder, not a path. */
static int kit_plain_name(const char *name) {
	return name[0] != '\0' && !strchr(name, '/') && !strchr(name, '\\');
}

/* A message of the kit's into the caller's error: its size is the caller's, so a long path or name cuts the message
 * there and nothing else. GCC and Clang check its formats as printf's. */
#if defined(__GNUC__)
__attribute__((format(printf, 3, 4)))
#endif
static void kit_error(char *error, size_t error_size, const char *fmt, ...) {
	if (!error || !error_size) return;
	va_list args;
	va_start(args, fmt);
	vsnprintf(error, error_size, fmt, args);
	va_end(args);
}

/* The kit's file is a few lines: one past this is not a kit of these sources. */
#define KIT_FILE_MAX 65536
/* The player's files one kit names: the disc's own limit, satdisc_iso.c's MAX_FILES. */
#define KIT_PLAYERS_MAX MAX_FILES

/* A disc's kit as saturn_add_disc's <name>_kit target writes it (#918): the image step, for a player's tool that
 * finishes the disc with files of the player's own. */
int satdisc_kit_image(const char *kit_dir, const char *cd_dir, time_t date, const char *out_dir, const char *name,
	char *error, size_t error_size) {
	return satdisc_kit_image_without(kit_dir, cd_dir, date, out_dir, name, NULL, 0, error, error_size);
}

static int kit_named(const char *name, const char *const *names, int count) {
	for (int i = 0; i < count; i++)
		if (strcmp(names[i], name) == 0) return 1;
	return 0;
}

/* The same, some of the player's files left out (#1099). */
int satdisc_kit_image_without(const char *kit_dir, const char *cd_dir, time_t date, const char *out_dir,
	const char *name, const char *const *without, int without_count, char *error, size_t error_size) {
	char kit_path[SATDISC_ERROR_MAX], cd[SATDISC_ERROR_MAX], path[SATDISC_ERROR_MAX], ip[SATDISC_ERROR_MAX];
	char iso[SATDISC_ERROR_MAX], audio_dir[SATDISC_ERROR_MAX], cue_path[SATDISC_ERROR_MAX];
	char iso_name[SATDISC_ERROR_MAX], audio_name[SATDISC_ERROR_MAX];
	unsigned char *buf = NULL;
	char **players = NULL, **tracks = NULL, **order = NULL;
	int result = 1;

	if (plain_fits(sizeof kit_path, snprintf(kit_path, sizeof kit_path, "%s/%s", kit_dir, SATDISC_KIT_NAME),
		"the kit's file", error, error_size))
		goto done;
	FILE *f = plain_open(kit_path, PLAIN_MODE_READ);
	if (!f) {
		kit_error(error, error_size, "%s not found: not a disc kit (saturn_add_disc's %s_kit target writes it)",
			kit_path, name);
		goto done;
	}
	buf = (unsigned char *)malloc(KIT_FILE_MAX + 1);
	players = (char **)malloc(KIT_PLAYERS_MAX * sizeof(char *));
	tracks = (char **)malloc(SATDISC_AUDIO_TRACKS_MAX * sizeof(char *));
	order = (char **)malloc(MAX_FILES * sizeof(char *));
	if (!buf || !players || !tracks || !order) {
		fclose(f);
		kit_error(error, error_size, "out of memory");
		goto done;
	}
	size_t n = fread(buf, 1, KIT_FILE_MAX + 1, f);
	int read_failed = ferror(f);
	fclose(f);
	if (read_failed || n > KIT_FILE_MAX) {
		kit_error(error, error_size, read_failed ? "cannot read %s" : "%s: too long for a kit's file", kit_path);
		goto done;
	}
	buf[n] = '\0';

	/* The lines in the order they come: the pointers are into buf, freed at the end. */
	int player_count = 0, track_count = 0, order_count = 0, have_names = 0, first = 1;
	SatdiscNames names = SATDISC_NAMES_LEVEL1;
	for (char *line = (char *)buf, *next; *line; line = next) {
		char *nl = strchr(line, '\n');
		next = nl ? nl + 1 : line + strlen(line);
		if (nl) *nl = '\0';
		size_t len = strlen(line);
		/* CR LF too: a kit that went through an editor or git on Windows reads the same. */
		if (len && line[len - 1] == '\r') line[--len] = '\0';
		if (!len) continue;
		char *value = NULL;
		char *key = kit_split(line, &value);
		if (first) {
			/* The first line says which sources wrote the kit: an older version is read as it was written, a newer
			   one would carry what these sources can't do. */
			first = 0;
			char *end = NULL;
			long version = key && strcmp(key, "satdisc-kit") == 0 ? strtol(value, &end, 10) : 0;
			if (!end || end == value || *end || version < 1 || version > SATDISC_KIT_VERSION) {
				kit_error(error, error_size, "%s: not a kit of these sources (its first line is not satdisc-kit 1 to %d): "
					"a newer Janus's kit needs its sources", kit_path, SATDISC_KIT_VERSION);
				goto done;
			}
		} else if (key && strcmp(key, "names") == 0) {
			if (have_names) {
				kit_error(error, error_size, "%s: two names lines", kit_path);
				goto done;
			}
			have_names = 1;
			if (strcmp(value, "level1") == 0) {
				names = SATDISC_NAMES_LEVEL1;
			} else if (strcmp(value, "full") == 0) {
				names = SATDISC_NAMES_FULL;
			} else {
				kit_error(error, error_size, "%s: names \"%s\" is not level1 or full", kit_path, value);
				goto done;
			}
		} else if (key && strcmp(key, "order") == 0) {
			/* A path of the disc folder: whether it is a file there, the image says. */
			if (order_count >= MAX_FILES) {
				kit_error(error, error_size, "%s: more than %d order lines", kit_path, MAX_FILES);
				goto done;
			}
			order[order_count++] = value;
		} else if (key && strcmp(key, "player") == 0) {
			if (!kit_plain_name(value) || player_count >= KIT_PLAYERS_MAX) {
				kit_error(error, error_size, "%s: player \"%s\" is not a file of the disc folder's root, or one past %d",
					kit_path, value, KIT_PLAYERS_MAX);
				goto done;
			}
			players[player_count++] = value;
		} else if (key && strcmp(key, "track") == 0) {
			if (!kit_plain_name(value) || track_count >= SATDISC_AUDIO_TRACKS_MAX) {
				kit_error(error, error_size, "%s: track \"%s\" is not a file of audio/, or one past %d", kit_path, value,
					SATDISC_AUDIO_TRACKS_MAX);
				goto done;
			}
			tracks[track_count++] = value;
		} else {
			kit_error(error, error_size, "%s: \"%s%s%s\": these sources don't know this line: a newer Janus's kit needs "
				"its sources", kit_path, line, key ? " " : "", key ? value : "");
			goto done;
		}
	}
	if (first || !have_names) {
		kit_error(error, error_size, first ? "%s: empty, not a disc kit" : "%s: no names line (level1 or full)",
			kit_path);
		goto done;
	}

	/* The files left out go from the kit's lists, so a name that isn't in them was meant for another kit. */
	for (int i = 0; i < without_count; i++)
		if (!kit_named(without[i], (const char *const *)players, player_count)) {
			kit_error(error, error_size, "%s: %s, left out, is not one of its player files", kit_path, without[i]);
			goto done;
		}
	if (without_count) {
		int kept = 0;
		for (int i = 0; i < player_count; i++)
			if (!kit_named(players[i], without, without_count)) players[kept++] = players[i];
		player_count = kept;
		kept = 0;
		for (int i = 0; i < order_count; i++)
			if (!kit_named(order[i], without, without_count)) order[kept++] = order[i];
		order_count = kept;
	}

	/* The disc folder: the kit's cd/, or the caller's copy of it, where the player's files have been added. */
	if (plain_fits(sizeof cd, cd_dir ? snprintf(cd, sizeof cd, "%s", cd_dir) : snprintf(cd, sizeof cd, "%s/cd", kit_dir),
		"the disc folder", error, error_size))
		goto done;
	/* Every file the player's tool adds has to be there: without one the disc would build and lack it, and the game
	   fail later on the console. Nothing is written. */
	for (int i = 0; i < player_count; i++) {
		if (plain_fits(sizeof path, snprintf(path, sizeof path, "%s/%s", cd, players[i]), players[i], error,
			error_size))
			goto done;
		if (!plain_is_file(path)) {
			kit_error(error, error_size, "%s lacks %s, a file the player's tool adds (PLAYER_FILES): the image would not "
				"be the game's", cd, players[i]);
			goto done;
		}
	}

	/* The names the cue gives the image and the tracks' folder, beside it as the build's are (#177). */
	if (plain_fits(sizeof ip, snprintf(ip, sizeof ip, "%s/%s", cd, SATDISC_IP_NAME), "the disc folder's IP.BIN",
			error, error_size) ||
		plain_fits(sizeof iso_name, snprintf(iso_name, sizeof iso_name, "%s.iso", name), "the image's name", error,
			error_size) ||
		plain_fits(sizeof audio_name, snprintf(audio_name, sizeof audio_name, "%s.audio", name), "the audio folder's name",
			error, error_size) ||
		plain_fits(sizeof iso, snprintf(iso, sizeof iso, "%s/%s", out_dir, iso_name), "the image", error, error_size) ||
		plain_fits(sizeof audio_dir, snprintf(audio_dir, sizeof audio_dir, "%s/%s", out_dir, audio_name),
			"the audio folder", error, error_size) ||
		plain_fits(sizeof cue_path, snprintf(cue_path, sizeof cue_path, "%s/%s.cue", out_dir, name), "the cue", error,
			error_size))
		goto done;
	SatdiscOrder files = { (const char *const *)order, order_count };
	if (satdisc_iso_file_ordered(cd, ip, date, names, &files, iso, error, error_size) != 0)
		goto done;

	/* The audio tracks in the kit's order, NN.bin from 01 as saturn_add_disc names them, and the cue that names them. */
	char bin_bufs[SATDISC_AUDIO_TRACKS_MAX][8];
	const char *bin_names[SATDISC_AUDIO_TRACKS_MAX];
	if (track_count && plain_make_dir(audio_dir) != 0 && errno != EEXIST) {
		kit_error(error, error_size, "cannot create %s", audio_dir);
		goto done;
	}
	for (int i = 0; i < track_count; i++) {
		char src[SATDISC_ERROR_MAX], dst[SATDISC_ERROR_MAX];
		snprintf(bin_bufs[i], sizeof bin_bufs[i], "%02d.bin", i + 1);
		bin_names[i] = bin_bufs[i];
		if (plain_fits(sizeof src, snprintf(src, sizeof src, "%s/audio/%s", kit_dir, tracks[i]), tracks[i], error,
				error_size) ||
			plain_fits(sizeof dst, snprintf(dst, sizeof dst, "%s/%s", audio_dir, bin_names[i]), audio_dir, error,
				error_size) ||
			satdisc_track_file(src, dst, error, error_size) != 0)
			goto done;
	}
	result = satdisc_cue_file(cue_path, iso_name, audio_name, bin_names, track_count, error, error_size);

done:
	free(buf);
	free(players);
	free(order);
	free(tracks);
	return result;
}
