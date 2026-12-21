/**
 *    Name:         satdisc_iso.h
 *    Description:  The Saturn disc image's ISO 9660 builder, split out of satdisc (#70): a disc folder and its
 *                  IP.BIN as the image's 2048-byte sectors, written to a file (satdisc iso) or handed to a sink
 *                  (the emulator's disc folder, in memory). MIT, as the rest of tools/; emu/ (GPL v2 or later)
 *                  compiles it as it is, since the GPL takes MIT code.
 *    Version:      0.3.0
 *    Created:      29-11-2026
 *    Modified:     30-11-2026
 *    Author:       Sebastian Toyos
 */

#ifndef SATDISC_ISO_H
#define SATDISC_ISO_H

#include <stddef.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The image's logical sector (ECMA-119 6.1.2: 2048 bytes, the only size a MODE1/2048 track holds). */
#define SATDISC_SECTOR_SIZE 2048

/* The system area's file: a disc folder's root holds it under this name, and it goes to sectors 0-15, left out of
   the root's listing (#70). The SDK writes it there (saturn_add_disc, step d). */
#define SATDISC_IP_NAME "IP.BIN"

/* Room for an error message: a path and a sentence. */
#define SATDISC_ERROR_MAX 1280

/* Where the image's bytes go, in order from sector 0. write returns NULL when the bytes went, or the message
   the build stops with; the first one is the one reported. */
typedef struct SatdiscSink {
	const char *(*write)(void *context, const void *data, size_t size);
	void *context;
} SatdiscSink;

/* The primary volume's names (#248): ISO 9660 Level 1, 8.3 (the default, the tree #195 made), or full ISO 9660
   names, a file's name and extension 30 characters together and a folder's 30, cut as xorriso 1.5.6's
   -full-iso9660-filenames cuts them (SaturnRingLib's discs). The Joliet tree is the same in both. */
typedef enum SatdiscNames {
	SATDISC_NAMES_LEVEL1 = 0,
	SATDISC_NAMES_FULL = 1
} SatdiscNames;

/* The date the image's volume descriptors and directory records carry: SOURCE_DATE_EPOCH when it is set
   (reproducible-builds.org), read as a 64-bit count of seconds, otherwise `fallback`. Returns 0 with the date in
   *date, or 1 with the reason in error (error_size bytes, SATDISC_ERROR_MAX is enough) when SOURCE_DATE_EPOCH is set
   but isn't a whole number, or is one time_t can't hold (#336). */
int satdisc_iso_date(time_t fallback, time_t *date, char *error, size_t error_size);

/* Builds the image of the folder cd_dir (UTF-8) with ip_path (UTF-8, 1-32768 bytes) in its system area, dated
   `date`, its primary volume named as `names` says, and writes it to the sink. A root IP.BIN (SATDISC_IP_NAME) is left out of the listing. Returns 0, or 1
   with the reason in error (error_size bytes, SATDISC_ERROR_MAX is enough); nothing is written to the sink
   before the folder has been read and its tree accepted. Not reentrant: one build at a time. */
int satdisc_iso_write(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const SatdiscSink *sink, char *error, size_t error_size);

/* The same into the file out_path (UTF-8), created only once the tree has been accepted. */
int satdisc_iso_file(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const char *out_path, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
