/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arqJAG as a libretro core: cartridges, programs for RAM and Jaguar CD discs.

#include "jag.h"
#include "disc.h"
#include "files.h"
#include "libretro.h"
#include "options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_log_printf_t log_cb;

static bool loaded, pal;
static uint8_t* bootRom;
static struct Disc* disc;
static uint32_t lastWidth, lastHeight;

// The options in Arqulators' layout (docs/OPTIONS.md there): the sections in its order, and the
// definitions in the order of their sections. Keys and value strings never change.
static struct retro_core_option_v2_category optionCategories[] = {
	{ "system", "System", "The machine: how it is emulated, its TV standard and its boot ROM." },
	{ "input", "Input", "The controllers." },
	{ NULL, NULL, NULL },
};

static struct retro_core_option_v2_definition optionDefinitions[] = {
	{ "arq_jag_mode", "Mode", NULL,
		"Exact runs the 68000 and the two RISC processors a clock tick at a time. Balanced lets each run a "
		"short way before the others catch up. Fast runs the RISC processors as recompiled code, a longer way "
		"at a time, and a game that depends on fine timing between them may behave differently.",
		NULL, "system", { { "Fast", NULL }, { "Balanced", NULL }, { "Exact", NULL }, { NULL, NULL } }, "Fast" },
	{ "arq_jag_region", "Region", NULL,
		"The console's TV standard. Auto is NTSC, or PAL for a file whose name says Europe or PAL. Applies on "
		"Restart.",
		NULL, "system", { { "auto", "Auto" }, { "ntsc", "NTSC" }, { "pal", "PAL" }, { NULL, NULL } }, "auto" },
	{ "arq_jag_boot", "Boot ROM", NULL,
		"Start through the console's boot ROM, jagboot.rom in the system folder, with its logo. Off sets the "
		"console up as the boot ROM leaves it and starts the game at once. Applies on Restart.",
		NULL, "system", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_jag_keypad", "Number Keys on the Right Stick", NULL,
		"The right stick presses the keypad: left 7, up 8, right 9, down 0. L is 1, X is 2, R is 3, L2 is 4, "
		"R2 is 6, both together 5, L3 is * and R3 is #. A keyboard's number keys press the first controller's too.",
		NULL, "input", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ NULL, NULL, NULL, NULL, NULL, NULL, { { NULL, NULL } }, NULL },
};
static struct retro_core_options_v2 options = { optionCategories, optionDefinitions };

void retro_set_environment(retro_environment_t cb) {
	environ_cb = cb;
	struct retro_log_callback log;
	if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log)) {
		log_cb = log.log;
	}
	bool noGame = false;
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &noGame);
	optionsGive(cb, &options);
}

void retro_set_video_refresh(retro_video_refresh_t cb) {
	video_cb = cb;
}

void retro_set_audio_sample(retro_audio_sample_t cb) {
	(void) cb;
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) {
	audio_batch_cb = cb;
}

void retro_set_input_poll(retro_input_poll_t cb) {
	input_poll_cb = cb;
}

void retro_set_input_state(retro_input_state_t cb) {
	input_state_cb = cb;
}

void retro_init(void) {
	jagInit();
}

void retro_deinit(void) {
}

unsigned retro_api_version(void) {
	return RETRO_API_VERSION;
}

void retro_get_system_info(struct retro_system_info* info) {
	memset(info, 0, sizeof(*info));
	info->library_name = "arqJAG";
	info->library_version = ARQ_JAG_VERSION;
	info->valid_extensions = "j64|jag|rom|abs|cof|prg|bin|cue|chd";
	info->need_fullpath = true;
	info->block_extract = false;
}

// A field is VP + 1 half lines of HP + 1 clock ticks, as the boot ROM sets them for each standard.
static double fieldRate(void) {
	return pal ? JAG_CLOCK_PAL / (851.0 * 624.0) : JAG_CLOCK_NTSC / (845.0 * 524.0);
}

static void geometry(struct retro_game_geometry* g) {
	g->base_width = jagVideoWidth ? jagVideoWidth : 320;
	g->base_height = jagVideoHeight ? jagVideoHeight : 240;
	g->max_width = JAG_VIDEO_WIDTH;
	g->max_height = JAG_VIDEO_HEIGHT;
	g->aspect_ratio = 4.0f / 3.0f;
}

