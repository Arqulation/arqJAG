/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arqJAG as a libretro core: cartridges, programs for RAM and Jaguar CD discs.

#include "jag.h"
#include "archive.h"
#include "crc32.h"
#include "disc.h"
#include "files.h"
#include "libretro.h"
#include "options.h"
#include "patch.h"
#include "stickdpad.h"
#include "workers.h"
#include <file/archive_file.h>
#include <libchdr/chd.h>
#include <lists/string_list.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_log_printf_t log_cb;

static bool loaded, pal;
static uint8_t* bootRom;

// A disc's save file: the CD unit's save memory (a 93C46), then the save cartridge's flash. The machine
// holds both (jag.cd); this copy is the frontend's, put into the machine at the first frame and taken
// from it whenever either is written (or a state is loaded).
enum { UNIT_SAVE = 128 };
static u8 discSave[UNIT_SAVE + sizeof(jag.saveCartFlash)];
static bool discSaveIn;

static void discSaveOut(bool always) {
	if (!jag.cd.present || !(always || jag.cd.eeprom.dirty || jag.cd.saveCart.dirty)) {
		return;
	}
	memcpy(discSave, jag.cd.eeprom.data, UNIT_SAVE);
	memcpy(discSave + UNIT_SAVE, jag.saveCartFlash, sizeof(jag.saveCartFlash));
	jag.cd.eeprom.dirty = 0;
	jag.cd.saveCart.dirty = 0;
}
static struct Disc* disc;
static uint32_t lastWidth, lastHeight;
static bool lastHi;

// The options in Arqulators' layout (docs/OPTIONS.md there): the sections in its order, and the
// definitions in the order of their sections. Keys and value strings never change.
static struct retro_core_option_v2_category optionCategories[] = {
	{ "system", "System", "The machine: how it is emulated, its TV standard and its boot ROM." },
	{ "system_performance", "System: Performance", "How much of the CPU the emulation uses." },
	{ "video", "Video", "The picture." },
	{ "input", "Input", "The controllers." },
	{ "link", "Link", "Two consoles linked by a cable." },
	{ "media", "Media and Saves", "How a disc in an archive is read, the cartridge's save chip and the CD unit's save cartridge." },
	{ NULL, NULL, NULL },
};

static struct retro_core_option_v2_definition optionDefinitions[] = {
	{ "arq_jag_mode", "Mode", NULL,
		"Exact runs the 68000 and the two RISC processors a clock tick at a time. Balanced lets each run a "
		"short way before the others catch up. Fast lets the RISC processors' recompiled code run on a longer way "
		"at a time, and a game that depends on fine timing between them may behave differently.",
		NULL, "system", { { "Fast", NULL }, { "Balanced", NULL }, { "Exact", NULL }, { NULL, NULL } }, "Fast" },
	{ "arq_jag_cpu_core", "CPU Emulation", NULL,
		"How the two RISC processors are run. Recompiler is usually the fastest; where generated code isn't "
		"allowed it is the Block Interpreter. Interpreter is the slowest. All give the same results, but in Fast "
		"Recompiler's timing is a little different.",
		NULL, "system", { { "recompiler", "Recompiler" }, { "blocks", "Block Interpreter" }, { "interpreter", "Interpreter" }, { NULL, NULL } },
		"recompiler" },
	{ "arq_jag_address_errors", "Address Errors", NULL,
		"Whether the 68000 takes an address error for a word or long access, or an instruction, at an odd "
		"address, as the processor does. Off leaves the address's lowest bit out, a few per cent faster; no game "
		"tested here needs it on.",
		NULL, "system", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_jag_region", "Region", NULL,
		"The console's TV standard. Auto is NTSC, or PAL for a file whose name says Europe or PAL. Applies on "
		"Restart.",
		NULL, "system", { { "auto", "Auto" }, { "ntsc", "NTSC" }, { "pal", "PAL" }, { NULL, NULL } }, "auto" },
	{ "arq_jag_boot", "Boot ROM", NULL,
		"Start through the console's boot ROM, jagboot.rom in the system folder, with its logo. Off sets the "
		"console up as the boot ROM leaves it and starts the game at once. Applies on Restart.",
		NULL, "system", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_jag_threads", "CPU Threads", NULL,
		"How many of the CPU's cores share the work of the 2x picture's textured surfaces, done once each "
		"field's picture is. Auto uses as many as there are, up to four; fewer leaves the others free. The "
		"picture is the same with any number. Used only at 2x.",
		NULL, "system_performance", { { "auto", "Auto" }, { "1", NULL }, { "2", NULL }, { "3", NULL }, { "4", NULL }, { NULL, NULL } },
		"auto" },
	{ "arq_jag_resolution", "Resolution", NULL,
		"How many times the console's resolution the picture is drawn at. At 2x textured walls, floors and "
		"other surfaces a game draws from a picture it walks in fractions, and objects drawn smaller than they "
		"are, show detail the console's picture leaves out; everything else is as the console draws it, "
		"enlarged. The game runs as it does at 1x.",
		NULL, "video", { { "1x", NULL }, { "2x", NULL }, { NULL, NULL } }, "1x" },
	{ "arq_jag_port1", "Port 1", NULL,
		"What is plugged into the first controller port. A Team Tap takes four controllers, the first this "
		"player's and the others players 3 to 5. A rotary controller is turned with the mouse or the left stick, "
		"and this player's controller is plugged through it.",
		NULL, "input", { { "pad", "Controller" }, { "teamtap", "Team Tap" }, { "rotary", "Rotary Controller" }, { NULL, NULL } }, "pad" },
	{ "arq_jag_port2", "Port 2", NULL,
		"What is plugged into the second controller port. A Team Tap takes four controllers, the first this "
		"player's and the others players 6 to 8. A rotary controller is turned with the mouse or the left stick, "
		"and this player's controller is plugged through it.",
		NULL, "input", { { "pad", "Controller" }, { "teamtap", "Team Tap" }, { "rotary", "Rotary Controller" }, { NULL, NULL } }, "pad" },
	{ "arq_jag_left_stick_dpad", "Left Stick as D-Pad", NULL,
		"The left stick presses the D-pad too. Off: the game ignores the left stick.",
		NULL, "input", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ "arq_jag_pro", "Pro Controller", NULL,
		"L, X and R press the Pro Controller's X, Y and Z buttons, which are the keypad's 9, 8 and 7, in place "
		"of 1, 2 and 3. L2 and R2 are its shoulder buttons either way (4 and 6).",
		NULL, "input", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_jag_keypad", "Number Keys on the Right Stick", NULL,
		"The right stick presses the keypad: left 7, up 8, right 9, down 0. L is 1, X is 2, R is 3, L2 is 4, "
		"R2 is 6, both together 5, L3 is * and R3 is #. A keyboard's number keys press the first controller's too.",
		NULL, "input", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ "arq_jag_link", "Link Cable", NULL,
		"Joins this console's serial port to another player's through the frontend's netplay, as a JagLink "
		"cable joins two consoles, for the games played that way; each player runs their own console. Off "
		"keeps netplay as one console shared by the players. Applies when a game is loaded.",
		NULL, "link", { { "disabled", "Off" }, { "jaglink", "JagLink" }, { NULL, NULL } }, "disabled" },
	{ "arq_jag_link_delay", "Link Delay", NULL,
		"How long a character takes from one console to the other; a cable takes none. The two consoles run in "
		"step, so a connection slower than this slows both down. More keeps full speed over a slower "
		"connection, but a game may give up on the link. Applies when a game is loaded.",
		NULL, "link", { { "1", "4 ms" }, { "2", "8 ms" }, { "4", "17 ms" }, { "8", "33 ms" }, { "12", "50 ms" }, { NULL, NULL } }, "2" },
	{ "arq_jag_archives", "Archives", NULL,
		"How a disc in a .zip or .7z is read. In Place reads it from the archive as it is (a .7z, or a CHD "
		"inside, goes to RAM). RAM refuses a disc it has no room for; Compressed RAM needs about a quarter "
		"less. Applies when a game is loaded.",
		NULL, "media", { { "In Place", NULL }, { "RAM", NULL }, { "RAM, compressed", "Compressed RAM" }, { "Storage", NULL }, { NULL, NULL } }, "In Place" },
	{ "arq_jag_eeprom", "Save Chip", NULL,
		"The size of the cartridge's EEPROM, where its saves are kept. Atari's cartridges have 128 bytes and a "
		"few later ones more. Auto knows those, and makes the chip bigger for any other game that asks for more "
		"the first time it saves; choose the size here to keep that game's saves from one session to the next. "
		"Applies when a game is loaded.",
		NULL, "media", { { "auto", "Auto" }, { "128", "128 bytes" }, { "512", "512 bytes" }, { "2048", "2 KB" }, { NULL, NULL } }, "auto" },
	{ "arq_jag_save_cartridge", "CD Save Cartridge", NULL,
		"A save cartridge (Atari's Memory Track) in the CD unit's slot: discs that can save to one keep their "
		"saves there. Its 128 KB are kept in the disc's save file, so each disc has a cartridge of its own. "
		"Off leaves the slot empty, as on a unit without one. Applies on Restart.",
		NULL, "media", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ NULL, NULL, NULL, NULL, NULL, NULL, { { NULL, NULL } }, NULL },
};
static struct retro_core_options_v2 options = { optionCategories, optionDefinitions };

