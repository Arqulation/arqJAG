# What the standalone app (Arqulators' app/) is for this core: its names, Android package, look and the
# games it opens. CMake writes them into app-info.h for the C code.
set(APP_ID arq_jag)
set(APP_NAME arqJAG)
set(APP_WORDMARK ARQJAG)
set(APP_ACCENT Orange)
set(APP_JAVA_PACKAGE org.arq_jag.app)
set(APP_JAVA_CLASS Arq_jag)
# Its version, and how it's built: the CMake option that turns it on, and its target.
set(APP_VERSION 1.5)
set(APP_BUILD_OPTION ARQ_JAG_APP)
set(APP_BUILD_TARGET arq_jag-app)
# For the desktop: what it is, and the files it opens.
set(APP_COMMENT "Atari Jaguar and Jaguar CD emulator")
set(APP_MIME application/x-atari-jaguar-rom application/x-cue application/x-chd application/zip application/x-7z-compressed)
# The console's screen: the window is a multiple of it before a game says its own.
set(APP_WINDOW 320 240)
# The game list's files (archives too), and what's looked for inside an archive.
set(APP_EXTENSIONS j64 jag rom abs cof prg bin cue chd m3u zip 7z)
set(APP_ARCHIVED j64 jag rom abs cof prg bin cue chd m3u)
# The systems: each one's key (its folder setting is <key>_folder), name, and the folder names it's
# found by in the Games folder (its key and these, any case). The keys are ROCKNIX's and ES-DE's folders.
set(APP_SYSTEMS atarijaguar atarijaguarcd)
set(APP_SYSTEM_atarijaguar "Atari Jaguar" jaguar "atari jaguar")
set(APP_SYSTEM_atarijaguarcd "Atari Jaguar CD" jaguarcd "jaguar cd" "atari jaguar cd")
# The keyboard's default keys, as SDL names them (NONE for none), in libretro's order: B, Y, Select,
# Start, Up, Down, Left, Right, A, X, L, R, L2, R2, L3, R3. APP_BUTTON_NAMES names them in the menus,
# and APP_BUTTON_ORDER lists them by libretro's numbers. The controller's number keys are on the
# shoulders and the right stick (and a keyboard's own number keys press them too).
set(APP_KEYS X Z BACKSPACE RETURN UP DOWN LEFT RIGHT C S Q W A D E R)
set(APP_BUTTON_NAMES B C Option Pause "D-Pad Up" "D-Pad Down" "D-Pad Left" "D-Pad Right" A "2" "1" "3" "4" "6" "*" "#")
# A, B, C, Pause, Option, the D-pad, then the number keys.
set(APP_BUTTON_ORDER 8 0 1 3 2 4 5 6 7 10 9 11 12 13 14 15)
# Help texts that name the console's buttons and what the app draws over its picture.
set(APP_HELP_SWAP "Off: B is the bottom button and A the right one. On: they swap, and C and 2.")
