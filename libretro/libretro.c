/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arqJAG as a libretro core: cartridges, programs for RAM and Jaguar CD discs.

#include "jag.h"
#include "disc.h"
#include "files.h"
#include "libretro.h"
#include "options.h"
#include "workers.h"
#include <libchdr/chd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef ARQ_JAG_GPU
#include "gfx-gl.h"
#include "gfx-vulkan.h"
#include "higpu.h"
#endif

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
static bool lastHi;

// The options in Arqulators' layout (docs/OPTIONS.md there): the sections in its order, and the
// definitions in the order of their sections. Keys and value strings never change.
static struct retro_core_option_v2_category optionCategories[] = {
	{ "system", "System", "The machine: how it is emulated, its TV standard and its boot ROM." },
	{ "video", "Video", "The picture." },
	{ "input", "Input", "The controllers." },
	{ "link", "Link", "Two consoles linked by a cable." },
	{ "media", "Media and Saves", "The cartridge's save chip." },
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
	{ "arq_jag_resolution", "Resolution", NULL,
		"How many times the console's resolution the picture is drawn at. At 2x textured walls, floors and "
		"other surfaces a game draws from a picture it walks in fractions, and objects drawn smaller than they "
		"are, show detail the console's picture leaves out; everything else is as the console draws it, "
		"enlarged. The game runs as it does at 1x.",
		NULL, "video", { { "1x", NULL }, { "2x", NULL }, { NULL, NULL } }, "1x" },
	{ "arq_jag_hi_sampling", "2x Sampling", NULL,
		"Where the 2x picture's textured surfaces are sampled. CPU shares the work among the CPU's other cores, "
		"the fastest on most devices. GPU does it on the GPU, with whatever the frontend draws with (Vulkan or "
		"OpenGL), and shows the picture from there; only a strong GPU is faster. Applies when a game next starts.",
		NULL, "video", { { "cpu", "CPU" }, { "gpu", "GPU" }, { NULL, NULL } }, "cpu" },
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
	{ "arq_jag_eeprom", "Save Chip", NULL,
		"The size of the cartridge's EEPROM, where its saves are kept. Atari's cartridges have 128 bytes and a "
		"few later ones more. Auto knows those, and makes the chip bigger for any other game that asks for more "
		"the first time it saves; choose the size here to keep that game's saves from one session to the next. "
		"Applies when a game is loaded.",
		NULL, "media", { { "auto", "Auto" }, { "128", "128 bytes" }, { "512", "512 bytes" }, { "2048", "2 KB" }, { NULL, NULL } }, "auto" },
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

// ---- The 2x picture's sampling, once the picture is done (jagHiSampling): on the GPU if it was chosen
// and can, else on threads, as many as there are cores for, up to four.

enum { HI_THREADS = 4 };

static void quartersPart(int i) {
	jagHiQuarters((u32) i, HI_THREADS);
}

static void applyPart(int i) {
	jagHiApply((u32) i, HI_THREADS);
}

static bool gpuSamples(void);
static void gpuSnapshot(void);

static void hiSnapshot(void) {
	if (jagHiSampling == JAG_HI_GPU) {
		gpuSnapshot();
	} else {
		workersRun(quartersPart, HI_THREADS);
		workersRun(applyPart, HI_THREADS);
	}
}

static void hiSampling(bool hi) {
	u32 const how = !hi ? JAG_HI_NOW : gpuSamples() ? JAG_HI_GPU : JAG_HI_LATER;
	if (how == JAG_HI_LATER && workersAsked() != HI_THREADS) {
		workersStart(HI_THREADS);
	}
	if (how != jagHiSampling) {
		jagSetHiSampling(how);
	}
	jagHiSnapshot = hiSnapshot;
}

// ---- The GPU: Arqulators' gfx on the frontend's Vulkan device or OpenGL context (src/higpu). The
// picture is drawn straight into the frontend's, and at 2x the textured surfaces are sampled there.

#ifdef ARQ_JAG_GPU
static struct retro_hw_render_callback hw;
static const struct retro_hw_render_interface_vulkan* vulkan;
static GfxDevice* device;
static struct HiGpu* gpu;
// Compiled programs (GL program binaries, Vulkan pipelines) are kept in system/arqJAG/cache.
static char cacheDir[4096];

static void gfxSaid(void* user, const char* message) {
	(void) user;
	if (log_cb) {
		log_cb(RETRO_LOG_WARN, "arqJAG: gfx: %s\n", message);
	}
}

static void* glProc(const char* name) {
	return (void*) hw.get_proc_address(name);
}

static void gpuStop(void) {
	if (jagHiSampling == JAG_HI_GPU) {
		jagSetHiSampling(JAG_HI_NOW);
	}
	hiGpuDestroy(gpu);
	gpu = NULL;
	if (device) {
		gfxDestroy(device);
	}
	device = NULL;
}

// The GPU on the device the frontend's context gave, or why there's none (the CPU's picture is shown then).
static void gpuStart(GfxDevice* made, const char* error) {
	char why[256] = "";
	device = made;
	gpu = made ? hiGpuCreate(made, why, sizeof(why)) : NULL;
	if (!gpu) {
		if (log_cb) {
			log_cb(RETRO_LOG_ERROR, "arqJAG: no GPU: %s; the CPU draws\n", made ? why : error);
		}
		if (made) {
			gfxDestroy(made);
		}
		device = NULL;
		return;
	}
	if (log_cb) {
		log_cb(RETRO_LOG_INFO, "arqJAG: the picture on %s%s\n", gfxCaps(made)->renderer,
			hiGpuSamples(gpu) ? ", the 2x picture sampled there" : "; it has no compute programs, so the CPU samples the 2x picture");
	}
}

static void glReset(void) {
	char error[256] = "";
	gpuStop();
	const struct GfxGlOptions options = { .getProcAddress = glProc, .log = gfxSaid, .cacheDirectory = cacheDir[0] ? cacheDir : NULL };
	gpuStart(gfxGlCreate(&options, error, sizeof(error)), error);
}

static void vulkanReset(void) {
	char error[256] = "the frontend's Vulkan interface is missing or of another version";
	gpuStop();
	vulkan = NULL;
	if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void*) &vulkan) || !vulkan ||
	    vulkan->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN || vulkan->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION) {
		vulkan = NULL;
		gpuStart(NULL, error);
		return;
	}
	const struct GfxVkOptions options = { .log = gfxSaid, .cacheDirectory = cacheDir[0] ? cacheDir : NULL };
	gpuStart(gfxVkCreateLibretro(vulkan, &options, error, sizeof(error)), error);
}

