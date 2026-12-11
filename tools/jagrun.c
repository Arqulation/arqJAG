/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// jagrun: runs a cartridge or program without a frontend, for checking the core. It prints a hash of
// every frame's picture and sound, so two runs (two modes, two hosts, the recompiler and the
// interpreter) can be compared, and can write frames as PPM images and the sound as raw samples.
//
//   jagrun [options] program
//     -f frames      how many to run (600)
//     -m mode        exact, balanced or fast (balanced)
//     -p             a PAL console
//     -b bios        a boot ROM to start with
//     -s n           write every nth frame as frame-NNNNN.ppm
//     -2             draw the 2x picture too (its frames frame-NNNNN-2x.ppm); the hash stays the
//                    console's picture and sound, and a second one is printed for the 2x picture
//     -G             with -2, sample the 2x picture on a GPU (a GL or GLES context of its own, with
//                    EGL), and hash and write the GPU's picture
//     -g             the same, but only the frames written are read back from the GPU (for timing)
//     -l threads     with -2, sample the 2x picture once it is done, on this many threads
//     -o dir         where to write them (.)
//     -a file        write the sound (16-bit stereo, 48000 Hz)
//     -k frame:pad[:slot[:last]]
//                    hold these buttons (a mask of PAD_ bits, hex) from this frame on, to the last
//                    frame if one is given, on jagPads[slot] (0); up to 16 of these
//     -T mask        Team Taps: 1 in the first port, 2 in the second, 3 in both
//     -R mask        rotary controllers, the same way
//     -w from:last:turn[:port]
//                    turn a rotary controller this many quarter cycles a frame (clockwise
//                    positive) over these frames; up to 16 of these
//     -t             a state saved and loaded back every 60 frames
//     -e file        the cartridge's EEPROM, read before and written after
//     -E bits        its address bits (6, 8 or 10; 0 chooses by the program), and print what it was
//     -L in:out[:n]  a link cable to another jagrun, through two named pipes (this one's out is the
//                    other's in); the two run in step, each slice's characters arriving n slices
//                    later (2)

#include "jag.h"
#include "workers.h"
#ifdef ARQ_JAG_GPU
#include "gfx-egl.h"
#include "higpu.h"
#endif

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static bool whole(int fd, void* data, size_t size, bool out) {
	u8* p = data;
	while (size) {
		ssize_t const done = out ? write(fd, p, size) : read(fd, p, size);
		if (done <= 0) {
			return false;
		}
		p += done;
		size -= (size_t) done;
	}
	return true;
}

static u32 linkDelay = 2, linkTicks;

// A slice's characters out to the other jagrun (a count, then each one's time and bits), and, once
// linkDelay slices have gone, the other's slice that many back in: its characters arrive in the next.
static bool exchange(int in, int out) {
	static u32 record[1 + 2 * JAG_LINK_MAX];
	record[0] = jagLinkSentCount;
	for (u32 i = 0; i < jagLinkSentCount; i++) {
		record[1 + 2 * i] = (u32) jagLinkSent[i].at;
		record[2 + 2 * i] = jagLinkSent[i].bits;
	}
	if (!whole(out, record, (1 + 2 * jagLinkSentCount) * sizeof(u32), true)) {
		return false;
	}
	if (++linkTicks < linkDelay) {
		return true;
	}
	if (!whole(in, record, sizeof(u32), false) || record[0] > JAG_LINK_MAX || !whole(in, record + 1, 2 * record[0] * sizeof(u32), false)) {
		return false;
	}
	static struct JagLinkChar chars[JAG_LINK_MAX];
	for (u32 i = 0; i < record[0]; i++) {
		chars[i].at = record[1 + 2 * i];
		chars[i].bits = (u16) record[2 + 2 * i];
	}
	jagLinkReceive(chars, record[0]);
	return true;
}

static int linkIn = -1, linkOut = -1;

