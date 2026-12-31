/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// What arqJAG adds to the shared app (app-hooks.h has what each hook is for).

#include "app-hooks.h"
#include "jag.h"
#include "rc_consoles.h"
#include "rc_hash.h"

#include <string.h>

// libretro/libretro.c
uint8_t* arqJagArchived(const char* path, size_t* size);

// A disc is a Jaguar CD game; anything else is a cartridge or a program for the console. The core reads a
// zipped cartridge itself, so the app is given it here, to be hashed as the game and not as the archive.
static uint32_t cheevosConsole(const uint8_t* data, size_t size) {
	(void) data;
	(void) size;
	if (jag.cd.present) {
		return RC_CONSOLE_ATARI_JAGUAR_CD;
	}
	if (app.loaded && !app.gameData) {
		app.gameData = arqJagArchived(app.gamePath, &app.gameSize);
	}
	return RC_CONSOLE_ATARI_JAGUAR;
}

// The disc for its achievements' hash, as the core has it open: whatever kind of file or archive it came
// from, with its sessions, which the hash needs (it is taken from the second one's first track) and which
// Arqulators' own reader for this (app/hooks/cdreader.c) doesn't know. Sectors are given whole, as
// RetroAchievements' reader gives a cue sheet's audio tracks.
static void* openTrack(const char* path, uint32_t track) {
	(void) path;
	for (int i = 0; jagCdRead && i < jagCdToc.tracks; i++) {
		struct JagCdTrack* const t = &jagCdToc.track[i];
		if (track == t->number || (track == RC_HASH_CDTRACK_FIRST_OF_SECOND_SESSION && t->session == 1) ||
			(track == RC_HASH_CDTRACK_LAST && i == jagCdToc.tracks - 1)) {
			return t;
		}
	}
	return NULL;
}

static size_t readSectors(void* handle, uint32_t sector, void* buffer, size_t bytes) {
	const struct JagCdTrack* const t = handle;
	bool const last = t == &jagCdToc.track[jagCdToc.tracks - 1] || t[1].session != t->session;
	int32_t const end = last ? jagCdToc.leadout[t->session] : t[1].lba;
	size_t done = 0;
	while (done < bytes && (int32_t) sector < end) {
		uint8_t raw[2352];
		if (!jagCdRead((int32_t) sector++, raw)) {
			break;
		}
		size_t const n = bytes - done < sizeof(raw) ? bytes - done : sizeof(raw);
		memcpy((uint8_t*) buffer + done, raw, n);
		done += n;
	}
	return done;
}

static void closeTrack(void* handle) {
	(void) handle;
}

static uint32_t firstSector(void* handle) {
	return (uint32_t) ((const struct JagCdTrack*) handle)->lba;
}

static struct rc_hash_cdreader discReader = { openTrack, readSectors, closeTrack, firstSector, NULL };

const struct AppHooks appHooks = {
	.cheevosConsole = cheevosConsole,
	.cheevosCdreader = &discReader,
};