// ---- The link cable, over the frontend's netplay. At the end of each of the core's link slices (a
// quarter of a frame) a console sends the characters it sent in that slice as one packet: the slice's
// number (four bytes), then each character's time in the slice (four) and bits (two), little-endian;
// it sends one every slice, empty or not. The two consoles run in step: before its slice n a console
// waits for the other's slice n - linkDelay, whose characters arrive in slice n at the times they were
// sent. A network slower than the delay allows slows both consoles down instead of making characters
// late. If the other console sends nothing for five seconds, or gets further ahead than this one can
// hold, the two are out of step: until the next connection this one waits for nothing and takes the
// other's characters as they come, at the end of its next slice.

// A wait for the other console polls every 200 microseconds, for five seconds at most.
enum { LINK_SLICES = 64, LINK_WAIT_POLLS = 25000 };

static retro_netpacket_send_t linkSend;
static retro_netpacket_poll_receive_t linkPoll;
static bool linkPeer;          // the other console is there
static bool linkLoose;         // out of step: linkFrom holds the other's slices as they came
static u32 linkSlice;          // this console's slices since it was
static u32 linkDelay = 2;
static u32 linkTaken;          // in step: the other console's slices handed to this one
static u32 linkIn, linkOut;    // out of step: slices come and handed over
static struct {
	bool here;
	u32 slice, count;
	struct JagLinkChar chars[JAG_LINK_MAX];
} linkFrom[LINK_SLICES];

static void linkReset(bool peer) {
	linkPeer = peer;
	linkLoose = false;
	linkSlice = 0;
	linkTaken = 0;
	linkIn = linkOut = 0;
	for (u32 i = 0; i < LINK_SLICES; i++) {
		linkFrom[i].here = false;
	}
}

// Out of step from here on: what was held for the next slices is dropped.
static void linkLoosen(void) {
	linkLoose = true;
	linkIn = linkOut = 0;
}

static void RETRO_CALLCONV linkStart(uint16_t id, retro_netpacket_send_t send, retro_netpacket_poll_receive_t poll) {
	linkSend = send;
	linkPoll = poll;
	// A client has the host there from the start; the host waits for a client.
	linkReset(id != 0);
	jagLinked = true;
}

static void RETRO_CALLCONV linkReceive(const void* data, size_t size, uint16_t id) {
	(void) id;
	const u8* p = data;
	if (size < 4) {
		return;
	}
	u32 const slice = (u32) p[0] | (u32) p[1] << 8 | (u32) p[2] << 16 | (u32) p[3] << 24;
	linkPeer = true;
	if (!linkLoose && slice >= linkTaken + LINK_SLICES) {
		linkLoosen();
	}
	u32 at;
	if (linkLoose) {
		// The oldest goes if the other console is that far ahead.
		if (linkIn - linkOut == LINK_SLICES) {
			linkOut++;
		}
		at = linkIn++ % LINK_SLICES;
	} else if (slice < linkTaken) {
		return;
	} else {
		at = slice % LINK_SLICES;
	}
	struct JagLinkChar* const chars = linkFrom[at].chars;
	u32 count = 0;
	for (size_t at = 4; at + 6 <= size && count < JAG_LINK_MAX; at += 6, count++) {
		chars[count].at = (u32) p[at] | (u32) p[at + 1] << 8 | (u32) p[at + 2] << 16 | (u32) p[at + 3] << 24;
		chars[count].bits = (u16) (p[at + 4] | p[at + 5] << 8);
	}
	linkFrom[at].slice = slice;
	linkFrom[at].count = count;
	linkFrom[at].here = true;
}

