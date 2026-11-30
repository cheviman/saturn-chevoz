#	Name:         chd_fixture.py
#	Description:  Writes the .cue/.bin of chd_fixture.chd (#262): three short tracks of known bytes, which
#	              tests/cd/chd.cpp works out again to check the CHD reader against the .bin the CHD came from.
#	Version:      0.1.0
#	Created:      29-11-2026
#	Modified:     29-11-2026
#	Author:       Sebastian Toyos
#
#	Usage: py chd_fixture.py <out folder>, then chdman createcd -i <out>/chd_fixture.cue -o chd_fixture.chd
#	(chd_fixture.chd in the repository was made by MAME's chdman 0.205).

import os
import sys

SECTOR = 2352           # bytes of a raw CD sector: a .bin of MODE1/2352 or AUDIO
FRAMES_PER_SECOND = 75  # CD frames (sectors) a second: a cue's MM:SS:FF counts them

# Track 1, MODE1/2352: noise, so chdman keeps its hunks uncompressed and the test can find one in the file and break
# its CRC. 17 frames: not a whole number of 4, so the track's padding in the CHD is exercised.
DATA_FRAMES = 17
DATA_SEED = 262
# Track 2, AUDIO: its pregap held in its own file before INDEX 01 (a Redump .bin), then its frames.
AUDIO2_PREGAP = 2 * FRAMES_PER_SECOND
AUDIO2_FRAMES = 75
# Track 3, AUDIO: a PREGAP the file doesn't hold (the cue's PREGAP), then its frames.
AUDIO3_PREGAP = 2 * FRAMES_PER_SECOND
AUDIO3_FRAMES = 50

LCG_MUL = 1103515245    # the C standard's example rand(): a fixed sequence both sides can work out
LCG_ADD = 12345
LCG_MASK = 0xFFFFFFFF
LCG_SHIFT = 24          # a byte from the state's top bits, the LCG's least regular low bits left out


def noise(count, seed):
	x = seed
	out = bytearray(count)
	for i in range(count):
		x = (x * LCG_MUL + LCG_ADD) & LCG_MASK
		out[i] = x >> LCG_SHIFT
	return bytes(out)


def ramp(count, step, offset):
	# Byte i is (i * step + offset + i / 2048) mod 256: compressible, and no two sectors alike.
	return bytes(((i * step) + offset + (i >> 11)) & 0xFF for i in range(count))


def tracks():
	return [
		noise(DATA_FRAMES * SECTOR, DATA_SEED),
		ramp((AUDIO2_PREGAP + AUDIO2_FRAMES) * SECTOR, 3, 0),
		ramp(AUDIO3_FRAMES * SECTOR, 5, 7),
	]


CUE = (
	'FILE "chd_fixture (Track 1).bin" BINARY\n'
	'  TRACK 01 MODE1/2352\n'
	'    INDEX 01 00:00:00\n'
	'FILE "chd_fixture (Track 2).bin" BINARY\n'
	'  TRACK 02 AUDIO\n'
	'    INDEX 00 00:00:00\n'
	'    INDEX 01 00:02:00\n'
	'FILE "chd_fixture (Track 3).bin" BINARY\n'
	'  TRACK 03 AUDIO\n'
	'    PREGAP 00:02:00\n'
	'    INDEX 01 00:00:00\n'
)


def main():
	out = sys.argv[1]
	os.makedirs(out, exist_ok=True)
	for number, data in enumerate(tracks(), 1):
		with open(os.path.join(out, 'chd_fixture (Track %d).bin' % number), 'wb') as f:
			f.write(data)
	with open(os.path.join(out, 'chd_fixture.cue'), 'w', newline='\n') as f:
		f.write(CUE)


if __name__ == '__main__':
	main()