void retro_get_system_av_info(struct retro_system_av_info* info) {
	memset(info, 0, sizeof(*info));
	geometry(&info->geometry);
	info->timing.fps = fieldRate();
	info->timing.sample_rate = JAG_AUDIO_RATE;
	lastWidth = info->geometry.base_width;
	lastHeight = info->geometry.base_height;
}

void retro_set_controller_port_device(unsigned port, unsigned device) {
	(void) port;
	(void) device;
}

static int mode(void) {
	return optionIs(environ_cb, "arq_jag_mode", "Exact") ? MODE_EXACT : optionIs(environ_cb, "arq_jag_mode", "Balanced") ? MODE_BALANCED : MODE_FAST;
}

void retro_reset(void) {
	if (loaded) {
		jagPower(pal, mode());
	}
}

// ---- The disc
//
// A Jaguar disc is two sessions, and an image holds their tracks one after another; on the disc the
// second session's begin 11400 sectors later, past the first's lead-out (6750), the second's lead-in
// (4500) and its first track's pregap (150). The times have to be the disc's own: the CD unit's
// program hashes the table of contents and compares it with a signed value in the disc's header (see
// docs/OPEN-QUESTIONS.md). So the tracks of a later session are moved to where the disc has them, and
// the sectors between, which no image holds, read as silence.

enum { SESSION_GAP = 6750 + 4500 + 150 };
// Disc sectors at to end - 1 aren't in the image; from end on, the image's sector is the disc's less shift.
static struct {
	i32 at, end, shift;
} gap[8];
static int gaps;

static bool readSector(i32 lba, u8* sector) {
	if (!disc) {
		return false;
	}
	for (int g = gaps - 1; g >= 0; g--) {
		if (lba >= gap[g].end) {
			lba -= gap[g].shift;
			break;
		}
		if (lba >= gap[g].at) {
			memset(sector, 0, 2352);
			return true;
		}
	}
	// The disc library gives the subchannel after the sector; the core takes the sector's 2352 bytes.
	u8 raw[2352 + 96];
	discReadRaw(disc, lba, raw);
	memcpy(sector, raw, 2352);
	return true;
}

// Which session each track is in, from a cue sheet's "REM SESSION" lines (Redump writes them): false
// when it isn't a sheet or has none.
static bool cueSessions(const char* path, u8* session) {
	if (!arqHasExtension(path, "cue")) {
		return false;
	}
	size_t size = 0;
	uint8_t* text = arqReadFile(path, &size);
	if (!text) {
		return false;
	}
	bool found = false;
	unsigned now = 0;
	for (size_t at = 0; at < size;) {
		size_t end = at;
		while (end < size && text[end] != '\n') {
			end++;
		}
		while (at < end && (text[at] == ' ' || text[at] == '\t')) {
			at++;
		}
		char line[32];
		size_t const length = end - at < sizeof(line) - 1 ? end - at : sizeof(line) - 1;
		memcpy(line, text + at, length);
		line[length] = 0;
		unsigned n;
		if (sscanf(line, "REM SESSION %u", &n) == 1 && n >= 1 && n <= 99) {
			now = n - 1;
			found = true;
		} else if (sscanf(line, "TRACK %u", &n) == 1 && n < 100) {
			session[n] = (u8) now;
		}
		at = end + 1;
	}
	free(text);
	return found;
}

// Whether a track begins with the header of the track the CD unit starts from, the second session's
// first: "ATRI" sixteen times and then the text the unit's ROM looks for, "ATARI APPROVED DATA
// HEADER ATRI " (each pair of bytes swapped, as the disc holds its data), within a sector or two of
// the track's start. Other tracks, in either session, may have the same but with "!" for the last
// space, and are passed by (docs/OPEN-QUESTIONS.md, 38).
static bool hasHeader(i32 lba) {
	static const char text[] = "ATARI APPROVED DATA HEADER ATRI ";
	enum { SECTORS = 4 };
	static u8 near[SECTORS * 2352 + 96];
	for (int i = 0; i < SECTORS; i++) {
		u8 raw[2352 + 96];
		discReadRaw(disc, lba - 1 + i, raw);
		memcpy(near + i * 2352, raw, 2352);
	}
	unsigned run = 0;
	for (unsigned i = 0; i < SECTORS * 2352; i++) {
		run = near[i] == "TAIR"[run & 3] ? run + 1 : near[i] == 'T';
		if (run == 64) {
			unsigned k = 0;
			while (k < 32 && i + 1 + k < SECTORS * 2352 && near[i + 1 + k] == (u8) text[k ^ 1]) {
				k++;
			}
			if (k == 32) {
				return true;
			}
			run = 0;
		}
	}
	return false;
}