static void RETRO_CALLCONV linkStop(void) {
	linkSend = NULL;
	linkPoll = NULL;
	jagLinked = false;
	linkReset(false);
}

// A cable has two ends: the host takes one other console, and starts counting slices with it.
static bool RETRO_CALLCONV linkConnected(uint16_t id) {
	(void) id;
	if (linkPeer) {
		return false;
	}
	linkReset(true);
	return true;
}

static void RETRO_CALLCONV linkDisconnected(uint16_t id) {
	(void) id;
	linkReset(false);
}

static const struct retro_netpacket_callback linkCallbacks = {
	linkStart, linkReceive, linkStop, NULL, linkConnected, linkDisconnected, "arqJAG JagLink 2",
};

static bool linkHas(u32 slice) {
	return linkFrom[slice % LINK_SLICES].here && linkFrom[slice % LINK_SLICES].slice == slice;
}

// The end of a slice (jagLinkTick): this one's characters out, then the other's for the next in.
static void linkTick(void) {
	if (!linkSend || !linkPeer) {
		return;
	}
	static u8 packet[4 + JAG_LINK_MAX * 6];
	packet[0] = (u8) linkSlice;
	packet[1] = (u8) (linkSlice >> 8);
	packet[2] = (u8) (linkSlice >> 16);
	packet[3] = (u8) (linkSlice >> 24);
	for (u32 i = 0; i < jagLinkSentCount; i++) {
		u32 const at = (u32) jagLinkSent[i].at;
		u16 const bits = jagLinkSent[i].bits;
		u8* const p = packet + 4 + 6 * i;
		p[0] = (u8) at;
		p[1] = (u8) (at >> 8);
		p[2] = (u8) (at >> 16);
		p[3] = (u8) (at >> 24);
		p[4] = (u8) bits;
		p[5] = (u8) (bits >> 8);
	}
	linkSend(RETRO_NETPACKET_RELIABLE | RETRO_NETPACKET_FLUSH_HINT, packet, 4 + 6 * jagLinkSentCount, RETRO_NETPACKET_BROADCAST);
	linkSlice++;
	if (!linkLoose && linkSlice >= linkDelay) {
		u32 const need = linkSlice - linkDelay;
		for (u32 waited = 0; !linkHas(need) && linkPoll && linkPeer && !linkLoose; waited++) {
			if (waited == LINK_WAIT_POLLS) {
				linkLoosen();
				break;
			}
			linkPoll();
			if (!linkHas(need)) {
				usleep(200);
			}
		}
		while (!linkLoose && linkTaken <= need && linkHas(linkTaken)) {
			jagLinkReceive(linkFrom[linkTaken % LINK_SLICES].chars, linkFrom[linkTaken % LINK_SLICES].count);
			linkFrom[linkTaken % LINK_SLICES].here = false;
			linkTaken++;
		}
	}
	if (linkLoose) {
		if (linkPoll) {
			linkPoll();
		}
		while (linkOut != linkIn) {
			jagLinkReceive(linkFrom[linkOut % LINK_SLICES].chars, linkFrom[linkOut % LINK_SLICES].count);
			linkOut++;
		}
	}
}

static void giveDiscControl(retro_environment_t cb);

void retro_set_environment(retro_environment_t cb) {
	environ_cb = cb;
	struct retro_log_callback log;
	if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log)) {
		log_cb = log.log;
	}
	bool noGame = false;
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &noGame);
	// A cartridge named by itself comes as the frontend read it, from an archive too, so that its achievements
	// and patches are found as for any other core.
	static const struct retro_system_content_info_override overrides[] = {
		{ "j64|jag|rom|abs|cof|prg|bin", false, false }, { "zip|7z", true, false }, { NULL, false, false },
	};
	cb(RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE, (void*) overrides);
	giveDiscControl(cb);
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
	jagFree();
}

unsigned retro_api_version(void) {
	return RETRO_API_VERSION;
}

void retro_get_system_info(struct retro_system_info* info) {
	memset(info, 0, sizeof(*info));
	info->library_name = "arqJAG";
	info->library_version = ARQ_JAG_VERSION;
	info->valid_extensions = "j64|jag|rom|abs|cof|prg|bin|cue|chd|m3u|zip|7z";
	info->need_fullpath = true;
	info->block_extract = true;  // (a disc is read from its archive)
}

// A field is VP + 1 half lines of HP + 1 clock ticks, as the boot ROM sets them for each standard.
static double fieldRate(void) {
	return pal ? JAG_CLOCK_PAL / (851.0 * 624.0) : JAG_CLOCK_NTSC / (845.0 * 524.0);
}

static void geometry(struct retro_game_geometry* g) {
	u32 const scale = jagHiRes ? 2 : 1;
	g->base_width = scale * (jagVideoWidth ? jagVideoWidth : 320);
	g->base_height = scale * (jagVideoHeight ? jagVideoHeight : 240);
	g->max_width = JAG_HI_WIDTH;
	g->max_height = JAG_HI_HEIGHT;
	g->aspect_ratio = 4.0f / 3.0f;
}

void retro_get_system_av_info(struct retro_system_av_info* info) {
	memset(info, 0, sizeof(*info));
	geometry(&info->geometry);
	info->timing.fps = fieldRate();
	info->timing.sample_rate = JAG_AUDIO_RATE;
	lastWidth = jagVideoWidth;
	lastHeight = jagVideoHeight;
	lastHi = jagHiRes;
}

// ---- The 2x picture's sampling, once the picture is done (jagHiSampling), on threads: the CPU Threads
// option's count, or with Auto as many as there are cores, up to four. With one it is done on the
// frontend's thread; the picture is the same with any count.

enum { HI_THREADS = 4 };
static int hiThreads = 1;

