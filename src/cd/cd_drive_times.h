/**
 *    Name:         cd_drive_times.h
 *    Description:  The console's CD drive's measured times that both CD blocks take: the high-level one
 *                  (system_bus.cpp) and the SH-1 board's drive model (cd_board.cpp, #354). One table, here.
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>

namespace saturn
{

// Auth Device to EFLS on the console, 268-283 fields (4.59 s at 275, their middle; sdk/tests/cd_auth on a US Model 2
// with an original disc, 0.1.0 and 0.1.1, 10-12-2026), of which the auth's own reads take what they take, and the rest
// is this wait (#235, #254): 4470 ms gave the high-level block's cd_auth 268 fields, the range's low end, and 7 fields
// more, 117 ms, put it at the middle; since #284 the auth's seek to FAD 96 takes its time by distance, 16 sectors back
// from where cd_auth's read paused, 19 drive steps where it had one, so the wait is 127 ms less. The high-level block
// waits it before the auth's reads; the board's drive takes it on the ring seek (#354). //? What the console does in
// it isn't known.
static constexpr uint32_t CD_AUTH_WAIT_CONSOLE_MS = 4463;

// Every seek of the console's own drive but the first after the spin-up (#284): the time from a Play to its first
// sector, by how far its FAD is from the pickup's, the median of every time taken at that distance, forward and back.
//  - 0 to 2097 sectors: sdk/tests/cd_play 0.1.2 on a US Model 2 with Daytona USA's pressed disc (16-12-2026): 9
//    times at 0, 6 at 150, 1500 and 2097, 3 at 265, and one more at 265 (155 ms) by cd_seek 0.3.0 (22-12-2026).
//  - 2813: cd_seek 0.3.0, one time.
//  - 15000 and on: cd_play 0.1.0 with a CD-R (16-12-2026). //? Not measured on a pressed disc, whose data track
//    was too short. At 150 and 1500 the CD-R's medians were 131 and 225 ms against the pressed disc's 136 and 182.
// The times at one distance differ by up to ~70 ms between cases while each case's three mostly agree within
// ~10: what a case waits depends on more than the distance (the disc's turn under the pickup, up to one
// revolution, ~60 ms at the inner part and ~120 ms at the outer one at 2x), and that is not modelled. //? Neither
// is the direction (1500 back took 195-201 ms, forward 158-170). Between two distances the figure goes in a
// straight line, //? not measured; past the last it stays the last's. Left out: the seeks from a pause at the data
// track's end (536-624 ms, after Plays there that never gave a sector), //? why they take longer is not known.
static constexpr uint32_t CD_SEEK_CONSOLE_POINTS = 9;
static constexpr uint32_t CD_SEEK_CONSOLE_SECTORS[CD_SEEK_CONSOLE_POINTS] =
	{0, 150, 265, 1500, 2097, 2813, 15000, 50000, 225011};
static constexpr uint32_t CD_SEEK_CONSOLE_US[CD_SEEK_CONSOLE_POINTS] =
	{131100, 136000, 167000, 182400, 184500, 185000, 371500, 359600, 701800};

// The table's figure at `distance` sectors, in microseconds.
inline uint32_t cdSeekConsoleUs(uint32_t distance)
{
	for (uint32_t i = 1; i < CD_SEEK_CONSOLE_POINTS; i++)
	{
		if (distance > CD_SEEK_CONSOLE_SECTORS[i]) continue;
		const int64_t x0 = CD_SEEK_CONSOLE_SECTORS[i - 1], x1 = CD_SEEK_CONSOLE_SECTORS[i];
		const int64_t y0 = CD_SEEK_CONSOLE_US[i - 1], y1 = CD_SEEK_CONSOLE_US[i];
		return static_cast<uint32_t>(y0 + (y1 - y0) * (static_cast<int64_t>(distance) - x0) / (x1 - x0));
	}
	return CD_SEEK_CONSOLE_US[CD_SEEK_CONSOLE_POINTS - 1];
}

}
