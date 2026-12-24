/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The Jaguar CD: Butch, its controller at DFFF00 in the cartridge's space, and the drive behind it.
// The 68000 gives the drive commands and takes its answers a word at a time through Butch; what the
// drive plays comes back as stereo samples, to Jerry's serial port and to a FIFO the graphics
// processor empties. A Jaguar disc is all audio tracks: its data is samples too.
//
// It is what the unit's own ROM and discs needed to read a disc, pass the ROM's check of it and start
// its program; what each part rests on, and what is still a guess, is in docs/OPEN-QUESTIONS.md.

#include "jag.h"

#include <string.h>

#define C jag.cd

struct JagCdToc jagCdToc;
bool (*jagCdRead)(i32 lba, u8* sector);

// BUTCH's bits: what it may interrupt for (1 to 6, and bit 0 to let any through), and what is waiting
// (9 to 14, each eight above its enable): the data FIFO half full, a subcode frame, a subcode time
// matched, room for a command, an answer from the drive, and data that couldn't be corrected.
enum {
	B_ENABLE = 1 << 0, B_FIFO_ENABLE = 1 << 1, B_FRAME_ENABLE = 1 << 2, B_SUBCODE_ENABLE = 1 << 3, B_TX_ENABLE = 1 << 4, B_RX_ENABLE = 1 << 5,
	B_FIFO = 1 << 9, B_FRAME = 1 << 10, B_SUBCODE = 1 << 11, B_TX = 1 << 12, B_RX = 1 << 13,
};

// The unit's interrupt goes to Jerry's external input, for whatever is both waiting and enabled.
static void interrupt(u32 enable) {
	if ((C.ctrl & B_ENABLE) && (C.ctrl & enable)) {
		jerryExternal();
	}
}

// The drive is a processor of its own at the end of a serial bus, so its answer comes a while after the
// command. No document says how long; the programs bound it. The read routine discs share takes any
// answer waiting as its seek's, so a pause answered at once could be taken by that routine, still at
// work on the last block, and the 68000 waited for it for ever. And Atari's CD BIOS leaves an answer
// unread when it sets the mode, which its read drops only if it has come by then, as little as
// three quarters of a millisecond later. 0.3 ms is between the two.
static u64 answerTicks(void) {
	return jag.clockRate * 3 / 10000;
}

static void answer(u16 word) {
	if (C.responseCount + C.responseComing < 512) {
		C.response[(C.responseAt + C.responseCount + C.responseComing++) & 511] = word;
	}
	jagSchedule(EV_CD_ANSWER, jag.cpu.clock + answerTicks());
}

void cdAnswerEvent(void) {
	jagSchedule(EV_CD_ANSWER, JAG_NEVER);
	C.responseCount += C.responseComing;
	C.responseComing = 0;
	C.ctrl |= B_RX;
	interrupt(B_RX_ENABLE);
}

static void answerTime(u16 first, i32 lba) {
	u32 const at = (u32) (lba + 150);
	answer((u16) (first | at / 4500));
	answer((u16) ((first + 0x100) | at / 75 % 60));
	answer((u16) ((first + 0x200) | at % 75));
}

static u64 samplePeriod(void) {
	return jag.clockRate / ((C.mode & 3) == 2 ? 88200 : 44100);
}

// The disc plays from here when the drive answers that it does.
static void play(i32 lba) {
	C.lba = lba;
	C.sectorAt = 2352;
	C.word = 0;
	C.playing = 1;
	C.paused = 0;
	jagSchedule(EV_CD, jag.cpu.clock + answerTicks() + samplePeriod());
}