static void readToc(const char* path) {
	struct Toc toc;
	discToc(disc, &toc);
	memset(&jagCdToc, 0, sizeof(jagCdToc));
	gaps = 0;
	u8 sessionOf[101] = { 0 };
	bool const known = cueSessions(path, sessionOf);
	if (!known) {
		// Nothing says where the second session begins: at the first track with the header.
		for (int n = toc.first_track + 1; n <= toc.last_track && n < 100; n++) {
			if (hasHeader((i32) toc.tracks[n].lba)) {
				memset(sessionOf + n, 1, (size_t) (100 - n));
				break;
			}
		}
	}
	u8 session = 0;
	i32 shift = 0;
	for (int n = toc.first_track; n <= toc.last_track && n < 100 && jagCdToc.tracks < 99; n++) {
		struct DiscTrackLayout layout;
		bool const laid = discTrackLayout(disc, n, &layout);
		i32 const lba = (i32) toc.tracks[n].lba;
		// A new session: the sheet says so, or (when nothing does) the image has a gap as long as a lead-in before the track.
		if (n > toc.first_track && (sessionOf[n] != sessionOf[n - 1] || (!known && laid && layout.gap >= 4500))) {
			// How much of the gap the image's numbering has already, and where the last session's tracks end.
			i32 const numbered = laid ? layout.gap : 0;
			i32 const ends = lba - (laid ? layout.gapInImage : 0) - numbered + shift;
			jagCdToc.leadout[session++] = ends;
			if (numbered < SESSION_GAP && gaps < 8) {
				shift += SESSION_GAP - numbered;
				gap[gaps].at = ends;
				gap[gaps].end = ends + SESSION_GAP - numbered;
				gap[gaps].shift = shift;
				gaps++;
			}
		}
		struct JagCdTrack* track = &jagCdToc.track[jagCdToc.tracks++];
		track->number = (u8) n;
		track->session = session;
		track->control = toc.tracks[n].control;
		track->lba = lba + shift;
	}
	jagCdToc.leadout[session] = (i32) toc.tracks[100].lba + shift;
	jagCdToc.sessions = (u8) (session + 1);
}

// ---- Loading

static bool nameHas(const char* path, const char* word) {
	size_t const length = strlen(word);
	for (const char* p = path; *p; p++) {
		if (!strncasecmp(p, word, length)) {
			return true;
		}
	}
	return false;
}

static void describeInput(void) {
#define D(port, id, text) { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_##id, text }
#define PAD(port) D(port, UP, "Up"), D(port, DOWN, "Down"), D(port, LEFT, "Left"), D(port, RIGHT, "Right"), D(port, B, "B"), \
	D(port, A, "A"), D(port, Y, "C"), D(port, START, "Pause"), D(port, SELECT, "Option"), D(port, L, "1"), D(port, X, "2"), \
	D(port, R, "3"), D(port, L2, "4"), D(port, R2, "6"), D(port, L3, "*"), D(port, R3, "#"), \
	{ port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "7 / 9" }, \
	{ port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "8 / 0" }
	static const struct retro_input_descriptor pads[] = { PAD(0), PAD(1), { 0, 0, 0, 0, NULL } };
	environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void*) pads);
#undef D
#undef PAD
}

static void describeMemory(void) {
	static struct retro_memory_descriptor descriptors[1];
	memset(descriptors, 0, sizeof(descriptors));
	descriptors[0].flags = RETRO_MEMDESC_SYSTEM_RAM | RETRO_MEMDESC_BIGENDIAN;
	descriptors[0].ptr = jag.ram;
	descriptors[0].start = 0;
	descriptors[0].len = JAG_RAM_SIZE;
	struct retro_memory_map map = { descriptors, 1 };
	environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);
}

