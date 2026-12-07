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
//     -o dir         where to write them (.)
//     -a file        write the sound (16-bit stereo, 48000 Hz)
//     -k frame:pad   hold these buttons (a mask of PAD_ bits, hex) from this frame on
//     -t             a state saved and loaded back every 60 frames

#include "jag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

static void writeFrame(const char* dir, unsigned n) {
	char path[1024];
	snprintf(path, sizeof(path), "%s/frame-%05u.ppm", dir, n);
	FILE* f = fopen(path, "wb");
	if (!f) {
		return;
	}
	fprintf(f, "P6\n%u %u\n255\n", jagVideoWidth, jagVideoHeight);
	for (u32 y = 0; y < jagVideoHeight; y++) {
		for (u32 x = 0; x < jagVideoWidth; x++) {
			u32 const p = jagVideo[y * JAG_VIDEO_WIDTH + x];
			fputc((int) (p >> 16 & 0xff), f);
			fputc((int) (p >> 8 & 0xff), f);
			fputc((int) (p & 0xff), f);
		}
	}
	fclose(f);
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
	unsigned frames = 600, every = 0, padFrame = 0;
	u32 pad = 0;
	int mode = MODE_BALANCED;
	bool pal = false, states = false, list = false;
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
		} else if (!strcmp(argv[i], "-k") && i + 1 < argc) {
			sscanf(argv[++i], "%u:%x", &padFrame, &pad);
		} else {
			program = argv[i];
		}
	}
	if (!program) {
		fprintf(stderr, "usage: jagrun [-f frames] [-m exact|balanced|fast] [-p] [-b bios] [-s n] [-o dir] [-a file] [-k frame:pad] [-t] [-l] [-r file] [-e file] program\n");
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
	FILE* sound = audio ? fopen(audio, "wb") : NULL;
	void* state = states ? malloc(jagStateSize()) : NULL;
	u64 hash = 0xcbf29ce484222325ull;
	struct timespec begin, end;
	clock_gettime(CLOCK_MONOTONIC, &begin);
	for (unsigned n = 0; n < frames; n++) {
		jagPads[0] = n >= padFrame ? pad : 0;
		jagRunFrame();
		for (u32 y = 0; y < jagVideoHeight; y++) {
			hash = hashBytes(hash, jagVideo + y * JAG_VIDEO_WIDTH, jagVideoWidth * sizeof(u32));
		}
		hash = hashBytes(hash, jagAudio, jagAudioCount * 2 * sizeof(i16));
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
	printf("68000 pc %06x  gpu pc %06x %s  dsp pc %06x %s\n", jag.cpu.m68k.r.pc, jag.gpu.pc, jag.gpu.go ? "running" : "stopped", jag.dsp.pc,
		jag.dsp.go ? "running" : "stopped");
	if (list) {
		showList();
	}
	if (eeprom) {
		FILE* f = fopen(eeprom, "wb");
		if (f) {
			fwrite(jag.jerry.eeprom.data, 1, saveSize, f);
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