static void linkTick(void) {
	if (!exchange(linkIn, linkOut)) {
		fprintf(stderr, "jagrun: the link broke\n");
		exit(1);
	}
}

static u8* readFile(const char* path, size_t* size) {
	FILE* f = fopen(path, "rb");
	if (!f) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long const length = ftell(f);
	fseek(f, 0, SEEK_SET);
	u8* data = malloc((size_t) length + 1);
	if (data && fread(data, 1, (size_t) length, f) != (size_t) length) {
		free(data);
		data = NULL;
	}
	fclose(f);
	*size = (size_t) length;
	return data;
}

// A running hash of the picture and the sound, eight bytes at a time so it doesn't weigh on the timing.
static u64 hashBytes(u64 h, const void* data, size_t size) {
	const u8* p = data;
	for (; size >= 8; size -= 8, p += 8) {
		u64 word;
		memcpy(&word, p, 8);
		h = (h ^ word) * 0x100000001b3ull;
		h ^= h >> 29;
	}
	for (size_t i = 0; i < size; i++) {
		h = (h ^ p[i]) * 0x100000001b3ull;
	}
	return h;
}

static void writePicture(const char* path, const u32* pixels, u32 width, u32 height, u32 pitch) {
	FILE* f = fopen(path, "wb");
	if (!f) {
		return;
	}
	fprintf(f, "P6\n%u %u\n255\n", width, height);
	for (u32 y = 0; y < height; y++) {
		for (u32 x = 0; x < width; x++) {
			u32 const p = pixels[y * pitch + x];
			fputc((int) (p >> 16 & 0xff), f);
			fputc((int) (p >> 8 & 0xff), f);
			fputc((int) (p & 0xff), f);
		}
	}
	fclose(f);
}

// -l: the threads the 2x picture is sampled on.
static int threads;

static void quartersPart(int i) {
	jagHiQuarters((u32) i, (u32) threads);
}

static void applyPart(int i) {
	jagHiApply((u32) i, (u32) threads);
}

static void sampleLater(void) {
	workersRun(quartersPart, threads);
	workersRun(applyPart, threads);
}

#ifdef ARQ_JAG_GPU
static struct HiGpu* gpu;

static void gpuSnapshot(void) {
	hiGpuSnapshot(gpu);
}
#endif

// The GPU's 2x picture, when it samples it (-G, -g), read back with its rows packed.
static u32* gpuPicture;

static double now(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double) t.tv_sec + (double) t.tv_nsec / 1e9;
}

static void writeFrame(const char* dir, unsigned n) {
	char path[1024];
	snprintf(path, sizeof(path), "%s/frame-%05u.ppm", dir, n);
	writePicture(path, jagVideo, jagVideoWidth, jagVideoHeight, JAG_VIDEO_WIDTH);
	if (jagHiRes) {
		snprintf(path, sizeof(path), "%s/frame-%05u-2x.ppm", dir, n);
		if (gpuPicture) {
			writePicture(path, gpuPicture, 2 * jagVideoWidth, 2 * jagVideoHeight, 2 * jagVideoWidth);
		} else {
			writePicture(path, jagVideoHi, 2 * jagVideoWidth, 2 * jagVideoHeight, JAG_HI_WIDTH);
		}
	}
}

static u64 phraseAt(u32 a) {
	return (u64) jagRead32(a, WHO_OP) << 32 | jagRead32(a + 4, WHO_OP);
}

