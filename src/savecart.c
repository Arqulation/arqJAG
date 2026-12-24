/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The CD unit's save cartridge (Atari's Memory Track), plugged into the unit's own slot: 128 KB of
// flash memory and the routines that keep files in it, which discs call (docs/OPEN-QUESTIONS.md, 44).
//
// Atari's "NV-RAM Cartridge Access Library" document gives what a disc sees: once the cartridge has
// started, the cookie '_NVM' is at 2400 and a dispatcher at 2404, which a disc calls with JSR, an
// opcode word and its parameters on the stack, and which answers in d0 (negative for an error). Its
// header file (nvm.h) gives how the flash is laid out, so a save file holds the flash as a cartridge's
// own does: 512-byte blocks, block 0 the allocation table, blocks 1 to 7 the directory, the rest data,
// every byte inverted (an erased chip, all FF, reads as an empty one).
//
// The cartridge's own ROM isn't used (no copy of it is built in): what it leaves in RAM is put there
// (saveCartInstall), a dispatcher that writes to the cartridge (to SAVE_CALL, past the flash) and
// returns, and that write carries out the call here, between the 68000's instructions as far as it
// can tell. The calls follow the document; where Atari's library source (published with the
// cartridge's) does otherwise, entry 44 says so.

#include "jag.h"

#include <string.h>

bool jagSaveCart = true;

#define S jag.cd.saveCart
#define F jag.saveCartFlash

enum {
	SAVE_CALL = 0x8ffffe,
	BLOCK = 512, BLOCKS = 256, FIRST_DATA = 8, DATA_BLOCKS = BLOCKS - FIRST_DATA,
	DIR_OFFSET = BLOCK, DIR_ENTRY = 18, DIR_ENTRIES = 7 * BLOCK / DIR_ENTRY,
	USED_OFFSET = 3,
	FAT_FREE = 0, FAT_END = 1, FAT_EMPTY = 2,
	APP_WORDS = 5, FILE_WORDS = 3, FILES = 3,
};

enum { ENOINIT = -1, ENOSPC = -2, EFILNF = -3, EINVFN = -4, ERANGE = -5, ENFILES = -6, EIHNDL = -7 };

// What the cartridge leaves in RAM when the unit's ROM has called it: the cookie at 2400 and at 2404
// the dispatcher, made here as
//   move.w #0,SAVE_CALL
//   rts
// The unit's ROM puts 12345678 at 2400 for the cartridge to see, reads the slot's header (the memory
// set-up at 800400, the flags at 800408) and has a sound processor program of its own check the
// header's signed block, as the console's boot ROM checks a cartridge; only one that passes is called.
// A header that passes is Atari's (signed, or the universal header), which isn't built in, so the ROM
// finds the slot empty, and what the cartridge would do is done when the ROM reads the flags.
void saveCartInstall(void) {
	static const u16 words[] = { 0x5f4e, 0x564d, 0x33fc, 0x0000, SAVE_CALL >> 16, SAVE_CALL & 0xffff, 0x4e75 };
	for (u32 i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
		ramWrite16(0x2400 + 2 * i, words[i]);
	}
}

// The flash's bytes as the routines see them (stored inverted).
static unsigned get(u32 n) {
	return (u8) ~F[n];
}

static void put(u32 n, unsigned v) {
	F[n] = (u8) ~v;
	S.dirty = 1;
}

// The 68000's memory, for the parameters.
static unsigned rd8(u32 a) {
	return jag.ram[a & (JAG_RAM_SIZE - 1)];
}

static u32 rd16(u32 a) {
	return (u32) rd8(a) << 8 | rd8(a + 1);
}

static u32 rd32(u32 a) {
	return rd16(a) << 16 | rd16(a + 2);
}

static void wr8(u32 a, unsigned v) {
	jag.ram[a & (JAG_RAM_SIZE - 1)] = (u8) v;
}

static void wr32(u32 a, u32 v) {
	for (int i = 0; i < 4; i++) {
		wr8(a + (u32) i, v >> (24 - 8 * i));
	}
}

// Names: three characters a word from 40 (A to Z, 0 to 9, : ' . and space), the first the most
// significant; lower case is taken as upper case, anything else as a space, and the name ends at its
// terminating zero, the rest spaces.
static const char charset[41] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:'. ";

static void pack(u32 name, u16* out, int words) {
	bool end = false;
	for (int w = 0; w < words; w++) {
		unsigned v = 0;
		for (int k = 0; k < 3; k++) {
			unsigned c = end ? 0 : rd8(name++), code = 39;
			end = end || c == 0;
			if (!end) {
				if (c >= 'a' && c <= 'z') {
					c -= 'a' - 'A';
				}
				const char* at = memchr(charset, (int) c, 39);
				code = at ? (unsigned) (at - charset) : 39;
			}
			v = v * 40 + code;
		}
		out[w] = (u16) v;
	}
}

