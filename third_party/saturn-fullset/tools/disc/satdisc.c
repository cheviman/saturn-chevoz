/**
 *    Name:         satdisc.c
 *    Description:  Portable Sega Saturn disc image builder (ISO 9660 + CUE): the command line. The image is
 *                  satdisc_iso.c's (#70), which the emulator builds in memory too, and so are the audio tracks' files
 *                  and the cue's text (#918), which a game's disc maker compiles in: here, the arguments and the
 *                  listing of the tracks' folder.
 *    Version:      0.7.0
 *    Created:      17-11-2026
 *    Modified:     24-12-2026 (0.7.0: iso --order, #912); 21-12-2026 (0.6.0: track and cue through satdisc_track_file and satdisc_cue_file, #918; the
 *                  cue's paths and names UTF-8 on Windows too); 30-11-2026
 *    Author:       Sebastian Toyos
 */

#include "satdisc_iso.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <stdint.h>
#include <stdarg.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define MAX_FILES 4096
#define SATDISC_MAX_PATH 1024

static void die(const char *msg) {
	fprintf(stderr, "satdisc: %s\n", msg);
	exit(1);
}

static char *satdisc_strdup(const char *s) {
	size_t len = strlen(s) + 1;
	char *p = (char *)malloc(len);
	if (!p) die("out of memory");
	memcpy(p, s, len);
	return p;
}

/* sort -n on the leading digits, then byte order for the rest */
static int cmp_audio_files(const void *a, const void *b) {
	const char *na = *(const char *const *)a;
	const char *nb = *(const char *const *)b;

	int num_a = 0, num_b = 0;
	const char *pa = na, *pb = nb;
	while (isdigit((unsigned char)*pa)) { num_a = num_a * 10 + (*pa - '0'); pa++; }
	while (isdigit((unsigned char)*pb)) { num_b = num_b * 10 + (*pb - '0'); pb++; }

	if (num_a != num_b) return (num_a > num_b) - (num_a < num_b);
	return strcmp(na, nb);
}

static void safe_snprintf(char *buf, size_t size, const char *fmt, ...) {
	va_list args;
	va_start(args, fmt);
	int ret = vsnprintf(buf, size, fmt, args);
	va_end(args);
	if (ret < 0 || (size_t)ret >= size) die("path too long");
}

/* The last part of a path, after its last '/' or '\\': the name the cue gives the image and the tracks' folder. */
static const char *last_name(const char *path) {
	const char *slash = strrchr(path, '/');
	const char *back = strrchr(path, '\\');
	if (back && (!slash || back > slash)) slash = back;
	return slash ? slash + 1 : path;
}

/* A path of the command line as satdisc_iso.c takes it, UTF-8: on Windows argv comes in the ANSI code page. */
static void arg_path(const char *arg, char *out, size_t size) {
#ifdef _WIN32
	wchar_t w[SATDISC_MAX_PATH];
	if (MultiByteToWideChar(CP_ACP, 0, arg, -1, w, SATDISC_MAX_PATH) <= 0) die("path too long");
	if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)size, NULL, NULL) <= 0) die("path too long");
#else
	safe_snprintf(out, size, "%s", arg);
#endif
}

#define ISO_USAGE "satdisc iso [--full-names] [--order <list.txt>] <cd-directory> <IP.BIN> <output-directory> <name>\n"

/* The files' order (#912): a text file, UTF-8, a file of the disc a line, LF or CRLF. The lines stay in the buffer,
   which lasts as long as the program. */
static SatdiscOrder order_read(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) die("cannot open the files' order");
	if (fseek(f, 0, SEEK_END) != 0) die("cannot read the files' order");
	long size = ftell(f);
	rewind(f);
	char *text = size >= 0 ? (char *)malloc((size_t)size + 1) : NULL;
	const char **paths = (const char **)malloc(MAX_FILES * sizeof *paths);
	if (!text || !paths) die("out of memory");
	if (fread(text, 1, (size_t)size, f) != (size_t)size) die("cannot read the files' order");
	fclose(f);
	text[size] = 0;
	int count = 0;
	for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
		if (count >= MAX_FILES) die("too many files in the files' order");
		paths[count++] = line;
	}
	SatdiscOrder order = { paths, count };
	return order;
}