// The display as the program has set it up: Tom's video registers, and the object list as the object
// processor would go down it with no branch taken.
static void showList(void) {
	static const struct { const char* name; int reg; } regs[] = {
		{ "VMODE", T_VMODE }, { "HP", T_HP }, { "HBB", T_HBB }, { "HBE", T_HBE }, { "HDB1", T_HDB1 }, { "HDB2", T_HDB2 }, { "HDE", T_HDE },
		{ "VP", T_VP }, { "VBB", T_VBB }, { "VBE", T_VBE }, { "VDB", T_VDB }, { "VDE", T_VDE }, { "VI", T_VI }, { "BG", T_BG },
		{ "BORD1", T_BORD1 }, { "BORD2", T_BORD2 }, { "INT1", T_INT1 },
	};
	for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
		printf("%s %04x%s", regs[i].name, jag.tom.reg[regs[i].reg], i % 9 == 8 ? "\n" : "  ");
	}
	printf("\nobject list at %06x\n", jag.tom.olp);
	u32 a = jag.tom.olp;
	for (int n = 0; n < 48; n++) {
		u64 const p0 = phraseAt(a);
		u32 const type = p0 & 7, ypos = p0 >> 3 & 0x7ff, link = (u32) (p0 >> 24 & 0x7ffff) << 3;
		printf("  %06x %016llx ", a, (unsigned long long) p0);
		if (type < 2) {
			u64 const p1 = phraseAt(a + 8);
			i32 x = p1 & 0xfff;
			printf("%s y %u height %u data %06x link %06x  x %d depth %u pitch %u dwidth %u iwidth %u index %u flags %x firstpix %u", type ? "scaled" : "bitmap",
				ypos, (u32) (p0 >> 14 & 0x3ff), (u32) (p0 >> 43) << 3, link, x >= 0x800 ? x - 0x1000 : x, (u32) (p1 >> 12 & 7), (u32) (p1 >> 15 & 7),
				(u32) (p1 >> 18 & 0x3ff), (u32) (p1 >> 28 & 0x3ff), (u32) (p1 >> 38 & 0x7f), (u32) (p1 >> 45 & 0xf), (u32) (p1 >> 49 & 0x3f));
			if (type) {
				u64 const p2 = phraseAt(a + 16);
				printf(" hscale %02x vscale %02x remainder %02x", (u32) (p2 & 0xff), (u32) (p2 >> 8 & 0xff), (u32) (p2 >> 16 & 0xff));
			}
			printf("\n");
			a = link;
		} else if (type == 2) {
			printf("gpu object\n");
			a += 8;
		} else if (type == 3) {
			printf("branch cc %u y %u to %06x\n", (u32) (p0 >> 14 & 7), ypos, link);
			a += 8;
		} else {
			printf("stop\n");
			break;
		}
	}
}