// Unpacked as the cartridge gives a name back: every character, padding spaces too, then a zero.
static void unpack(const u16* in, int words, u32 to) {
	for (int w = 0; w < words; w++) {
		unsigned v = in[w];
		wr8(to++, (u8) charset[v / 1600 % 40]);
		wr8(to++, (u8) charset[v / 40 % 40]);
		wr8(to++, (u8) charset[v % 40]);
	}
	wr8(to, 0);
}

struct Entry {
	unsigned start, blocks;
	u16 app[APP_WORDS], file[FILE_WORDS];
};

static void readEntry(int n, struct Entry* e) {
	u32 const at = DIR_OFFSET + (u32) n * DIR_ENTRY;
	e->start = get(at);
	e->blocks = get(at + 1);
	for (int i = 0; i < APP_WORDS; i++) {
		e->app[i] = (u16) (get(at + 2 + 2 * i) << 8 | get(at + 3 + 2 * i));
	}
	for (int i = 0; i < FILE_WORDS; i++) {
		e->file[i] = (u16) (get(at + 12 + 2 * i) << 8 | get(at + 13 + 2 * i));
	}
}

static void writeEntry(int n, const struct Entry* e) {
	u32 const at = DIR_OFFSET + (u32) n * DIR_ENTRY;
	put(at, e->start);
	put(at + 1, e->blocks);
	for (int i = 0; i < APP_WORDS; i++) {
		put(at + 2 + 2 * i, e->app[i] >> 8);
		put(at + 3 + 2 * i, e->app[i] & 0xff);
	}
	for (int i = 0; i < FILE_WORDS; i++) {
		put(at + 12 + 2 * i, e->file[i] >> 8);
		put(at + 13 + 2 * i, e->file[i] & 0xff);
	}
}

static int find(const u16* app, const u16* file, struct Entry* e) {
	for (int n = 0; n < DIR_ENTRIES; n++) {
		readEntry(n, e);
		if (e->start && !memcmp(e->app, app, sizeof(e->app)) && !memcmp(e->file, file, sizeof(e->file))) {
			return n;
		}
	}
	return EFILNF;
}

// A file's blocks back to the free list. The count of used blocks stops it at worst.
static void freeChain(unsigned block) {
	if (block <= FAT_EMPTY) {
		return;
	}
	unsigned used = get(USED_OFFSET);
	while (used > 0) {
		unsigned const next = get(block);
		put(block, FAT_FREE);
		if (next == FAT_FREE) {
			break;
		}
		used--;
		if (next == FAT_END) {
			break;
		}
		block = next;
	}
	put(USED_OFFSET, used);
}

static int erase(const u16* app, const u16* file) {
	struct Entry e;
	int const n = find(app, file, &e);
	if (n < 0) {
		return n;
	}
	put(DIR_OFFSET + (u32) n * DIR_ENTRY, 0);
	put(DIR_OFFSET + (u32) n * DIR_ENTRY + 1, 0);
	freeChain(e.start);
	return 0;
}

// Blocks for a file, the first block's number, or the empty file's mark for none. The cartridge
// refuses a file that would leave no block free.
static int allocate(int blocks) {
	if (blocks == 0) {
		return FAT_EMPTY;
	}
	unsigned const used = get(USED_OFFSET) + (unsigned) blocks;
	if (used >= DATA_BLOCKS) {
		return ENOSPC;
	}
	put(USED_OFFSET, used);
	unsigned first = 0, last = 0;
	for (unsigned b = FIRST_DATA; blocks > 0 && b < BLOCKS; b++) {
		if (get(b) == FAT_FREE) {
			if (last) {
				put(last, b);
			} else {
				first = b;
			}
			last = b;
			blocks--;
		}
	}
	if (blocks) {
		return ERANGE;
	}
	put(last, FAT_END);
	return (int) first;
}

// Where byte offset of a file starting at block start is in the flash, or ERANGE past its blocks.
static i32 where(unsigned start, i32 offset) {
	if (offset < 0) {
		return ERANGE;
	}
	unsigned block = start;
	for (;;) {
		if (block == FAT_FREE || block == FAT_END || block == FAT_EMPTY) {
			return ERANGE;
		}
		if (offset < BLOCK) {
			return (i32) block * BLOCK + offset;
		}
		block = get(block);
		offset -= BLOCK;
	}
}