bool retro_load_game(const struct retro_game_info* game) {
	if (!game || !game->path) {
		return false;
	}
	enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
	if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
		return false;
	}
	const char* path = game->path;
	const char* region = optionValue(environ_cb, "arq_jag_region");
	pal = region && !strcmp(region, "pal");
	if (!region || !strcmp(region, "auto")) {
		pal = nameHas(path, "(Europe") || nameHas(path, "(PAL") || nameHas(path, "(Germany") || nameHas(path, "(France");
	}
	jag.cd.present = 0;
	jagCdRead = NULL;
	memset(&jagCdToc, 0, sizeof(jagCdToc));
	size_t size = 0;
	uint8_t* data;
	if (arqHasExtension(path, "cue") || arqHasExtension(path, "chd")) {
		// A disc: the CD unit, with its own ROM where a cartridge would be.
		data = arqSystemFile(environ_cb, "jagcd.rom", &size);
		if (!data) {
			arqLoadError(environ_cb, log_cb, "arqJAG", "a Jaguar CD disc needs the CD unit's ROM, jagcd.rom, in the system folder");
			return false;
		}
		disc = discOpen(path);
		if (!disc) {
			free(data);
			arqLoadError(environ_cb, log_cb, "arqJAG", "the disc image couldn't be opened");
			return false;
		}
		readToc(path);
		jagCdRead = readSector;
		jag.cd.present = 1;
	} else {
		data = arqReadFile(path, &size);
		if (!data) {
			arqLoadError(environ_cb, log_cb, "arqJAG", "the file couldn't be read");
			return false;
		}
	}
	bool const ok = jagLoad(data, size);
	free(data);
	if (!ok) {
		arqLoadError(environ_cb, log_cb, "arqJAG", "this isn't a Jaguar cartridge or program");
		retro_unload_game();
		return false;
	}
	jagSetBios(NULL);
	free(bootRom);
	bootRom = NULL;
	if (optionIs(environ_cb, "arq_jag_boot", "enabled")) {
		size_t bootSize = 0;
		bootRom = arqSystemFile(environ_cb, "jagboot.rom", &bootSize);
		if (bootRom && bootSize == JAG_BIOS_SIZE) {
			jagSetBios(bootRom);
		} else {
			free(bootRom);
			bootRom = NULL;
			struct retro_message m = { "arqJAG: no jagboot.rom in the system folder; starting without the boot ROM", 240 };
			environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &m);
		}
	}
	// The sound processor's wave table ROM, for whoever has read one out of a console; without it the
	// tables are made from their formulas.
	size_t waveSize = 0;
	uint8_t* wave = arqSystemFile(environ_cb, "jagwave.rom", &waveSize);
	if (wave) {
		jagSetWaveRom(wave, waveSize);
		free(wave);
	}
	jagPower(pal, mode());
	loaded = true;
	describeInput();
	describeMemory();
	if (log_cb) {
		log_cb(RETRO_LOG_INFO, "arqJAG: %s, %s%s\n", disc ? "a CD" : "a cartridge or program", pal ? "PAL" : "NTSC", bootRom ? ", through the boot ROM" : "");
		for (u32 i = 0; disc && i < jagCdToc.tracks; i++) {
			log_cb(RETRO_LOG_INFO, "arqJAG: track %u in session %u at sector %d\n", jagCdToc.track[i].number, jagCdToc.track[i].session + 1, jagCdToc.track[i].lba);
		}
	}
	return true;
}

bool retro_load_game_special(unsigned type, const struct retro_game_info* info, size_t num) {
	(void) type;
	(void) info;
	(void) num;
	return false;
}

void retro_unload_game(void) {
	loaded = false;
	jagCdRead = NULL;
	jag.cd.present = 0;
	if (disc) {
		discClose(disc);
		disc = NULL;
	}
	jagSetBios(NULL);
	free(bootRom);
	bootRom = NULL;
}

unsigned retro_get_region(void) {
	return pal ? RETRO_REGION_PAL : RETRO_REGION_NTSC;
}

// ---- Running