static void contextDestroy(void) {
	gpuStop();
	vulkan = NULL;
}

static void cacheFolder(void) {
	const char* system = NULL;
	cacheDir[0] = 0;
	if (environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system) && system) {
		snprintf(cacheDir, sizeof(cacheDir), "%s/arqJAG", system);
		mkdir(cacheDir, 0755);
		snprintf(cacheDir, sizeof(cacheDir), "%s/arqJAG/cache", system);
		mkdir(cacheDir, 0755);
	}
}

// A context like the frontend's: GLES 3, or a 3.3 core profile (the sampling needs GLES 3.1 or GL 4.3,
// which drivers give for these where they have it).
static bool askContext(void) {
	unsigned preferred = RETRO_HW_CONTEXT_NONE;
	environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
	bool const core = preferred == RETRO_HW_CONTEXT_OPENGL_CORE || preferred == RETRO_HW_CONTEXT_OPENGL;
	hw = (struct retro_hw_render_callback) { 0 };
	hw.context_type = core ? RETRO_HW_CONTEXT_OPENGL_CORE : RETRO_HW_CONTEXT_OPENGLES3;
	hw.version_major = 3;
	hw.version_minor = core ? 3 : 0;
	hw.context_reset = glReset;
	hw.context_destroy = contextDestroy;
	hw.bottom_left_origin = true;
	if (environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
		return true;
	}
	hw.context_type = core ? RETRO_HW_CONTEXT_OPENGLES3 : RETRO_HW_CONTEXT_OPENGL_CORE;
	hw.version_minor = core ? 0 : 3;
	if (environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
		return true;
	}
	hw.context_type = RETRO_HW_CONTEXT_NONE;
	return false;
}

// The frontend's Vulkan device. Where the frontend lets the core have a say in making it, gfx asks for
// what it draws better with.
static bool askVulkan(void) {
	hw = (struct retro_hw_render_callback) { 0 };
	hw.context_type = RETRO_HW_CONTEXT_VULKAN;
	hw.version_major = VK_API_VERSION_1_0;
	hw.context_reset = vulkanReset;
	hw.context_destroy = contextDestroy;
	if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
		hw.context_type = RETRO_HW_CONTEXT_NONE;
		return false;
	}
	struct retro_hw_render_context_negotiation_interface support = { RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN, 0 };
	if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &support) && support.interface_version >= 2) {
		static const VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "arqJAG", 1, "arqJAG", 1, VK_API_VERSION_1_1 };
		environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, (void*) gfxVkNegotiation(&app));
	}
	return true;
}

// With the 2x picture sampled on the GPU, the frontend's own kind of context: OpenGL unless it draws with
// Vulkan.
static void askRenderer(void) {
	hw.context_type = RETRO_HW_CONTEXT_NONE;
	if (!optionIs(environ_cb, "arq_jag_hi_sampling", "gpu")) {
		return;
	}
	cacheFolder();
	unsigned preferred = RETRO_HW_CONTEXT_NONE;
	environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
	bool const wantVulkan = preferred == RETRO_HW_CONTEXT_VULKAN;
	if (!(wantVulkan && askVulkan()) && !askContext() && log_cb) {
		log_cb(RETRO_LOG_WARN, "arqJAG: the frontend gives no GPU context; the CPU draws\n");
	}
}