int main(int argc, char *argv[]) {
	if (argc < 2) {
		fprintf(stderr, "Usage: " ISO_USAGE);
		fprintf(stderr, "       satdisc cue <audio-tracks-directory> <image.iso>\n");
		fprintf(stderr, "       satdisc track <audio> <track.bin>\n");
		return 1;
	}

	if (strcmp(argv[1], "track") == 0) {
		if (argc != 4) {
			fprintf(stderr, "Usage: satdisc track <audio> <track.bin>\n");
			return 1;
		}
		char in_path[SATDISC_MAX_PATH], out_path[SATDISC_MAX_PATH], error[SATDISC_ERROR_MAX];
		arg_path(argv[2], in_path, sizeof in_path);
		arg_path(argv[3], out_path, sizeof out_path);
		if (satdisc_track_file(in_path, out_path, error, sizeof error) != 0)
			die(error);
		return 0;
	}

	if (strcmp(argv[1], "iso") == 0) {
		/* --full-names (#248): full ISO 9660 names in the primary volume; without it, Level 1 as before. */
		int arg = 2;
		const int full = argc > arg && strcmp(argv[arg], "--full-names") == 0;
		if (full) arg++;
		/* --order (#912): the files' sectors in the order the game reads them. */
		SatdiscOrder order = { NULL, 0 };
		if (argc > arg + 1 && strcmp(argv[arg], "--order") == 0) {
			order = order_read(argv[arg + 1]);
			arg += 2;
		}
		if (argc != arg + 4) {
			fprintf(stderr, "Usage: " ISO_USAGE);
			return 1;
		}
		char cd_dir[SATDISC_MAX_PATH], ip_path[SATDISC_MAX_PATH], out_dir[SATDISC_MAX_PATH], name[SATDISC_MAX_PATH];
		char out_path[SATDISC_MAX_PATH], error[SATDISC_ERROR_MAX];
		arg_path(argv[arg], cd_dir, sizeof cd_dir);
		arg_path(argv[arg + 1], ip_path, sizeof ip_path);
		arg_path(argv[arg + 2], out_dir, sizeof out_dir);
		arg_path(argv[arg + 3], name, sizeof name);
		safe_snprintf(out_path, sizeof(out_path), "%s/%s.iso", out_dir, name);
		/* Dated SOURCE_DATE_EPOCH when it is set, otherwise now; one that isn't a whole number stops the build (#336). */
		time_t date;
		if (satdisc_iso_date(time(NULL), &date, error, sizeof error) != 0)
			die(error);
		if (satdisc_iso_file_ordered(cd_dir, ip_path, date, full ? SATDISC_NAMES_FULL : SATDISC_NAMES_LEVEL1, &order,
			out_path, error, sizeof error) != 0)
			die(error);
		return 0;

	} else if (strcmp(argv[1], "cue") == 0) {
		if (argc != 4) {
			fprintf(stderr, "Usage: satdisc cue <audio-tracks-directory> <image.iso>\n");
			return 1;
		}
		FILE *f_img = fopen(argv[3], "rb");
		if (!f_img) die("image not found");
		fclose(f_img);

		/* UTF-8 from here on, as satdisc_cue_file takes the cue's path and writes the names (#918). */
		char audio_dir[SATDISC_MAX_PATH], image_path[SATDISC_MAX_PATH], cue_path[SATDISC_MAX_PATH];
		arg_path(argv[2], audio_dir, sizeof audio_dir);
		arg_path(argv[3], image_path, sizeof image_path);
		const char *base = last_name(image_path);
		const char *audio_base = last_name(audio_dir);
		size_t len = strlen(image_path);
		if (len >= 4 && strcmp(image_path + len - 4, ".iso") == 0)
			safe_snprintf(cue_path, sizeof cue_path, "%.*s.cue", (int)(len - 4), image_path);
		else
			safe_snprintf(cue_path, sizeof cue_path, "%s.cue", image_path);

		char **files = (char **)malloc(MAX_FILES * sizeof(char *));
		if (!files) die("out of memory");
		int count = 0;

#ifdef _WIN32
		/* The folder's names through the UTF-16 API, as satdisc_iso.c lists a disc folder: a name outside the ANSI code
		   page reaches the cue whole. */
		char search_path[SATDISC_MAX_PATH];
		wchar_t search_wide[SATDISC_MAX_PATH];
		safe_snprintf(search_path, sizeof(search_path), "%s\\*", audio_dir);
		if (MultiByteToWideChar(CP_UTF8, 0, search_path, -1, search_wide, SATDISC_MAX_PATH) <= 0) die("path too long");
		WIN32_FIND_DATAW fd;
		HANDLE hFind = FindFirstFileW(search_wide, &fd);
		if (hFind == INVALID_HANDLE_VALUE) die("cannot open audio directory");
		do {
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
			char name[SATDISC_MAX_PATH];
			if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, (int)sizeof name, NULL, NULL) <= 0)
				die("a name doesn't convert to UTF-8");
			if (count >= MAX_FILES) die("too many files");
			files[count] = satdisc_strdup(name);
			count++;
		} while (FindNextFileW(hFind, &fd) != 0);
		FindClose(hFind);
#else
		DIR *dir = opendir(audio_dir);
		if (!dir) die("cannot open audio directory");
		struct dirent *ent;
		while ((ent = readdir(dir)) != NULL) {
			if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
			char full_path[SATDISC_MAX_PATH];
			safe_snprintf(full_path, sizeof(full_path), "%s/%s", audio_dir, ent->d_name);
			struct stat st;
			if (stat(full_path, &st) != 0) continue;
			if (!S_ISREG(st.st_mode)) continue;

			if (count >= MAX_FILES) die("too many files");
			files[count] = satdisc_strdup(ent->d_name);
			count++;
		}
		closedir(dir);
#endif

		qsort(files, (size_t)count, sizeof(char *), cmp_audio_files);
		char error[SATDISC_ERROR_MAX];
		int failed = satdisc_cue_file(cue_path, base, audio_base, (const char *const *)files, count, error, sizeof error);
		for (int i = 0; i < count; i++)
			free(files[i]);
		free(files);
		if (failed) die(error);
		return 0;
	} else {
		fprintf(stderr, "Unknown command: %s\n", argv[1]);
		return 1;
	}
}
