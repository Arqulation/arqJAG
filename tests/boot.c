/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// boot: a program started without the boot ROM is heard before it writes JOYSTICK, and is silent once
// it clears the register's bit 8.

#include "jag.h"

#include <stdio.h>

// Whether a field with the converters held away from zero has anything in it.
static bool heard(void) {
	jag.jerry.dacLeft = jag.jerry.dacRight = 0x4000;
	jagRunFrame();
	for (u32 i = 0; i < jagAudioCount * 2; i++) {
		if (jagAudio[i]) {
			return true;
		}
	}
	return false;
}

int main(void) {
	static const u8 loop[2] = { 0x60, 0xfe };  // plain code for 4000: a branch to itself
	jagInit();
	if (!jagLoad(loop, sizeof(loop))) {
		printf("FAIL the program did not load\n");
		return 1;
	}
	jagPower(false, MODE_BALANCED);
	int failures = 0;
	if (!heard()) {
		printf("FAIL silent before the program writes JOYSTICK\n");
		failures++;
	}
	jerryWrite16(0xf14000, 0, 0xffff, WHO_M68K);
	jagRunFrame();  // (what was mixed before the write plays out)
	if (heard()) {
		printf("FAIL heard with bit 8 clear\n");
		failures++;
	}
	return failures != 0;
}
