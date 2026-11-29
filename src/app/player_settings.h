/**
 *    Name:         player_settings.h
 *    Description:  The player's settings by name (#264): the keys of settings.ini and what each one sets in the
 *                  application. The Settings page (ui_settings.cpp) draws their rows.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/app.h"

namespace saturn
{
namespace app
{
	// settings.ini's keys. Every one may be global or a game's own (the Settings page's switch: Global or the game).
	const char* const KEY_FULLSCREEN = "video.fullscreen";        // true / false
	const char* const KEY_WINDOW_SCALE = "video.window_scale";    // 0 (as the user left it) or 1-6 x 320x240 points
	const char* const KEY_INTEGER_SCALE = "video.integer_scale";  // true / false
	const char* const KEY_ASPECT = "video.aspect";                // tv / square / stretch
	const char* const KEY_FILTER = "video.filter";                // nearest / linear
	const char* const KEY_VSYNC = "video.vsync";                  // true / false
	const char* const KEY_GPU_BACKEND = "video.gpu_backend";      // auto / direct3d12 / vulkan / metal (at the next start)
	const char* const KEY_AUDIO_DEVICE = "audio.device";          // a playback device's name; empty: the default
	const char* const KEY_VOLUME = "audio.volume";                // 0-100
	const char* const KEY_LATENCY = "audio.latency_frames";       // 1-8 frames queued ahead
	const char* const KEY_BIOS = "bios.path";                     // the BIOS file the player chose
	const char* const KEY_REGION = "region";                      // bios / disc / japan / north-america / europe
	const char* const KEY_BACKUP_MODE = "backup.mode";            // per-game / shared
	const char* const KEY_CART = "cart";                          // by-disc, or a machine::CART_OPTIONS name (at the next start)
	const char* const CART_BY_DISC = "by-disc";
	const char* const BACKUP_FOLDER = "backup";                   // under the data folder

	const int WINDOW_SCALE_MAX = 6;
	const int VOLUME_MAX = 100;
	const int LATENCY_MIN = 1, LATENCY_MAX = 8;

	// The settings file's values, as the running game sees them, into app.present and app.audio (and the BIOS path
	// when none was given on the command line). Sets requests that only the main loop can carry out
	// (applyWindowSize, reopenAudio, toggleFullscreen) when a value they depend on changed.
	void applySettings(App& app);
}
}