// A command word: its high byte says what, its low byte is the number that goes with it.
static void command(u16 word) {
	u8 const n = (u8) word;
	switch (word >> 8) {
	case 0x01:  // play a track
		for (u32 i = 0; i < jagCdToc.tracks; i++) {
			if (jagCdToc.track[i].number == n) {
				play(jagCdToc.track[i].lba);
			}
		}
		answer(0x0100);
		break;
	case 0x02:  // stop: with the lid open, or no disc, the drive isn't ready (0402), as Atari's CD BIOS has it
		C.playing = 0;
		answer(C.lidOpen || !jagCdToc.tracks ? 0x0402 : 0x0200);
		break;
	case 0x03: {  // the short table of contents: first and last track, and where the disc ends
		u8 const session = n;
		u8 first = 0xff, last = 0;
		for (u32 i = 0; i < jagCdToc.tracks; i++) {
			if (jagCdToc.track[i].session == session) {
				first = jagCdToc.track[i].number < first ? jagCdToc.track[i].number : first;
				last = jagCdToc.track[i].number > last ? jagCdToc.track[i].number : last;
			}
		}
		if (!jagCdToc.tracks || session >= jagCdToc.sessions) {
			answer(0x0400);  // no disc, or no such session
			break;
		}
		answer((u16) (0x2000 | first));
		answer((u16) (0x2100 | last));
		answerTime(0x2200, jagCdToc.leadout[session]);
		break;
	}
	case 0x04:  // pause
		C.paused = 1;
		answer(0x0141);
		break;
	case 0x05:  // go on
		C.paused = 0;
		if (C.playing) {
			jagSchedule(EV_CD, jag.cpu.clock + answerTicks() + samplePeriod());
		}
		answer(0x0144);
		break;
	case 0x10: C.command[0] = n; break;  // go to a time: its minute,
	case 0x11: C.command[1] = n; break;  // its second,
	case 0x12:                           // and its frame, which starts it
		play((i32) (C.command[0] * 4500 + C.command[1] * 75 + n) - 150);
		answer(0x0100);
		break;
	case 0x14:  // the long table of contents of a session: each track's number, kind and start
		if (n >= jagCdToc.sessions) {
			answer(0x0400);
			break;
		}
		for (u32 i = 0; i < jagCdToc.tracks; i++) {
			if (jagCdToc.track[i].session != n) {
				continue;
			}
			answer((u16) (0x6000 | jagCdToc.track[i].number));
			answer((u16) (0x6100 | jagCdToc.track[i].control));
			answerTime(0x6200, jagCdToc.track[i].lba);
		}
		break;
	case 0x15:  // the mode: its low two bits 1 for single speed and 2 for double, bit 3 for CD-ROM data (so the unit's ROM makes it)
		C.mode = n;
		answer((u16) (0x1700 | n));
		break;
	case 0x18:  // spin up, at a session
		C.session = n;
		answer(jagCdToc.tracks ? 0x0100 : 0x0400);
		break;
	case 0x50: answer(C.lidOpen ? 0x0300 : 0x0301); break;  // the lid: bit 0 set while it is shut
	case 0x51: answer(0x5100); break;  // the volume
	case 0x54: answer((u16) (0x5400 | jagCdToc.sessions)); break;
	case 0x70: answer((u16) (0x7000 | n)); break;  // the converter's mode
	default: break;
	}
}

// A word off the disc: a sample is its left word, then half a sample later its right.
//
// BUTCH's FIFO holds longs, sixteen of them, and is half full at eight: the unit's own read routine
// takes eight longs an interrupt, and each has to be a whole long of the disc's data. A long of data
// is the right word of one sample and the left word of the next (see jerrySerialIn), so that is how
// the FIFO pairs them.
void cdEvent(void) {
	if (!C.playing || C.paused) {
		jagSchedule(EV_CD, JAG_NEVER);
		return;
	}
	u64 const period = samplePeriod();
	jagSchedule(EV_CD, jag.event[EV_CD] + (C.word ? period - period / 2 : period / 2));
	u16 word = C.right;
	if (!C.word) {
		if (C.sectorAt >= 2352) {
			if (!jagCdRead || !jagCdRead(C.lba, C.sector)) {
				memset(C.sector, 0, sizeof(C.sector));
			}
			C.lba++;
			C.sectorAt = 0;
		}
		const u8* p = &C.sector[C.sectorAt];
		word = (u16) (p[1] << 8 | p[0]);
		if (C.i2cntrl & 4) {
			// The disc doesn't wait for the FIFO: full, it loses its oldest long.
			if (C.fifoCount > 30) {
				C.fifoAt = (C.fifoAt + 2) & 31;
				C.fifoCount -= 2;
			}
			C.fifo[(C.fifoAt + C.fifoCount++) & 31] = C.right;
			C.fifo[(C.fifoAt + C.fifoCount++) & 31] = word;
			if (C.fifoCount >= 16) {
				C.ctrl |= B_FIFO;
				interrupt(B_FIFO_ENABLE);
			}
		}
		C.right = (u16) (p[3] << 8 | p[2]);
		C.sectorAt += 4;
	}
	if (C.i2cntrl & 2) {
		jerrySerialIn(C.word, word);
	}
	C.word ^= 1;
}