static void quartersPart(int i) {
	jagHiQuarters((u32) i, (u32) hiThreads);
}

static void applyPart(int i) {
	jagHiApply((u32) i, (u32) hiThreads);
}

static void hiSnapshot(void) {
	workersRun(quartersPart, hiThreads);
	workersRun(applyPart, hiThreads);
}

static int threadsWanted(void) {
	struct retro_variable v = { "arq_jag_threads", NULL };
	int n = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &v) && v.value ? atoi(v.value) : 0;
	if (n < 1) {
		static long cores;
		if (!cores) {
			cores = sysconf(_SC_NPROCESSORS_ONLN);
			cores = cores < 1 ? 1 : cores;
		}
		n = cores > HI_THREADS ? HI_THREADS : (int) cores;
	}
	return n > HI_THREADS ? HI_THREADS : n;
}

static void hiSampling(bool hi) {
	u32 const how = hi ? JAG_HI_LATER : JAG_HI_NOW;
	int const threads = hi ? threadsWanted() : 1;
	if (threads != hiThreads || (threads > 1 && workersAsked() != threads)) {
		hiThreads = threads;
		if (threads > 1) {
			workersStart(threads);
		} else {
			workersStop();
		}
	}
	if (how != jagHiSampling) {
		jagSetHiSampling(how);
	}
	jagHiSnapshot = hiSnapshot;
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
		jagSaveCart = !optionIs(environ_cb, "arq_jag_save_cartridge", "disabled");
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
	uint8_t* text = NULL;
	FILE* const f = archiveFopen(path);
	if (f) {
		// (a sheet in an archive; one of 99 tracks is a few KB)
		enum { MOST = 1 << 20 };
		text = malloc(MOST);
		size = text ? fread(text, 1, MOST, f) : 0;
		fclose(f);
	} else {
		text = arqReadFile(path, &size);
	}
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

// Which session each track is in, from a CHD's own record: newer versions of MAME's chdman put a
// "SESSION:n" entry (tag CHSE) among the tracks' entries, before the first track of a session. False
// when it isn't a CHD or has no such entry before a track.
static bool chdSessions(const char* path, u8* session) {
	if (!arqHasExtension(path, "chd")) {
		return false;
	}
	chd_file* chd = NULL;
	if (chd_open(path, CHD_OPEN_READ, NULL, &chd) != CHDERR_NONE) {
		return false;
	}
	bool marked = false, found = false;
	unsigned now = 0;
	for (uint32_t i = 0; i < 1000; i++) {
		char text[256];
		uint32_t length = 0, tag = 0;
		uint8_t flags = 0;
		if (chd_get_metadata(chd, CHDMETATAG_WILDCARD, i, text, sizeof(text) - 1, &length, &tag, &flags) != CHDERR_NONE) {
			break;
		}
		text[length < sizeof(text) ? length : sizeof(text) - 1] = 0;
		unsigned n;
		if (tag == CHD_MAKE_TAG('C', 'H', 'S', 'E') && sscanf(text, "SESSION:%u", &n) == 1 && n >= 1 && n <= 99) {
			now = n - 1;
			marked = true;
		} else if ((tag == CDROM_TRACK_METADATA2_TAG || tag == CDROM_TRACK_METADATA_TAG) && sscanf(text, "TRACK:%u", &n) == 1 && n < 100) {
			session[n] = (u8) now;
			found |= marked;
		}
	}
	chd_close(chd);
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
	bool const known = cueSessions(path, sessionOf) || chdSessions(path, sessionOf);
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

// ---- Discs: an .m3u's, swapped with the lid open

// The game's path as the frontend gave it, and the disc image or list to open: that path, or the one in
// its archive ("Game.zip#Game.cue", or a file unpacked from it), which archive keeps open.
static char gamePath[4096], imagePath[8300];
static struct Archive* archive;
static struct Archive* listedArchive;  // the disc's, when an .m3u lists a .zip or .7z
static int discs, discIndex;
static bool lidOpen;
static char discError[512];  // why openDisc failed

// Whether path is an archive or names a file in one as frontends do ("Game.zip#Game.j64"): the archive's
// path in out, and the file's name returned (empty for the archive itself), NULL when it's neither.
static const char* inArchive(const char* path, char* out, size_t size) {
	for (const char* hash = strchr(path, '#'); hash; hash = strchr(hash + 1, '#')) {
		snprintf(out, size, "%.*s", (int) (hash - path), path);
		if (archiveIs(out)) {
			return hash + 1;
		}
	}
	snprintf(out, size, "%s", path);
	return archiveIs(path) ? path + strlen(path) : NULL;
}

// The index'th disc of an .m3u, beside it unless the list gives a whole path (a list saved with a
// byte order mark, spaces round a name or Windows' backslashes read as Arqulators' disc reader reads
// them). The image's own path is wanted, not only the disc: its sessions come from its cue sheet or CHD.
static bool m3uEntry(const char* list, int index, char* out, size_t size) {
	FILE* f = archiveFopen(list);
	if (!f) {
		f = fopen(list, "r");
	}
	if (!f) {
		return false;
	}
	char line[1024];
	int n = 0;
	bool found = false, first = true;
	while (!found && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		char* name = line;
		if (first && !strncmp(name, "\xEF\xBB\xBF", 3)) {
			name += 3;
		}
		first = false;
		while (*name == ' ' || *name == '\t') {
			name++;
		}
		size_t length = strlen(name);
		while (length && (name[length - 1] == ' ' || name[length - 1] == '\t')) {
			name[--length] = 0;
		}
		for (char* c = name; *c; c++) {
			*c = *c == '\\' ? '/' : *c;
		}
		if (!name[0] || name[0] == '#' || n++ != index) {
			continue;
		}
		char outer[4096];
		const char* const member = inArchive(list, outer, sizeof(outer));
		const char* const slash = strrchr(list, '/');
		if (member && !strchr(member, '/')) {
			// (a list at the top of an archive read in place)
			snprintf(out, size, "%s#%s", outer, name);
		} else if (name[0] == '/' || !slash) {
			snprintf(out, size, "%s", name);
		} else {
			snprintf(out, size, "%.*s/%s", (int) (slash - list), list, name);
		}
		found = true;
	}
	fclose(f);
	return found;
}

// An archive's disc made ready to read, the way the Archives option says; NULL with why in discError.
static struct Archive* openArchive(const char* path) {
	const char* const where = optionValue(environ_cb, "arq_jag_archives");
	enum ArchiveMode const how = !where || !strcmp(where, "In Place") ? ARCHIVE_IN_PLACE : !strcmp(where, "RAM, compressed") ? ARCHIVE_RAM_COMPRESSED
		: !strcmp(where, "Storage") ? ARCHIVE_STORAGE : ARCHIVE_RAM;
	const char* folder = NULL;
	if (how == ARCHIVE_STORAGE && !environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &folder)) {
		folder = NULL;
	}
	struct Archive* const opened = archiveOpen(path, how, folder, discError, sizeof(discError));
	if (opened) {
		char text[512];
		archiveDescribe(opened, text, sizeof(text));
		struct retro_message message = { text, 600 };
		environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
		if (log_cb) {
			log_cb(RETRO_LOG_INFO, "arqJAG: %s\n", text);
		}
	}
	return opened;
}

static void closeDisc(void) {
	if (disc) {
		discClose(disc);
		disc = NULL;
	}
	archiveClose(listedArchive);
	listedArchive = NULL;
}

static bool openDisc(int index) {
	char image[8300];
	snprintf(image, sizeof(image), "%s", imagePath);
	if (arqHasExtension(imagePath, "m3u") && !m3uEntry(imagePath, index, image, sizeof(image))) {
		snprintf(discError, sizeof(discError), "the list of discs couldn't be read");
		return false;
	}
	if (archiveIs(image)) {
		listedArchive = openArchive(image);
		if (!listedArchive) {
			return false;
		}
		snprintf(image, sizeof(image), "%s", archiveImage(listedArchive));
	}
	// (the other images Arqulators reads hold, or are read as, one session: docs/OPEN-QUESTIONS.md, 38)
	bool const sessions = arqHasExtension(image, "cue") || arqHasExtension(image, "chd");
	disc = sessions ? discOpen(image) : NULL;
	if (!disc) {
		snprintf(discError, sizeof(discError), sessions ? "the disc image couldn't be opened: it or one of its files is missing or damaged"
			: "a Jaguar CD opens from a .cue or .chd, or an .m3u or archive of them");
		closeDisc();
		return false;
	}
	readToc(image);
	return true;
}

static bool setEject(bool eject) {
	if (!loaded || !jag.cd.present) {
		return false;
	}
	if (eject == lidOpen) {
		return true;
	}
	lidOpen = eject;
	if (eject) {
		cdLid(true);
		closeDisc();
		memset(&jagCdToc, 0, sizeof(jagCdToc));
		gaps = 0;
	} else {
		// none, if it can't be read (or none was chosen)
		if (discIndex < discs && !openDisc(discIndex)) {
			arqLoadError(environ_cb, log_cb, "arqJAG", "%s", discError);
		}
		cdLid(false);
	}
	return true;
}

static bool getEject(void) {
	return lidOpen;
}

static unsigned getImageIndex(void) {
	return (unsigned) discIndex;
}

static bool setImageIndex(unsigned index) {
	// (one past the last: no disc)
	if (!lidOpen || index > (unsigned) discs) {
		return false;
	}
	discIndex = (int) index;
	return true;
}

static unsigned getNumImages(void) {
	return (unsigned) discs;
}

static bool replaceImage(unsigned index, const struct retro_game_info* info) {
	(void) index;
	(void) info;
	return false;
}

static bool addImage(void) {
	return false;
}

static bool getImagePath(unsigned index, char* path, size_t size) {
	if (index >= (unsigned) discs || !gamePath[0]) {
		return false;
	}
	if (!arqHasExtension(imagePath, "m3u")) {
		snprintf(path, size, "%s", gamePath);
		return true;
	}
	return m3uEntry(imagePath, (int) index, path, size);
}

static void giveDiscControl(retro_environment_t cb) {
	static struct retro_disk_control_ext_callback discControl = {
		setEject, getEject, getImageIndex, setImageIndex, getNumImages, replaceImage, addImage, NULL, getImagePath, NULL,
	};
	if (!cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &discControl)) {
		static struct retro_disk_control_callback plain = {
			setEject, getEject, getImageIndex, setImageIndex, getNumImages, replaceImage, addImage,
		};
		cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, &plain);
	}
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