static u32 readPad(unsigned port, bool keypad) {
	static const struct { unsigned id; u32 bit; } buttons[] = {
		{ RETRO_DEVICE_ID_JOYPAD_UP, PAD_UP }, { RETRO_DEVICE_ID_JOYPAD_DOWN, PAD_DOWN }, { RETRO_DEVICE_ID_JOYPAD_LEFT, PAD_LEFT },
		{ RETRO_DEVICE_ID_JOYPAD_RIGHT, PAD_RIGHT }, { RETRO_DEVICE_ID_JOYPAD_A, PAD_A }, { RETRO_DEVICE_ID_JOYPAD_B, PAD_B },
		{ RETRO_DEVICE_ID_JOYPAD_Y, PAD_C }, { RETRO_DEVICE_ID_JOYPAD_START, PAD_PAUSE }, { RETRO_DEVICE_ID_JOYPAD_SELECT, PAD_OPTION },
		{ RETRO_DEVICE_ID_JOYPAD_L, PAD_1 }, { RETRO_DEVICE_ID_JOYPAD_X, PAD_2 }, { RETRO_DEVICE_ID_JOYPAD_R, PAD_3 },
		{ RETRO_DEVICE_ID_JOYPAD_L3, PAD_STAR }, { RETRO_DEVICE_ID_JOYPAD_R3, PAD_HASH },
	};
	u32 pad = 0;
	for (unsigned i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++) {
		if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, buttons[i].id)) {
			pad |= buttons[i].bit;
		}
	}
	bool const l2 = input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2);
	bool const r2 = input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2);
	pad |= l2 && r2 ? PAD_5 : l2 ? PAD_4 : r2 ? PAD_6 : 0;
	if (keypad) {
		int const x = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
		int const y = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
		pad |= x < -0x4000 ? PAD_7 : x > 0x4000 ? PAD_9 : 0;
		pad |= y < -0x4000 ? PAD_8 : y > 0x4000 ? PAD_0 : 0;
	}
	if (port == 0) {
		static const struct { unsigned key; u32 bit; } keys[] = {
			{ RETROK_0, PAD_0 }, { RETROK_1, PAD_1 }, { RETROK_2, PAD_2 }, { RETROK_3, PAD_3 }, { RETROK_4, PAD_4 }, { RETROK_5, PAD_5 },
			{ RETROK_6, PAD_6 }, { RETROK_7, PAD_7 }, { RETROK_8, PAD_8 }, { RETROK_9, PAD_9 }, { RETROK_MINUS, PAD_STAR },
			{ RETROK_EQUALS, PAD_HASH }, { RETROK_KP_MULTIPLY, PAD_STAR }, { RETROK_KP_DIVIDE, PAD_HASH },
		};
		for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
			if (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, keys[i].key)) {
				pad |= keys[i].bit;
			}
		}
	}
	return pad;
}

void retro_run(void) {
	bool updated = false;
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated) {
		optionsForget();
	}
	int const now = mode();
	if (now != jag.mode) {
		// Code made for one mode's way of running isn't kept for another's.
		jag.mode = (u8) now;
		gpuFlush();
		dspFlush();
	}
	input_poll_cb();
	bool const keypad = !optionIs(environ_cb, "arq_jag_keypad", "disabled");
	jagPads[0] = readPad(0, keypad);
	jagPads[1] = readPad(1, keypad);
	jagRunFrame();
	if (jagVideoWidth != lastWidth || jagVideoHeight != lastHeight) {
		struct retro_game_geometry g;
		geometry(&g);
		environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &g);
		lastWidth = jagVideoWidth;
		lastHeight = jagVideoHeight;
	}
	video_cb(jagVideo, jagVideoWidth, jagVideoHeight, JAG_VIDEO_WIDTH * sizeof(u32));
	if (jagAudioCount) {
		audio_batch_cb(jagAudio, jagAudioCount);
	}
}

// ---- States, saves and cheats

size_t retro_serialize_size(void) {
	return jagStateSize();
}

bool retro_serialize(void* data, size_t size) {
	if (!loaded || size < jagStateSize()) {
		return false;
	}
	jagStateSave(data);
	return true;
}

bool retro_unserialize(const void* data, size_t size) {
	return loaded && jagStateLoad(data, size);
}

void retro_cheat_reset(void) {
}

void retro_cheat_set(unsigned index, bool enabled, const char* code) {
	(void) index;
	(void) enabled;
	(void) code;
}

// The cartridge's EEPROM is the game's save; the console's RAM is there for achievements.
void* retro_get_memory_data(unsigned id) {
	return id == RETRO_MEMORY_SAVE_RAM ? (void*) jag.jerry.eeprom.data : id == RETRO_MEMORY_SYSTEM_RAM ? (void*) jag.ram : NULL;
}

size_t retro_get_memory_size(unsigned id) {
	return id == RETRO_MEMORY_SAVE_RAM ? (size_t) jag.jerry.eeprom.words * 2 : id == RETRO_MEMORY_SYSTEM_RAM ? JAG_RAM_SIZE : 0;
}