u16 cdRead16(u32 a, int who) {
	(void) who;
	u32 const reg = a & 0x3c;
	bool const low = a & 2;
	u32 v = 0;
	switch (reg) {
	case 0x00: v = C.ctrl | B_TX; break;  // always room for a command
	case 0x04: v = C.dscntrl; break;
	case 0x08:
		// An answer from the drive.
		if (low && C.responseCount) {
			v = C.response[C.responseAt];
			C.responseAt = (C.responseAt + 1) & 511;
			if (!--C.responseCount) {
				C.ctrl &= ~(u32) B_RX;
			}
		}
		break;
	case 0x10: v = C.i2cntrl | (C.fifoCount ? 0x10 : 0); break;
	case 0x14: v = C.sbcntrl; break;
	case 0x2c: v = (u32) C.eeprom.out << 3 | (C.eeLines & 7); break;  // the save memory's data out in bit 3
	case 0x24:
	case 0x28:
		// The FIFO's oldest long, which the read of its low word takes out (both addresses read the one FIFO).
		if (C.fifoCount >= 2) {
			v = (u32) C.fifo[C.fifoAt] << 16 | C.fifo[(C.fifoAt + 1) & 31];
			if (low) {
				C.fifoAt = (C.fifoAt + 2) & 31;
				C.fifoCount -= 2;
				if (C.fifoCount < 16) {
					C.ctrl &= ~(u32) B_FIFO;
				}
			}
		}
		break;
	default: break;
	}
	return (u16) (low ? v : v >> 16);
}

void cdWrite16(u32 a, u16 v, u16 mask, int who) {
	(void) who;
	u32 const reg = a & 0x3c, shift = a & 2 ? 0 : 16;
	u32 const keep = ~((u32) mask << shift), put = (u32) (v & mask) << shift;
	switch (reg) {
	case 0x00:
		// The unit's ROM copies itself to RAM, writes here, and from then on reads the cartridge space
		// as the cartridge in the unit's slot: its ROM is out of the way from the first write.
		C.slot = 1;
		// The enables are written; what is waiting isn't.
		C.ctrl = (C.ctrl & (keep | 0xff00)) | (put & ~0xff00u);
		// Something already waiting when its interrupt is enabled interrupts then (an answer can be
		// there before the program asks to be told of it).
		if ((C.ctrl & B_ENABLE) && ((C.ctrl | B_TX) >> 8 & C.ctrl & 0x7e)) {
			jerryExternal();
		}
		break;
	case 0x04: C.dscntrl = (C.dscntrl & keep) | put; break;
	case 0x08:
		if (a & 2) {
			command(v);
		}
		break;
	// Bit 4 says the FIFO holds something: it is read, not kept (the unit's program writes back what it read).
	case 0x10: C.i2cntrl = ((C.i2cntrl & keep) | put) & ~0x10u; break;
	case 0x14: C.sbcntrl = (C.sbcntrl & keep) | put; break;
	case 0x2c:
		// The save memory, worked by its lines in the low word as the unit's ROM does it (a write of
		// 0, 1, 0 to bit 0 before each command; each bit put in bit 2, then the clock in bit 1 raised and
		// lowered; 16 clocks to read a word out of bit 3). A command starts when the chip is selected
		// again, and a bit goes in when the clock rises.
		if (a & 2 && mask & 0xff) {
			u8 const was = C.eeLines, now = (u8) (v & 7);
			C.eeLines = now;
			if ((was & 1) && !(now & 1)) {
				jagEeSelect(&C.eeprom);
			}
			if (!(now & 1) && !(was & 2) && (now & 2)) {
				C.eeprom.in = now >> 2 & 1;
				jagEeClock(&C.eeprom);
			}
		}
		break;
	default: break;
	}
}

// The lid. Atari's CD BIOS, changing discs (CD_switch), asks the drive with command 50 until the
// answer's bit 0 clears (the lid open), then sends stop until the answer is 0200 and not 0402, waiting
// half a second between, and reads the new disc's table of contents; the unit's schematic has the lid
// switch on Butch's DOOR pin, and Atari's test notes say the drive is held in reset while the lid is
// open. So opened, the drive stops whatever it was doing and has no disc: stop answers 0402, a request
// for the table of contents the answer it gets with none (0400). Closed, it has the new disc's table
// for whoever asks.
void cdLid(bool open) {
	C.lidOpen = open;
	if (open) {
		C.playing = 0;
		C.paused = 0;
		jagSchedule(EV_CD, JAG_NEVER);
	}
}

void cdPower(void) {
	C.mode = 1;  // single speed, audio
	C.sectorAt = 2352;
	// The save memory: 64 words, locked, not selected.
	C.eeprom.words = 64;
	C.eeprom.addressBits = 6;
	C.eeprom.guessed = 0;
	C.eeprom.state = 0;
	C.eeprom.count = 0;
	C.eeprom.writable = 0;
	C.eeprom.out = 1;
	C.eeLines = 1;
}
