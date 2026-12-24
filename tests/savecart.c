/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// savecart: the CD unit's save cartridge's eleven calls, made as a disc makes them (a JSR to 2404 with
// an opcode and its parameters on the stack), against what Atari's document says each returns.

#include "jag.h"

#include <stdio.h>
#include <string.h>

enum { STACK = 0x10000, ARGS = 0x20000, BUF = 0x30000, WORK = 0x40000 };
enum { ENOINIT = -1, ENOSPC = -2, EFILNF = -3, EINVFN = -4, ERANGE = -5, ENFILES = -6, EIHNDL = -7 };

static int failures;
static u32 sp, strings;

static void push16(u16 v) {
	sp -= 2;
	ramWrite16(sp, v);
}

static void push32(u32 v) {
	sp -= 4;
	ramWrite32(sp, v);
}

static u32 str(const char* s) {
	u32 const at = strings;
	for (size_t i = 0; i <= strlen(s); i++) {
		jag.ram[strings++] = (u8) s[i];
	}
	strings = (strings + 1) & ~1u;
	return at;
}

// The call, with its parameters pushed last first by the caller, then the opcode and a return address.
static i32 call(u16 op) {
	push16(op);
	push32(0x1234);  // the return address the JSR leaves
	jag.cpu.m68k.r.a[7] = sp;
	saveCartWrite16(0x8ffffe);
	return (i32) jag.cpu.m68k.r.d[0];
}

static void expect(const char* what, i32 got, i32 want) {
	if (got != want) {
		printf("FAIL %s: %d, not %d\n", what, got, want);
		failures++;
	}
}

static i32 nv_init(const char* app) {
	sp = STACK;
	push32(WORK);
	push32(str(app));
	return call(0);
}

static i32 nv_create(const char* name, i32 size) {
	sp = STACK;
	push32((u32) size);
	push32(str(name));
	return call(1);
}

static i32 nv_open(const char* name) {
	sp = STACK;
	push32(str(name));
	return call(2);
}

static i32 nv_close(i32 h) {
	sp = STACK;
	push16((u16) h);
	return call(3);
}

static i32 nv_erase(const char* app, const char* name) {
	sp = STACK;
	push32(str(name));
	push32(app ? str(app) : 0);
	return call(4);
}

static i32 rw(u16 op, i32 h, u32 buf, i32 count) {
	sp = STACK;
	push32((u32) count);
	push32(buf);
	push16((u16) h);
	return call(op);
}

static i32 nv_search(bool first, u32 flag) {
	sp = STACK;
	if (first) {
		push32(flag);
	}
	push32(BUF);
	return call(first ? 7 : 8);
}

static i32 nv_seek(i32 h, i32 offset, u16 flag) {
	sp = STACK;
	push16(flag);
	push32((u32) offset);
	push16((u16) h);
	return call(9);
}

static void nv_inquire(i32* total, i32* free) {
	sp = STACK;
	push32(ARGS + 4);
	push32(ARGS);
	expect("inquire", call(10), 0);
	*total = (i32) ramRead32(ARGS);
	*free = (i32) ramRead32(ARGS + 4);
}

int main(void) {
	strings = ARGS + 0x100;
	jagSaveCart = true;
	jag.cd.present = 1;
	memset(jag.saveCartFlash, 0xff, sizeof(jag.saveCartFlash));  // an erased chip

	expect("open before initialize", nv_open("SAVE"), ENOINIT);
	expect("initialize", nv_init("ARQ TEST"), 0);
	expect("open a file not there", nv_open("SAVE"), EFILNF);
	i32 total, free;
	nv_inquire(&total, &free);
	expect("total", total, 248 * 512);
	expect("free, empty", free, 248 * 512);

	// A file of 1000 bytes takes two blocks.
	i32 const h = nv_create("SAVE", 1000);
	expect("create", h, 0);
	nv_inquire(&total, &free);
	expect("free after 1000 bytes", free, 246 * 512);
	for (u32 i = 0; i < 1100; i++) {
		jag.ram[BUF + i] = (u8) (i * 7);
	}
	expect("write past the end", rw(6, h, BUF, 1100), 1024);
	expect("close", nv_close(h), 0);
	expect("close again", nv_close(h), EIHNDL);

	// Read back.
	i32 const r = nv_open("save");  // lower case is upper case
	expect("open", r, 0);
	memset(&jag.ram[BUF + 0x1000], 0, 1100);
	expect("read", rw(5, r, BUF + 0x1000, 1100), 1024);
	expect("read's bytes", memcmp(&jag.ram[BUF], &jag.ram[BUF + 0x1000], 1024), 0);
	expect("seek", nv_seek(r, 600, 0), 600);
	expect("seek on", nv_seek(r, 10, 1), 610);
	expect("read after the seek", rw(5, r, BUF + 0x2000, 4), 4);
	expect("its bytes", memcmp(&jag.ram[BUF + 610], &jag.ram[BUF + 0x2000], 4), 0);
	expect("seek to the end", nv_seek(r, 1024, 0), ERANGE);
	expect("seek before the start", nv_seek(r, -1, 0), ERANGE);

	// Three handles at most.
	expect("create B", nv_create("B", 10), 1);
	expect("create C", nv_create("C", 0), 2);
	expect("a fourth", nv_open("SAVE"), ENFILES);
	expect("read an empty file", rw(5, 2, BUF, 10), 0);
	nv_close(0);
	nv_close(1);
	nv_close(2);

	// Another program's files, and searches.
	expect("initialize another", nv_init("OTHER"), 0);
	expect("its file", nv_create("X", 5000), 0);
	nv_close(0);
	expect("search all", nv_search(true, 0), 0);
	expect("first's size", (i32) ramRead32(BUF), 1024);
	expect("first's program", memcmp(&jag.ram[BUF + 4], "ARQ TEST       ", 16), 0);
	expect("first's name", memcmp(&jag.ram[BUF + 20], "SAVE     ", 10), 0);
	expect("search next", nv_search(false, 0), 0);
	expect("search next", nv_search(false, 0), 0);
	expect("search next", nv_search(false, 0), 0);
	expect("search's end", nv_search(false, 0), EFILNF);
	expect("search own", nv_search(true, 1), 0);
	expect("own's name", memcmp(&jag.ram[BUF + 20], "X        ", 10), 0);
	expect("search own's end", nv_search(false, 0), EFILNF);
	expect("search's bad flag", nv_search(true, 2), EINVFN);

	// Delete another program's file; the space comes back.
	nv_inquire(&total, &free);
	expect("free before", free, (248 - 2 - 1 - 10) * 512);
	expect("delete", nv_erase("ARQ TEST", "SAVE"), 0);
	expect("delete again", nv_erase("ARQ TEST", "SAVE"), EFILNF);
	nv_inquire(&total, &free);
	expect("free after", free, (248 - 1 - 10) * 512);

	// Too big, and the last block the cartridge keeps back.
	expect("too big", nv_create("BIG", 248 * 512), ENOSPC);
	nv_inquire(&total, &free);
	expect("all but one block", nv_create("BIG", free - 512), 0);
	nv_close(0);
	expect("the last block", nv_create("ONE", 1), ENOSPC);
	expect("an unknown call", call(11), EINVFN);

	// The flash as the chip holds it: the count of used blocks at byte 3, inverted.
	expect("used blocks, inverted", (u8) ~jag.saveCartFlash[3], 247);
	printf(failures ? "savecart: %d failed\n" : "savecart: all passed\n", failures);
	return failures != 0;
}