static i32 openOrCreate(bool create, u32 name, i32 size) {
	int h = 0;
	while (h < FILES && S.file[h].start) {
		h++;
	}
	if (h == FILES) {
		return ENFILES;
	}
	u16 file[FILE_WORDS];
	pack(name, file, FILE_WORDS);
	struct Entry e;
	if (!create) {
		if (find(S.app, file, &e) < 0) {
			return EFILNF;
		}
	} else {
		erase(S.app, file);
		int n = 0;
		while (n < DIR_ENTRIES && (readEntry(n, &e), e.start)) {
			n++;
		}
		if (n == DIR_ENTRIES) {
			return ENOSPC;
		}
		if (size >= DATA_BLOCKS * BLOCK) {
			return ENOSPC;
		}
		int const blocks = size <= 0 ? 0 : (int) ((size + BLOCK - 1) / BLOCK);
		int const start = allocate(blocks);
		if (start <= 0) {
			return ENOSPC;
		}
		e.start = (unsigned) start;
		e.blocks = (unsigned) blocks;
		memcpy(e.app, S.app, sizeof(e.app));
		memcpy(e.file, file, sizeof(e.file));
		writeEntry(n, &e);
	}
	S.file[h].start = (u8) e.start;
	S.file[h].offset = 0;
	return h;
}

static bool badHandle(i32 h) {
	return h < 0 || h >= FILES || !S.file[h].start;
}

static i32 readWrite(bool write, i32 h, u32 buffer, i32 count) {
	if (badHandle(h)) {
		return EIHNDL;
	}
	i32 done = 0, offset = (i32) S.file[h].offset;
	while (done < count) {
		i32 const at = where(S.file[h].start, offset);
		if (at < 0) {
			break;
		}
		// The rest of this block at once.
		i32 n = BLOCK - offset % BLOCK;
		n = n < count - done ? n : count - done;
		for (i32 i = 0; i < n; i++) {
			if (write) {
				put((u32) (at + i), rd8(buffer + (u32) (done + i)));
			} else {
				wr8(buffer + (u32) (done + i), get((u32) (at + i)));
			}
		}
		done += n;
		offset += n;
	}
	S.file[h].offset = (u32) offset;
	return done;
}

static i32 search(u32 info) {
	struct Entry e;
	while (S.searchAt < DIR_ENTRIES) {
		readEntry(S.searchAt++, &e);
		if (e.start && (!S.searchOwn || !memcmp(e.app, S.app, sizeof(e.app)))) {
			wr32(info, e.blocks * BLOCK);
			unpack(e.app, APP_WORDS, info + 4);
			unpack(e.file, FILE_WORDS, info + 20);
			return 0;
		}
	}
	return EFILNF;
}

static i32 call(u32 sp) {
	unsigned const op = rd16(sp + 4);
	u32 const p = sp + 6;
	if (op == 0) {
		pack(rd32(p), S.app, APP_WORDS);
		S.ready = rd32(p + 4) != 0;
		memset(S.file, 0, sizeof(S.file));
		return 0;
	}
	if (!S.ready) {
		return ENOINIT;
	}
	switch (op) {
	case 1: return openOrCreate(true, rd32(p), (i32) rd32(p + 4));
	case 2: return openOrCreate(false, rd32(p), 0);
	case 3: {
		i32 const h = (i16) rd16(p);
		if (badHandle(h)) {
			return EIHNDL;
		}
		S.file[h].start = 0;
		return 0;
	}
	case 4: {
		u16 app[APP_WORDS], file[FILE_WORDS];
		u32 const a = rd32(p);
		if (a) {
			pack(a, app, APP_WORDS);
		} else {
			memcpy(app, S.app, sizeof(app));
		}
		pack(rd32(p + 4), file, FILE_WORDS);
		return erase(app, file);
	}
	case 5: case 6: return readWrite(op == 6, (i16) rd16(p), rd32(p + 2), (i32) rd32(p + 6));
	case 7: {
		u32 const flag = rd32(p + 4);
		if (flag > 1) {
			return EINVFN;
		}
		S.searchOwn = (u8) flag;
		S.searchAt = 0;
		return search(rd32(p));
	}
	case 8: return search(rd32(p));
	case 9: {
		i32 const h = (i16) rd16(p);
		if (badHandle(h)) {
			return EIHNDL;
		}
		i32 offset = (i32) rd32(p + 2);
		if (rd16(p + 6) == 1) {
			offset += (i32) S.file[h].offset;
		}
		if (where(S.file[h].start, offset) < 0) {
			return ERANGE;
		}
		S.file[h].offset = (u32) offset;
		return offset;
	}
	case 10:
		wr32(rd32(p), DATA_BLOCKS * BLOCK);
		wr32(rd32(p + 4), (DATA_BLOCKS - get(USED_OFFSET)) * BLOCK);
		return 0;
	default: return EINVFN;
	}
}

void saveCartWrite16(u32 a) {
	if (a == SAVE_CALL) {
		jag.cpu.m68k.r.d[0] = (u32) call(jag.cpu.m68k.r.a[7]);
	}
}