int main(int argc, char** argv) {
	unsigned frames = 600, every = 0, holds = 0;
	struct {
		unsigned from, last, slot;
		u32 pad;
	} hold[16];
	unsigned turns = 0;
	struct {
		unsigned from, last, port;
		int turn;
	} turn[16];
	int mode = MODE_BALANCED;
	bool pal = false, states = false, list = false, eeShow = false, hires = false;
	int gpuRead = 0;  // -G 2: every frame read back from the GPU; -g 1: only those written
	int eeBits = 0;
	const char* link = NULL;
	const char *bios = NULL, *dir = ".", *audio = NULL, *program = NULL, *ram = NULL, *eeprom = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-f") && i + 1 < argc) {
			frames = (unsigned) atoi(argv[++i]);
		} else if (!strcmp(argv[i], "-m") && i + 1 < argc) {
			const char* m = argv[++i];
			mode = !strcmp(m, "exact") ? MODE_EXACT : !strcmp(m, "fast") ? MODE_FAST : MODE_BALANCED;
		} else if (!strcmp(argv[i], "-p")) {
			pal = true;
		} else if (!strcmp(argv[i], "-t")) {
			states = true;
		} else if (!strcmp(argv[i], "-2")) {
			hires = true;
		} else if (!strcmp(argv[i], "-l") && i + 1 < argc) {
			threads = atoi(argv[++i]);
			threads = threads < 1 ? 1 : threads > 16 ? 16 : threads;
		} else if (!strcmp(argv[i], "-G") || !strcmp(argv[i], "-g")) {
			gpuRead = argv[i][1] == 'G' ? 2 : 1;
		} else if (!strcmp(argv[i], "-l")) {
			list = true;
		} else if (!strcmp(argv[i], "-b") && i + 1 < argc) {
			bios = argv[++i];
		} else if (!strcmp(argv[i], "-s") && i + 1 < argc) {
			every = (unsigned) atoi(argv[++i]);
		} else if (!strcmp(argv[i], "-o") && i + 1 < argc) {
			dir = argv[++i];
		} else if (!strcmp(argv[i], "-a") && i + 1 < argc) {
			audio = argv[++i];
		} else if (!strcmp(argv[i], "-r") && i + 1 < argc) {
			ram = argv[++i];
		} else if (!strcmp(argv[i], "-e") && i + 1 < argc) {
			eeprom = argv[++i];
		} else if (!strcmp(argv[i], "-L") && i + 1 < argc) {
			link = argv[++i];
		} else if (!strcmp(argv[i], "-E") && i + 1 < argc) {
			eeBits = atoi(argv[++i]);
			eeShow = true;
		} else if (!strcmp(argv[i], "-k") && i + 1 < argc) {
			if (holds < 16) {
				hold[holds].slot = 0;
				hold[holds].last = ~0u;
				if (sscanf(argv[++i], "%u:%x:%u:%u", &hold[holds].from, &hold[holds].pad, &hold[holds].slot, &hold[holds].last) >= 2 &&
					hold[holds].slot < 8) {
					holds++;
				}
			}
		} else if (!strcmp(argv[i], "-T") && i + 1 < argc) {
			int const mask = atoi(argv[++i]);
			for (int port = 0; port < 2; port++) {
				if (mask >> port & 1) {
					jagPort[port] = JAG_PORT_TEAMTAP;
				}
			}
		} else if (!strcmp(argv[i], "-R") && i + 1 < argc) {
			int const mask = atoi(argv[++i]);
			for (int port = 0; port < 2; port++) {
				if (mask >> port & 1) {
					jagPort[port] = JAG_PORT_ROTARY;
				}
			}
		} else if (!strcmp(argv[i], "-w") && i + 1 < argc) {
			if (turns < 16) {
				turn[turns].port = 0;
				if (sscanf(argv[++i], "%u:%u:%d:%u", &turn[turns].from, &turn[turns].last, &turn[turns].turn, &turn[turns].port) >= 3 &&
					turn[turns].port < 2) {
					turns++;
				}
			}
		} else {
			program = argv[i];
		}
	}
	if (!program) {
		fprintf(stderr, "usage: jagrun [-f frames] [-m exact|balanced|fast] [-p] [-2] [-b bios] [-s n] [-o dir] [-a file] [-k frame:pad[:slot[:last]]] [-T mask] [-R mask] [-w from:last:turn[:port]] [-t] [-l] [-r file] [-e file] [-E bits] [-L in:out[:n]] program\n");
		return 2;
	}
	size_t size, biosSize = 0;
	u8* data = readFile(program, &size);
	if (!data) {
		fprintf(stderr, "jagrun: can't read %s\n", program);
		return 1;
	}
	jagInit();
	if (bios) {
		u8* rom = readFile(bios, &biosSize);
		if (!rom || biosSize != JAG_BIOS_SIZE) {
			fprintf(stderr, "jagrun: %s isn't a boot ROM\n", bios);
			return 1;
		}
		jagSetBios(rom);
	}
	if (!jagLoad(data, size)) {
		fprintf(stderr, "jagrun: %s isn't something to run\n", program);
		return 1;
	}
	jagSetEeprom(eeBits);
	jagPower(pal, mode);
	// The cartridge's EEPROM, as a frontend keeps it: its words high byte first.
	size_t const saveSize = (size_t) jag.jerry.eeprom.words * 2;
	if (eeprom) {
		FILE* f = fopen(eeprom, "rb");
		if (f) {
			size_t const got = fread(jag.jerry.eeprom.data, 1, saveSize, f);
			(void) got;
			fclose(f);
		}
	}
	// The link's pipes, opened for both reading and writing so that neither side waits for the other
	// to open its end.
	if (link) {
		char in[1024];
		const char* colon = strchr(link, ':');
		if (!colon || (size_t) (colon - link) >= sizeof(in)) {
			fprintf(stderr, "jagrun: -L wants in:out\n");
			return 2;
		}
		memcpy(in, link, (size_t) (colon - link));
		in[colon - link] = 0;
		linkIn = open(in, O_RDWR);
		char out[1024];
		snprintf(out, sizeof(out), "%s", colon + 1);
		char* slices = strrchr(out, ':');
		if (slices && slices[1] >= '1' && slices[1] <= '9') {
			*slices = 0;
			linkDelay = (u32) atoi(slices + 1);
		}
		linkOut = open(out, O_RDWR);
		if (linkIn < 0 || linkOut < 0) {
			fprintf(stderr, "jagrun: can't open the link's pipes\n");
			return 1;
		}
		jagLinked = true;
		jagLinkTick = linkTick;
	}
	FILE* sound = audio ? fopen(audio, "wb") : NULL;
	void* state = states ? malloc(jagStateSize()) : NULL;
	u64 hash = 0xcbf29ce484222325ull, hash2 = 0xcbf29ce484222325ull;
	if (hires) {
		jagSetHiRes(true);
	}
	if (hires && threads) {
		jagSetHiSampling(JAG_HI_LATER);
		if (threads > 1) {
			workersStart(threads);
			jagHiSnapshot = sampleLater;
		}
	}
