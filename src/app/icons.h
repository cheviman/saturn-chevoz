/**
 *    Name:         icons.h
 *    Description:  The Font Awesome 7 Free glyphs chevoz's interface uses, as UTF-8 strings for Dear ImGui (#261).
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     14-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

// Codepoints from Font Awesome Free 7.3.1's css/fontawesome.css (--fa of each .fa-<name>); the glyphs are in
// fa-solid-900.otf, merged into every interface font (ui_theme.cpp). ICON_RANGE_* is the span the fonts load: every
// codepoint below falls in it, so a new icon outside it is a build-time question, not a missing glyph at run time.
#define ICON_RANGE_FIRST 0xF002
#define ICON_RANGE_LAST  0xF7C2

#define ICON_PLAY                     "\xef\x81\x8b"   // U+F04B fa-play
#define ICON_PAUSE                    "\xef\x81\x8c"   // U+F04C fa-pause
#define ICON_STOP                     "\xef\x81\x8d"   // U+F04D fa-stop
#define ICON_FORWARD_STEP             "\xef\x81\x91"   // U+F051 fa-forward-step
#define ICON_FORWARD                  "\xef\x81\x8e"   // U+F04E fa-forward
#define ICON_FLOPPY_DISK              "\xef\x83\x87"   // U+F0C7 fa-floppy-disk
#define ICON_FOLDER_OPEN              "\xef\x81\xbc"   // U+F07C fa-folder-open
// fa-desktop, not fa-display (U+E163): Inter has a glyph of its own at U+E163, and a merged font never replaces
// a glyph the first font has, so Video's icon came out as Inter's small mark (seen 30-11-2026, #349). Every icon
// is at U+F000 or above, where Inter has nothing (ICON_RANGE_FIRST).
#define ICON_DISPLAY                  "\xef\x8e\x90"   // U+F390 fa-desktop
#define ICON_VOLUME_HIGH              "\xef\x80\xa8"   // U+F028 fa-volume-high
#define ICON_SD_CARD                  "\xef\x9f\x82"   // U+F7C2 fa-sd-card
#define ICON_MICROCHIP                "\xef\x8b\x9b"   // U+F2DB fa-microchip
#define ICON_GAMEPAD                  "\xef\x84\x9b"   // U+F11B fa-gamepad
#define ICON_HOUSE                    "\xef\x80\x95"   // U+F015 fa-house
#define ICON_GEAR                     "\xef\x80\x93"   // U+F013 fa-gear
#define ICON_MAGNIFYING_GLASS         "\xef\x80\x82"   // U+F002 fa-magnifying-glass
#define ICON_STAR                     "\xef\x80\x85"   // U+F005 fa-star
#define ICON_CLOCK_ROTATE_LEFT        "\xef\x87\x9a"   // U+F1DA fa-clock-rotate-left
#define ICON_COMPACT_DISC             "\xef\x94\x9f"   // U+F51F fa-compact-disc
#define ICON_IMAGE                    "\xef\x80\xbe"   // U+F03E fa-image
#define ICON_CAMERA                   "\xef\x80\xb0"   // U+F030 fa-camera
#define ICON_CLOUD_ARROW_DOWN         "\xef\x83\xad"   // U+F0ED fa-cloud-arrow-down
#define ICON_CIRCLE_CHECK             "\xef\x81\x98"   // U+F058 fa-circle-check
#define ICON_CIRCLE_XMARK             "\xef\x81\x97"   // U+F057 fa-circle-xmark
#define ICON_TRIANGLE_EXCLAMATION     "\xef\x81\xb1"   // U+F071 fa-triangle-exclamation
#define ICON_BUG                      "\xef\x86\x88"   // U+F188 fa-bug
#define ICON_TERMINAL                 "\xef\x84\xa0"   // U+F120 fa-terminal
#define ICON_MEMORY                   "\xef\x94\xb8"   // U+F538 fa-memory
#define ICON_LAYER_GROUP              "\xef\x97\xbd"   // U+F5FD fa-layer-group
#define ICON_LIST                     "\xef\x80\xba"   // U+F03A fa-list
#define ICON_CIRCLE_DOT               "\xef\x86\x92"   // U+F192 fa-circle-dot
#define ICON_PLUG                     "\xef\x87\xa6"   // U+F1E6 fa-plug
#define ICON_EYE                      "\xef\x81\xae"   // U+F06E fa-eye
#define ICON_EYE_SLASH                "\xef\x81\xb0"   // U+F070 fa-eye-slash
#define ICON_STOPWATCH                "\xef\x8b\xb2"   // U+F2F2 fa-stopwatch
#define ICON_HARD_DRIVE               "\xef\x82\xa0"   // U+F0A0 fa-hard-drive
#define ICON_ROTATE                   "\xef\x8b\xb1"   // U+F2F1 fa-rotate
#define ICON_POWER_OFF                "\xef\x80\x91"   // U+F011 fa-power-off
#define ICON_ARROW_ROTATE_LEFT        "\xef\x83\xa2"   // U+F0E2 fa-arrow-rotate-left
#define ICON_CHEVRON_RIGHT            "\xef\x81\x94"   // U+F054 fa-chevron-right
#define ICON_CHEVRON_DOWN             "\xef\x81\xb8"   // U+F078 fa-chevron-down
#define ICON_FILE_LINES               "\xef\x85\x9c"   // U+F15C fa-file-lines
#define ICON_SLIDERS                  "\xef\x87\x9e"   // U+F1DE fa-sliders
#define ICON_XMARK                    "\xef\x80\x8d"   // U+F00D fa-xmark
#define ICON_CHECK                    "\xef\x80\x8c"   // U+F00C fa-check
#define ICON_CODE                     "\xef\x84\xa1"   // U+F121 fa-code
#define ICON_BARS_STAGGERED           "\xef\x95\x90"   // U+F550 fa-bars-staggered
#define ICON_EXPAND                   "\xef\x81\xa5"   // U+F065 fa-expand
#define ICON_BARS                     "\xef\x83\x89"   // U+F0C9 fa-bars: the pad's Menu (Start) in the hints
#define ICON_WINDOW_RESTORE           "\xef\x8b\x92"   // U+F2D2 fa-window-restore: the pad's View (Back) in the hints
