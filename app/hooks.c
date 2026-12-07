/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// What arqJAG adds to the shared app (app-hooks.h has what each hook is for).

#include "app-hooks.h"
#include "rc_consoles.h"

#include <string.h>
#include <strings.h>

// A disc image is a Jaguar CD game; anything else is a cartridge or a program for the console.
static uint32_t cheevosConsole(const uint8_t* data, size_t size) {
	(void) data;
	(void) size;
	const char* dot = strrchr(app.gamePath, '.');
	if (dot && (!strcasecmp(dot + 1, "cue") || !strcasecmp(dot + 1, "chd"))) {
		return RC_CONSOLE_ATARI_JAGUAR_CD;
	}
	return RC_CONSOLE_ATARI_JAGUAR;
}

const struct AppHooks appHooks = {
	.cheevosConsole = cheevosConsole,
};