#ifdef ARQ_JAG_GPU
	if (hires && gpuRead) {
		char error[256] = "";
		struct GfxEgl* egl = gfxEglCreate(false, error, sizeof(error));
		GfxDevice* device = egl ? gfxEglDevice(egl, &(struct GfxGlOptions) { 0 }, error, sizeof(error)) : NULL;
		gpu = device ? hiGpuCreate(device, error, sizeof(error)) : NULL;
		if (!gpu || !hiGpuSamples(gpu)) {
			fprintf(stderr, "jagrun: no GPU to sample on: %s\n", gpu ? "it has no compute programs" : error);
			return 1;
		}
		printf("GPU: %s\n", gfxCaps(device)->renderer);
		jagSetHiSampling(JAG_HI_GPU);
		jagHiSnapshot = gpuSnapshot;
		gpuPicture = malloc((size_t) JAG_HI_WIDTH * JAG_HI_HEIGHT * sizeof(u32));
	}
#else
	if (gpuRead) {
		fprintf(stderr, "jagrun: built without the GPU\n");
		return 1;
	}
#endif
	struct timespec begin, end;
	double coreTime = 0, gpuTime = 0, waitTime = 0;
	u64 jobs = 0, lines = 0;
	clock_gettime(CLOCK_MONOTONIC, &begin);
	for (unsigned n = 0; n < frames; n++) {
		memset(jagPads, 0, sizeof(jagPads));
		for (unsigned h = 0; h < holds; h++) {
			if (n >= hold[h].from && n <= hold[h].last) {
				jagPads[hold[h].slot] |= hold[h].pad;
			}
		}
		jagRotaryTurn[0] = jagRotaryTurn[1] = 0;
		for (unsigned t = 0; t < turns; t++) {
			if (n >= turn[t].from && n <= turn[t].last) {
				jagRotaryTurn[turn[t].port] += turn[t].turn;
			}
		}
		double const t0 = now();
		jagRunFrame();
		coreTime += now() - t0;
		for (u32 y = 0; y < jagVideoHeight; y++) {
			hash = hashBytes(hash, jagVideo + y * JAG_VIDEO_WIDTH, jagVideoWidth * sizeof(u32));
		}
		hash = hashBytes(hash, jagAudio, jagAudioCount * 2 * sizeof(i16));
#ifdef ARQ_JAG_GPU
		if (gpu) {
			int const w = (int) (2 * jagVideoWidth), h = (int) (2 * jagVideoHeight);
			jobs += jagHiFrame()->jobCount;
			lines += jagHiFrame()->lineCount;
			double const t1 = now();
			GfxTexture* picture = hiGpuPicture(gpu, true, w, h);
			double const t2 = now();
			gpuTime += t2 - t1;
			bool const written = every && n % every == every - 1;
			if (picture && (gpuRead == 2 || written)) {
				if (!hiGpuRead(gpu, picture, w, h, gpuPicture)) {
					fprintf(stderr, "jagrun: the GPU's picture didn't come back\n");
					return 1;
				}
				hash2 = hashBytes(hash2, gpuPicture, (size_t) w * h * sizeof(u32));
			}
			// (a turn's stream is only used again after a flush)
			gfxFlush(hiGpuDevice(gpu));
			waitTime += now() - t2;
		} else
#endif
		if (jagHiRes) {
			for (u32 y = 0; y < 2 * jagVideoHeight; y++) {
				hash2 = hashBytes(hash2, jagVideoHi + y * JAG_HI_WIDTH, 2 * jagVideoWidth * sizeof(u32));
			}
		}
		if (sound) {
			fwrite(jagAudio, 2 * sizeof(i16), jagAudioCount, sound);
		}
		if (every && n % every == every - 1) {
			writeFrame(dir, n + 1);
		}
		if (state && n % 60 == 59) {
			jagStateSave(state);
			if (!jagStateLoad(state, jagStateSize())) {
				fprintf(stderr, "jagrun: the state didn't load\n");
				return 1;
			}
		}
	}
	clock_gettime(CLOCK_MONOTONIC, &end);
	double const seconds = (double) (end.tv_sec - begin.tv_sec) + (double) (end.tv_nsec - begin.tv_nsec) / 1e9;
	if (sound) {
		fclose(sound);
	}
	printf("%u frames %ux%u hash %016llx  %.2f s (%.1f frames a second)\n", frames, jagVideoWidth, jagVideoHeight, (unsigned long long) hash,
		seconds, frames / (seconds > 0 ? seconds : 1));
	if (jagHiRes) {
		printf("2x hash %016llx\n", (unsigned long long) hash2);
	}