// The field's picture shown through the GPU: false if there's none (or it failed), and the CPU's is sent.
static bool gpuShow(bool hi) {
	if (!gpu) {
		return false;
	}
	int const w = (int) (hi ? 2 * jagVideoWidth : jagVideoWidth), h = (int) (hi ? 2 * jagVideoHeight : jagVideoHeight);
	GfxTexture* picture = hiGpuPicture(gpu, hi, w, h);
	if (!picture) {
		return false;
	}
	bool const vk = hw.context_type == RETRO_HW_CONTEXT_VULKAN;
	GfxTexture* target = vk ? gfxVkPicture(device, w, h, GFX_FORMAT_RGBA8) : gfxGlScreen(device, (unsigned) hw.get_current_framebuffer(), w, h);
	if (!target) {
		return false;
	}
	hiGpuShow(gpu, picture, target, w, h);
	if (vk) {
		gfxVkShow(device, target);
	} else {
		gfxGlPresent(device);
	}
	video_cb(RETRO_HW_FRAME_BUFFER_VALID, (unsigned) w, (unsigned) h, 0);
	return true;
}

static bool gpuSamples(void) {
	return hiGpuSamples(gpu);
}

static void gpuSnapshot(void) {
	hiGpuSnapshot(gpu);
}
#else
static void askRenderer(void) {
}

static bool gpuShow(bool hi) {
	(void) hi;
	return false;
}

static bool gpuSamples(void) {
	return false;
}

static void gpuSnapshot(void) {
}
#endif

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
	static const struct retro_input_descriptor pads[] = {
		PAD(0), PAD(1), PAD(2), PAD(3), PAD(4), PAD(5), PAD(6), PAD(7),
		// A port set to the rotary controller turns it with the left stick (or the mouse).
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Rotary Controller" },
		{ 1, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Rotary Controller" },
		{ 0, 0, 0, 0, NULL },
	};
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
	askRenderer();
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
	// The cartridge's EEPROM, blank (the frontend loads the game's save into it after this), and its size.
	const char* eeprom = optionValue(environ_cb, "arq_jag_eeprom");
	memset(jag.jerry.eeprom.data, 0xff, sizeof(jag.jerry.eeprom.data));
	jag.jerry.eeprom.dirty = 0;
	jagSetEeprom(!eeprom ? 0 : !strcmp(eeprom, "2048") ? 10 : !strcmp(eeprom, "512") ? 8 : !strcmp(eeprom, "128") ? 6 : 0);
	const char* delay = optionValue(environ_cb, "arq_jag_link_delay");
	linkDelay = delay && atoi(delay) >= 1 && atoi(delay) <= 12 ? (u32) atoi(delay) : 2;
	if (optionIs(environ_cb, "arq_jag_link", "jaglink")) {
		environ_cb(RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE, (void*) &linkCallbacks);
		jagLinkTick = linkTick;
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
	jagHiSnapshot = NULL;
	jagSetHiSampling(JAG_HI_NOW);
	workersStop();
}

unsigned retro_get_region(void) {
	return pal ? RETRO_REGION_PAL : RETRO_REGION_NTSC;
}

// ---- Running

static u32 readPad(unsigned port, bool keypad, bool pro) {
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
	bool const pro = optionIs(environ_cb, "arq_jag_pro", "enabled");
	static const char* const portKeys[2] = { "arq_jag_port1", "arq_jag_port2" };
	for (int port = 0; port < 2; port++) {
		jagPort[port] = optionIs(environ_cb, portKeys[port], "teamtap")  ? JAG_PORT_TEAMTAP
			: optionIs(environ_cb, portKeys[port], "rotary") ? JAG_PORT_ROTARY
			: JAG_PORT_PAD;
	}
	// Players 1 and 2 are the controllers plugged into the ports (or a Team Tap's first socket), players 3
	// to 5 the first port's Team Tap's other sockets and 6 to 8 the second's.
	static const u8 slotOf[8] = { 0, 4, 1, 2, 3, 5, 6, 7 };
	for (unsigned player = 0; player < 8; player++) {
		u32 const slot = slotOf[player];
		jagPads[slot] = slot % 4 == 0 || jagPort[slot / 4] == JAG_PORT_TEAMTAP ? readPad(player, keypad, pro) : 0;
	}
	for (unsigned port = 0; port < 2; port++) {
		jagRotaryTurn[port] = jagPort[port] == JAG_PORT_ROTARY ? rotaryTurn(port) : 0;
	}
	bool const hi = optionIs(environ_cb, "arq_jag_resolution", "2x");
	jagSetHiRes(hi);
	hiSampling(hi);
	jagRunFrame();
	if (jagVideoWidth != lastWidth || jagVideoHeight != lastHeight || jagHiRes != lastHi) {
		struct retro_game_geometry g;
		geometry(&g);
		environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &g);
		lastWidth = jagVideoWidth;
		lastHeight = jagVideoHeight;
		lastHi = jagHiRes;
	}
	if (!gpuShow(jagHiRes)) {
		if (jagHiRes) {
			video_cb(jagVideoHi, 2 * jagVideoWidth, 2 * jagVideoHeight, JAG_HI_WIDTH * sizeof(u32));
		} else {
			video_cb(jagVideo, jagVideoWidth, jagVideoHeight, JAG_VIDEO_WIDTH * sizeof(u32));
		}
	}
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