// The left stick's job for each player, named for the frontend's remapping: a port set to the rotary
// controller turns it with the stick (or the mouse), and elsewhere it presses the D-pad if the option is on.
static bool leftStickDpad;
static int stickNames = -1;  // what the descriptors were last sent for

static bool rotaryPlayer(unsigned player) {
	return player < 2 && jagPort[player] == JAG_PORT_ROTARY;
}

static void readControllerOptions(void) {
	static const char* const portKeys[2] = { "arq_jag_port1", "arq_jag_port2" };
	for (int port = 0; port < 2; port++) {
		jagPort[port] = optionIs(environ_cb, portKeys[port], "teamtap")  ? JAG_PORT_TEAMTAP
			: optionIs(environ_cb, portKeys[port], "rotary") ? JAG_PORT_ROTARY
			: JAG_PORT_PAD;
	}
	leftStickDpad = !optionIs(environ_cb, "arq_jag_left_stick_dpad", "disabled");
}

static void describeInput(void) {
	int const names = leftStickDpad | rotaryPlayer(0) << 1 | rotaryPlayer(1) << 2;
	if (names == stickNames) {
		return;
	}
	stickNames = names;
#define D(port, id, text) { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_##id, text }
#define PAD(port) D(port, UP, "Up"), D(port, DOWN, "Down"), D(port, LEFT, "Left"), D(port, RIGHT, "Right"), D(port, B, "B"), \
	D(port, A, "A"), D(port, Y, "C"), D(port, START, "Pause"), D(port, SELECT, "Option"), D(port, L, "1"), D(port, X, "2"), \
	D(port, R, "3"), D(port, L2, "4"), D(port, R2, "6"), D(port, L3, "*"), D(port, R3, "#"), \
	{ port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "7 / 9" }, \
	{ port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "8 / 0" }
	static const struct retro_input_descriptor pads[] = { PAD(0), PAD(1), PAD(2), PAD(3), PAD(4), PAD(5), PAD(6), PAD(7) };
#undef D
#undef PAD
	enum { PADS = sizeof(pads) / sizeof(pads[0]) };
	static struct retro_input_descriptor all[PADS + 8 * 2 + 1];
	memset(all, 0, sizeof(all));
	memcpy(all, pads, sizeof(pads));
	struct retro_input_descriptor* next = all + PADS;
	for (unsigned player = 0; player < 8; player++) {
		if (rotaryPlayer(player)) {
			*next++ = (struct retro_input_descriptor) { player, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Rotary Controller" };
		} else if (leftStickDpad) {
			*next++ = (struct retro_input_descriptor) { player, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Left / Right" };
			*next++ = (struct retro_input_descriptor) { player, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Up / Down" };
		}
	}
	environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, all);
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

static bool isDisc(const char* path) {
	return arqHasExtension(path, "cue") || arqHasExtension(path, "chd") || arqHasExtension(path, "m3u");
}

// What a cartridge or program is called in an archive (or .bin, when no disc image is there too).
#define CARTRIDGES "j64|jag|rom|abs|cof|prg"

// The first file in an archive, by name, with one of the extensions ("j64|jag"): RetroArch's choice.
static bool archiveFirst(const char* path, const char* extensions, char* name, size_t size) {
	struct string_list* const list = file_archive_get_file_list(path, extensions);
	const char* first = NULL;
	for (size_t i = 0; list && i < list->size; i++) {
		if (!first || strcasecmp(list->elems[i].data, first) < 0) {
			first = list->elems[i].data;
		}
	}
	bool const found = first != NULL;
	if (found) {
		snprintf(name, size, "%s", first);
	}
	string_list_free(list);
	return found;
}

// A cartridge or program in an archive, with a patch beside the archive applied.
static uint8_t* readArchived(const char* path, const char* member, size_t* size) {
	char named[8300];
	snprintf(named, sizeof(named), "%s#%s", path, member);
	void* data = NULL;
	int64_t length = 0;
	if (!file_archive_compressed_read(named, &data, NULL, &length) || length <= 0) {
		free(data);
		return NULL;
	}
	// (a damaged .7z isn't read, but a damaged .zip is, as it comes)
	if (arqCrc32(data, (size_t) length) != file_archive_get_file_crc32(named)) {
		free(data);
		return NULL;
	}
	*size = (size_t) length;
	char patch[256];
	if (patchGame(named, &data, size, patch, sizeof(patch)) < 0) {
		arqLoadError(environ_cb, log_cb, "arqJAG", "the patch %s doesn't fit this game, which runs unpatched", patch);
	}
	return data;
}

// For the app's achievements (app/hooks.c): the cartridge the core took from an archive, read again.
uint8_t* arqJagArchived(const char* path, size_t* size) {
	char member[4096];
	return archiveIs(path) && (archiveFirst(path, CARTRIDGES, member, sizeof(member)) || archiveFirst(path, "bin", member, sizeof(member)))
		? readArchived(path, member, size) : NULL;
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
	uint8_t* data = NULL;
	discs = discIndex = 0;
	lidOpen = false;
	snprintf(gamePath, sizeof(gamePath), "%s", path);
	snprintf(imagePath, sizeof(imagePath), "%s", path);
	// An archive holds a cartridge or a disc. Its .bin is a cartridge only when no disc image is there too,
	// as a disc's tracks are .bin files beside its cue sheet.
	char packed[4096], member[4096];
	const char* const named = inArchive(path, packed, sizeof(packed));
	if (named && !game->data) {
		snprintf(member, sizeof(member), "%s", named);
		bool cartridge = *member ? !isDisc(member) : archiveFirst(packed, CARTRIDGES, member, sizeof(member));
		if (!cartridge) {
			archive = openArchive(packed);
			if (archive) {
				snprintf(imagePath, sizeof(imagePath), "%s", archiveImage(archive));
				// (a file the frontend named, where the archive's files are read by name)
				if (*named && (archiveMode(archive) == ARCHIVE_IN_PLACE || archiveMode(archive) == ARCHIVE_RAM_COMPRESSED)) {
					snprintf(imagePath, sizeof(imagePath), "%s", path);
				}
			} else if (*named || !(cartridge = archiveFirst(packed, "bin", member, sizeof(member)))) {
				arqLoadError(environ_cb, log_cb, "arqJAG", "%s", discError);
				return false;
			}
		}
		if (cartridge && !(data = readArchived(packed, member, &size))) {
			arqLoadError(environ_cb, log_cb, "arqJAG", "the game couldn't be read from its archive, which may be damaged");
			return false;
		}
	}
	if (archive || (!named && isDisc(path))) {
		// A disc: the CD unit, with its own ROM where a cartridge would be.
		data = arqSystemFile(environ_cb, "jagcd.rom", &size);
		if (!data) {
			arqLoadError(environ_cb, log_cb, "arqJAG", "a Jaguar CD disc needs the CD unit's ROM, jagcd.rom, in the system folder");
			retro_unload_game();
			return false;
		}
		discs = 1;
		if (arqHasExtension(imagePath, "m3u")) {
			char entry[8300];
			for (discs = 0; m3uEntry(imagePath, discs, entry, sizeof(entry)); discs++) {
			}
		}
		if (!openDisc(0)) {
			free(data);
			arqLoadError(environ_cb, log_cb, "arqJAG", "%s", discError);
			retro_unload_game();
			return false;
		}
		jagCdRead = readSector;
		jag.cd.present = 1;
	} else if (!data) {
		if (game->data && game->size) {
			data = malloc(game->size);
			size = game->size;
			if (data) {
				memcpy(data, game->data, size);
			}
		} else {
			data = arqReadFile(path, &size);
		}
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
	// The sound processor's wave table ROM: the core makes the tables from their formulas, and a copy in
	// the system folder is used in their place.
	size_t waveSize = 0;
	uint8_t* wave = arqSystemFile(environ_cb, "jagwave.rom", &waveSize);
	if (wave) {
		jagSetWaveRom(wave, waveSize);
		free(wave);
	}
	// The cartridge's EEPROM, blank (the frontend loads the game's save into it after this), and its size.
	const char* eeprom = optionValue(environ_cb, "arq_jag_eeprom");
	memset(jag.jerry.eeprom.data, 0xff, sizeof(jag.jerry.eeprom.data));
	jag.jerry.eeprom.dirty = 0;
	memset(jag.cd.eeprom.data, 0xff, sizeof(jag.cd.eeprom.data));
	memset(jag.saveCartFlash, 0xff, sizeof(jag.saveCartFlash));
	memset(discSave, 0xff, sizeof(discSave));
	discSaveIn = false;
	jagSaveCart = !optionIs(environ_cb, "arq_jag_save_cartridge", "disabled");
	jagSetEeprom(!eeprom ? 0 : !strcmp(eeprom, "2048") ? 10 : !strcmp(eeprom, "512") ? 8 : !strcmp(eeprom, "128") ? 6 : 0);
	const char* delay = optionValue(environ_cb, "arq_jag_link_delay");
	linkDelay = delay && atoi(delay) >= 1 && atoi(delay) <= 12 ? (u32) atoi(delay) : 2;
	if (optionIs(environ_cb, "arq_jag_link", "jaglink")) {
		environ_cb(RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE, (void*) &linkCallbacks);
		jagLinkTick = linkTick;
	}
	jagPower(pal, mode());
	loaded = true;
	readControllerOptions();
	stickNames = -1;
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
	retro_cheat_reset();
	jagCdRead = NULL;
	jag.cd.present = 0;
	closeDisc();
	archiveClose(archive);
	archive = NULL;
	jagSetBios(NULL);
	free(bootRom);
	bootRom = NULL;
	jagHiSnapshot = NULL;
	jagSetHiSampling(JAG_HI_NOW);
	workersStop();
}

unsigned retro_get_region(void) {
	return pal ? RETRO_REGION_PAL : RETRO_REGION_NTSC;
}

// ---- Cheats: Pro Action Replay codes, an address of 6 or 8 digits and a byte, word or long to hold there
// ("003D00:FFFF", "00003D00 00FF"), several of them with "+" between, written after every frame.

#define CHEATS_MOST 256

static struct Cheat {
	u32 address, value;
	unsigned index;
	u8 size;  // bytes
} cheats[CHEATS_MOST];
static unsigned cheatCount;

static int hexValue(char c) {
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static bool cheatParse(const char* code, size_t length, struct Cheat* cheat) {
	while (length && (*code == ' ' || *code == '\t')) {
		code++;
		length--;
	}
	u8 digits[16];
	// How many digits come before the first space, and before the last ':', '-' or '.'.
	unsigned count = 0, atSpace = 0, atMark = 0;
	for (size_t i = 0; i < length; i++) {
		int const value = hexValue(code[i]);
		if (value >= 0) {
			if (count == sizeof(digits)) {
				return false;
			}
			digits[count++] = (u8) value;
		} else if (code[i] == ' ' || code[i] == '\t') {
			atSpace = atSpace ? atSpace : count;
		} else if (code[i] == ':' || code[i] == '-' || code[i] == '.') {
			atMark = count;
		} else {
			return false;
		}
	}
	unsigned address;  // digits of it
	if (count == 8) {
		address = 6;
	} else if (count == 10) {
		// 6 and a word, or 8 and a byte: the separator says which.
		address = atSpace ? atSpace : atMark ? atMark : 6;
		if (address != 6 && address != 8) {
			return false;
		}
	} else if (count == 12 || count == 16) {
		address = 8;
	} else if (count == 14) {
		address = 6;
	} else {
		return false;
	}
	cheat->address = cheat->value = 0;
	for (unsigned i = 0; i < count; i++) {
		u32* const to = i < address ? &cheat->address : &cheat->value;
		*to = *to << 4 | digits[i];
	}
	cheat->size = (u8) ((count - address) / 2);
	return true;
}

static void cheatsApply(void) {
	for (unsigned i = 0; i < cheatCount; i++) {
		struct Cheat const* const c = &cheats[i];
		if (c->size == 1) {
			jagWrite8(c->address, (u8) c->value, WHO_M68K);
		} else if (c->size == 2) {
			jagWrite16(c->address, (u16) c->value, WHO_M68K);
		} else {
			jagWrite32(c->address, c->value, WHO_M68K);
		}
	}
}

void retro_cheat_reset(void) {
	cheatCount = 0;
}

void retro_cheat_set(unsigned index, bool enabled, const char* code) {
	unsigned kept = 0;
	for (unsigned i = 0; i < cheatCount; i++) {
		if (cheats[i].index != index) {
			cheats[kept++] = cheats[i];
		}
	}
	cheatCount = kept;
	while (enabled && code && *code) {
		size_t const length = strcspn(code, "+\r\n");
		if (cheatCount < CHEATS_MOST && cheatParse(code, length, &cheats[cheatCount])) {
			cheats[cheatCount++].index = index;
		}
		code += length + (code[length] != 0);
	}
}

// ---- Running

static u32 readPad(unsigned port, bool keypad, bool pro, bool stick) {
	static const struct { unsigned id; u32 bit; } buttons[] = {
		{ RETRO_DEVICE_ID_JOYPAD_UP, PAD_UP }, { RETRO_DEVICE_ID_JOYPAD_DOWN, PAD_DOWN }, { RETRO_DEVICE_ID_JOYPAD_LEFT, PAD_LEFT },
		{ RETRO_DEVICE_ID_JOYPAD_RIGHT, PAD_RIGHT }, { RETRO_DEVICE_ID_JOYPAD_A, PAD_A }, { RETRO_DEVICE_ID_JOYPAD_B, PAD_B },
		{ RETRO_DEVICE_ID_JOYPAD_Y, PAD_C }, { RETRO_DEVICE_ID_JOYPAD_START, PAD_PAUSE }, { RETRO_DEVICE_ID_JOYPAD_SELECT, PAD_OPTION },
		{ RETRO_DEVICE_ID_JOYPAD_L, PAD_1 }, { RETRO_DEVICE_ID_JOYPAD_X, PAD_2 }, { RETRO_DEVICE_ID_JOYPAD_R, PAD_3 },
		{ RETRO_DEVICE_ID_JOYPAD_L3, PAD_STAR }, { RETRO_DEVICE_ID_JOYPAD_R3, PAD_HASH },
	};
	u32 pad = 0;
	unsigned const directions = stick ? stickDpadHeld(input_state_cb, port) : 0;
	for (unsigned i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++) {
		if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, buttons[i].id) || (directions >> buttons[i].id & 1)) {
			pad |= buttons[i].bit;
		}
	}
	bool const l2 = input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2);
	bool const r2 = input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2);
	pad |= l2 && r2 ? PAD_5 : l2 ? PAD_4 : r2 ? PAD_6 : 0;
	if (pro) {
		// The Pro Controller's X, Y and Z are the keypad's 9, 8 and 7.
		u32 const was = pad;
		pad &= ~(u32) (PAD_1 | PAD_2 | PAD_3);
		pad |= (was & PAD_1 ? PAD_9 : 0) | (was & PAD_2 ? PAD_8 : 0) | (was & PAD_3 ? PAD_7 : 0);
	}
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

// How far the player has turned a rotary controller this frame, in quarter cycles of its phases: the
// mouse, two pixels a quarter cycle, and the left stick, up to four a frame.
static i32 rotaryTurn(unsigned port) {
	static i32 left[2];  // what is left of the mouse's movement
	left[port] += input_state_cb(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
	i32 turn = left[port] / 2;
	left[port] -= turn * 2;
	int const x = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
	turn += x / 8192;
	return turn;
}

// Puts the RISC processors on the CPU Emulation chosen, when it changed. Where there is no recompiler the
// block interpreter runs them in its place.
static void applyCpuCore(void) {
	enum { CORE_RECOMPILER, CORE_BLOCKS, CORE_INTERPRETER };
	static int core = CORE_RECOMPILER;
	int const now = optionIs(environ_cb, "arq_jag_cpu_core", "interpreter") ? CORE_INTERPRETER :
		optionIs(environ_cb, "arq_jag_cpu_core", "blocks") ? CORE_BLOCKS : CORE_RECOMPILER;
	if (now == core) {
		return;
	}
	core = now;
	gpuInterpret(now == CORE_INTERPRETER);
	dspInterpret(now == CORE_INTERPRETER);
	gpuPlain(now == CORE_BLOCKS);
	dspPlain(now == CORE_BLOCKS);
}

void retro_run(void) {
	bool updated = false;
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated) {
		optionsForget();
	}
	jagAddressErrors = optionIs(environ_cb, "arq_jag_address_errors", "enabled");
	applyCpuCore();
	int const now = mode();
	if (now != jag.mode) {
		// Code made for one mode's way of running isn't kept for another's.
		jag.mode = (u8) now;
		gpuFlush();
		dspFlush();
	}
	if (jag.cd.present && !discSaveIn) {
		// The disc's save file, which the frontend has loaded by the first frame.
		memcpy(jag.cd.eeprom.data, discSave, UNIT_SAVE);
		memcpy(jag.saveCartFlash, discSave + UNIT_SAVE, sizeof(jag.saveCartFlash));
		discSaveIn = true;
	}
	input_poll_cb();
	bool const keypad = !optionIs(environ_cb, "arq_jag_keypad", "disabled");
	bool const pro = optionIs(environ_cb, "arq_jag_pro", "enabled");
	readControllerOptions();
	describeInput();
	// Players 1 and 2 are the controllers plugged into the ports (or a Team Tap's first socket), players 3
	// to 5 the first port's Team Tap's other sockets and 6 to 8 the second's.
	static const u8 slotOf[8] = { 0, 4, 1, 2, 3, 5, 6, 7 };
	for (unsigned player = 0; player < 8; player++) {
		u32 const slot = slotOf[player];
		jagPads[slot] = slot % 4 == 0 || jagPort[slot / 4] == JAG_PORT_TEAMTAP ? readPad(player, keypad, pro, leftStickDpad && !rotaryPlayer(player)) : 0;
	}
	for (unsigned port = 0; port < 2; port++) {
		jagRotaryTurn[port] = jagPort[port] == JAG_PORT_ROTARY ? rotaryTurn(port) : 0;
	}
	bool const hi = optionIs(environ_cb, "arq_jag_resolution", "2x");
	jagSetHiRes(hi);
	hiSampling(hi);
	jagRunFrame();
	cheatsApply();
	if (jagVideoWidth != lastWidth || jagVideoHeight != lastHeight || jagHiRes != lastHi) {
		struct retro_game_geometry g;
		geometry(&g);
		environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &g);
		lastWidth = jagVideoWidth;
		lastHeight = jagVideoHeight;
		lastHi = jagHiRes;
	}
	if (jagHiRes) {
		video_cb(jagVideoHi, 2 * jagVideoWidth, 2 * jagVideoHeight, JAG_HI_WIDTH * sizeof(u32));
	} else {
		video_cb(jagVideo, jagVideoWidth, jagVideoHeight, JAG_VIDEO_WIDTH * sizeof(u32));
	}
	if (jagAudioCount) {
		audio_batch_cb(jagAudio, jagAudioCount);
	}
	discSaveOut(false);
}

// ---- States and saves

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
	if (!loaded || !jagStateLoad(data, size)) {
		return false;
	}
	discSaveOut(true);
	discSaveIn = true;  // the state's saves, not the file's
	return true;
}

// The cartridge's EEPROM is the game's save, and with a disc the CD unit's own save memory (the
// console's EEPROM lines reach no chip then: the unit's ROM never uses them) followed by the save
// cartridge's flash, kept in discSave (a save from before the cartridge, the unit's memory alone, loads
// as it was); the console's RAM is there for achievements.
void* retro_get_memory_data(unsigned id) {
	if (id == RETRO_MEMORY_SAVE_RAM) {
		return jag.cd.present ? (void*) discSave : (void*) jag.jerry.eeprom.data;
	}
	return id == RETRO_MEMORY_SYSTEM_RAM ? (void*) jag.ram : NULL;
}

size_t retro_get_memory_size(unsigned id) {
	if (id == RETRO_MEMORY_SAVE_RAM) {
		return jag.cd.present ? sizeof(discSave) : (size_t) jag.jerry.eeprom.words * 2;
	}
	return id == RETRO_MEMORY_SYSTEM_RAM ? JAG_RAM_SIZE : 0;
}