#ifdef ARQ_JAG_GPU
	if (gpu) {
		printf("GPU: core %.2f s, sending %.2f s, flushing and reading %.2f s; %llu jobs and %llu lines a frame\n", coreTime, gpuTime, waitTime,
			(unsigned long long) (jobs / (frames ? frames : 1)), (unsigned long long) (lines / (frames ? frames : 1)));
	}
#endif
	printf("68000 pc %06x  gpu pc %06x %s  dsp pc %06x %s\n", jag.cpu.m68k.r.pc, jag.gpu.pc, jag.gpu.go ? "running" : "stopped", jag.dsp.pc,
		jag.dsp.go ? "running" : "stopped");
	if (list) {
		showList();
	}
	if (eeShow) {
		printf("program crc %08x  eeprom %u address bits%s\n", jagProgramCrc(), jag.jerry.eeprom.addressBits,
			jag.jerry.eeprom.guessed ? " (a guess)" : "");
	}
	if (eeprom) {
		FILE* f = fopen(eeprom, "wb");
		if (f) {
			fwrite(jag.jerry.eeprom.data, 1, (size_t) jag.jerry.eeprom.words * 2, f);
			fclose(f);
		}
	}
	if (ram) {
		FILE* f = fopen(ram, "wb");
		if (f) {
			fwrite(jag.ram, 1, sizeof(jag.ram), f);
			fclose(f);
		}
	}
	return 0;
}
