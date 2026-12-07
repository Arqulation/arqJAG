/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Jerry, apart from its signal processor: the two interrupt timers, the interrupt control, the serial
// port and the two converters that make the sound, the controller ports, and the cartridge's EEPROM
// that hangs off them.

#include "jag.h"

#include <string.h>

#define J jag.jerry

// ---- Interrupts
//
// Jerry's six sources each have a latch; those enabled drive one line to Tom, which takes its rising
// edge as its own Jerry interrupt (to the 68000) and as the graphics processor's.

static void lineUpdate(void) {
	u8 const line = (J.intPending & J.intEnable & 0x3f) != 0;
	if (line && !J.line) {
		tomInterrupt(INT_JERRY);
		gpuInterrupt(GPU_INT_JERRY);
	}
	J.line = line;
}

// As with Tom's, a source is latched only while it is enabled.
void jerryInterrupt(int which) {
	if (!(J.intEnable >> which & 1)) {
		return;
	}
	J.intPending |= (u16) (1u << which);
	lineUpdate();
}

void jerryExternal(void) {
	jerryInterrupt(JINT_EXT);
	dspInterrupt(DSP_INT_EXT0);
}

// ---- Timers: each the clock divided by its prescaler + 1 and that by its divider + 1, started by a
// write to either. One too short to be meant doesn't run.

static u64 timerPeriod(int which) {
	u64 const period = (u64) (J.pit[2 * which] + 1) * (J.pit[2 * which + 1] + 1);
	return period < 16 ? 0 : period;
}

void jerryTimer(int which) {
	int const event = which ? EV_JPIT2 : EV_JPIT1;
	u64 const period = timerPeriod(which);
	dspInterrupt(which ? DSP_INT_TIMER2 : DSP_INT_TIMER1);
	jerryInterrupt(which ? JINT_TIMER2 : JINT_TIMER1);
	jagSchedule(event, period ? jag.event[event] + period : JAG_NEVER);
}

// ---- Sound
//
// The two converters play what was last written to them. Their output is averaged over each output
// sample's time, so a program that writes faster or slower than JAG_AUDIO_RATE sounds as it should.

void jerryAudioRun(u64 to) {
	// Sound is off until the controller register's bit says otherwise.
	bool const on = J.joyOut >> 8 & 1;
	i32 const left = on ? J.dacLeft : 0, right = on ? J.dacRight : 0;
	while (J.audioAt < to) {
		u64 dt = (jag.clockRate - J.audioPhase + JAG_AUDIO_RATE - 1) / JAG_AUDIO_RATE;
		if (dt > to - J.audioAt) {
			dt = to - J.audioAt;
		}
		J.audioSum[0] += (i64) left * (i64) dt;
		J.audioSum[1] += (i64) right * (i64) dt;
		J.audioTicks += (u32) dt;
		J.audioPhase += (u32) dt * JAG_AUDIO_RATE;
		J.audioAt += dt;
		if (J.audioPhase >= jag.clockRate) {
			J.audioPhase -= jag.clockRate;
			if (jagAudioCount < JAG_AUDIO_MAX) {
				jagAudio[2 * jagAudioCount] = (i16) (J.audioSum[0] / J.audioTicks);
				jagAudio[2 * jagAudioCount + 1] = (i16) (J.audioSum[1] / J.audioTicks);
				jagAudioCount++;
			}
			J.audioSum[0] = J.audioSum[1] = 0;
			J.audioTicks = 0;
		}
	}
}

void jerryAudioFrame(void) {
	jerryAudioRun(jag.now);
}

static inline i16 sample(u32 v) {
	i32 const s = (i32) v;
	return (i16) (s < -32768 ? -32768 : s > 32767 ? 32767 : s);
}

// ---- The serial port (F1A148 to F1A157, in the signal processor's space)
//
// With its own clock (SMODE's bit 0) a bit takes 2 * (SCLK + 1) ticks and a word 16 bits, the word
// strobe turning over with each word: left and right make one sample.

static u64 wordPeriod(void) {
	return 32ull * ((J.sclk & 0xff) + 1);
}

static void serialWord(void) {
	J.ws ^= 1;
	if ((J.smode & 0x20) || (J.smode & 0x08 && J.ws) || (J.smode & 0x10 && !J.ws)) {
		dspInterrupt(DSP_INT_I2S);
		jerryInterrupt(JINT_SYNC);
	}
}

void jerryI2s(void) {
	if (!(J.smode & 1)) {
		jagSchedule(EV_I2S, JAG_NEVER);
		return;
	}
	serialWord();
	jagSchedule(EV_I2S, jag.event[EV_I2S] + wordPeriod());
}

// A word from the CD unit, whose clock the port then runs on. The word strobe falls after a left word
// and rises after a right one: the CD unit's own program, which takes its interrupt on the falling
// edge, finds each long of a disc's data as the right word of one sample and the left of the next,
// and that is how every disc looked at has them (see docs/OPEN-QUESTIONS.md).
void jerrySerialIn(bool right, u16 word) {
	if (right) {
		J.rxRight = word;
	} else {
		J.rxLeft = word;
	}
	if (!(J.smode & 1)) {
		J.ws = !right;
		serialWord();
	}
}

u32 jerrySerialRead(u32 a) {
	switch (a & 0x1c) {
	case 0x08: return J.rxLeft;
	case 0x0c: return J.rxRight;
	case 0x10: return (u32) J.ws | (u32) J.ws << 1;
	default: return 0;
	}
}

void jerrySerialWrite(u32 a, u32 v, int who) {
	switch (a & 0x1c) {
	case 0x08:
	case 0x0c: {
		// The two converters: the right one at the lower address.
		u64 const now = jagTime(who);
		jerryAudioRun(now > jag.now ? now : jag.now);
		if ((a & 0x1c) == 0x08) {
			J.dacRight = sample(v);
		} else {
			J.dacLeft = sample(v);
		}
		break;
	}
	case 0x10: J.sclk = v & 0xff; break;
	case 0x14: {
		bool const was = J.smode & 1;
		J.smode = v & 0x3f;
		if (!was && (v & 1)) {
			jagSchedule(EV_I2S, jagTime(who) + wordPeriod());
		} else if (!(v & 1)) {
			jagSchedule(EV_I2S, JAG_NEVER);
		}
		break;
	}
	default: break;
	}
}

// ---- The EEPROM: a 93C46 (or a bigger one of its family) on the first controller port's lines. Any
// access at F15000 is its chip select, any at F14800 a clock pulse; its data in is the controller
// register's bit 0 as written and its data out that bit as read. A command is a start bit, two bits
// of what to do, and an address, the most significant bit first.

enum { EE_IDLE, EE_START, EE_COMMAND, EE_READ, EE_WRITE, EE_WRITE_ALL };

static inline u16 eeWord(const struct Eeprom* e, u32 n) {
	n &= e->words - 1u;
	return (u16) (e->data[2 * n] << 8 | e->data[2 * n + 1]);
}

static inline void eeStore(struct Eeprom* e, u32 n, u16 v) {
	n &= e->words - 1u;
	e->data[2 * n] = (u8) (v >> 8);
	e->data[2 * n + 1] = (u8) v;
	e->dirty = 1;
}

static void eeSelect(void) {
	struct Eeprom* e = &J.eeprom;
	e->state = EE_START;
	e->out = 1;
}

static void eeClock(void) {
	struct Eeprom* e = &J.eeprom;
	u32 const in = e->in;
	switch (e->state) {
	case EE_START:
		if (in) {
			e->state = EE_COMMAND;
			e->shift = 0;
			e->count = (u8) (2 + e->addressBits);
		}
		break;
	case EE_COMMAND:
		e->shift = e->shift << 1 | in;
		if (--e->count) {
			break;
		}
		e->address = (u16) (e->shift & ((1u << e->addressBits) - 1));
		e->state = EE_IDLE;
		e->out = 1;
		switch (e->shift >> e->addressBits & 3) {
		case 2:  // read: a zero, then the word
			e->state = EE_READ;
			e->shift = eeWord(e, e->address);
			e->count = 16;
			e->out = 0;
			break;
		case 1:  // write
			e->state = EE_WRITE;
			e->shift = 0;
			e->count = 16;
			break;
		case 3:  // erase
			if (e->writable) {
				eeStore(e, e->address, 0xffff);
			}
			break;
		case 0:  // by the address's top two bits: lock, write all, erase all, unlock
			switch (e->address >> (e->addressBits - 2)) {
			case 0: e->writable = 0; break;
			case 1:
				e->state = EE_WRITE_ALL;
				e->shift = 0;
				e->count = 16;
				break;
			case 2:
				if (e->writable) {
					memset(e->data, 0xff, sizeof(e->data));
					e->dirty = 1;
				}
				break;
			case 3: e->writable = 1; break;
			}
			break;
		}
		break;
	case EE_READ:
		e->out = e->shift >> 15 & 1;
		e->shift = e->shift << 1 & 0xffff;
		if (!--e->count) {
			// It goes on with the next word.
			e->address++;
			e->shift = eeWord(e, e->address);
			e->count = 16;
		}
		break;
	case EE_WRITE:
	case EE_WRITE_ALL:
		e->shift = e->shift << 1 | in;
		if (--e->count) {
			break;
		}
		if (e->writable) {
			if (e->state == EE_WRITE) {
				eeStore(e, e->address, (u16) e->shift);
			} else {
				for (u32 n = 0; n < e->words; n++) {
					eeStore(e, n, (u16) e->shift);
				}
			}
		}
		e->state = EE_IDLE;
		e->out = 1;
		break;
	default:
		break;
	}
}

// ---- Controllers
//
// The low byte written selects rows of each controller's switches (a zero selects: bits 0 to 3 the
// first controller's rows 0 to 3, bits 7 to 4 the second's), and the switches of the rows selected
// come back as zeros: four in the controller register (bits 8 to 11 and 12 to 15) and two in the
// button register (bits 0 and 1, and 2 and 3).

static void padRows(u32 pad, u32 rows, u32* four, u32* two) {
	static const u32 matrix[4][4] = {
		{ PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT },
		{ PAD_STAR, PAD_7, PAD_4, PAD_1 },
		{ PAD_0, PAD_8, PAD_5, PAD_2 },
		{ PAD_HASH, PAD_9, PAD_6, PAD_3 },
	};
	static const u32 fire[4][2] = { { PAD_PAUSE, PAD_A }, { 0, PAD_B }, { 0, PAD_C }, { 0, PAD_OPTION } };
	u32 const held = jagPads[pad];
	*four = 0xf;
	*two = 3;
	for (u32 row = 0; row < 4; row++) {
		if (rows >> row & 1) {
			continue;
		}
		for (u32 i = 0; i < 4; i++) {
			if (held & matrix[row][i]) {
				*four &= ~(1u << i);
			}
		}
		for (u32 i = 0; i < 2; i++) {
			if (held & fire[row][i]) {
				*two &= ~(1u << i);
			}
		}
	}
}

static u16 joyRead(bool buttons) {
	u32 four[2], two[2];
	// The second controller's rows are selected by bits 7 down to 4.
	u32 const high = J.joyOut >> 4 & 15;
	padRows(0, J.joyOut & 15, &four[0], &two[0]);
	padRows(1, (high & 1) << 3 | (high & 2) << 1 | (high & 4) >> 1 | (high & 8) >> 3, &four[1], &two[1]);
	if (buttons) {
		// Bit 4 is set on an NTSC console.
		return (u16) (0xffe0 | (jag.pal ? 0 : 0x10) | two[1] << 2 | two[0]);
	}
	return (u16) (0x00fe | four[1] << 12 | four[0] << 8 | J.eeprom.out);
}

// ---- The registers

u16 jerryRead16(u32 a, int who) {
	u32 const off = a & 0xfffe;
	if (off >= 0xa000 && off < 0xe000) {
		return dspBusRead16(a);
	}
	if (off >= 0x4800 && off < 0x5000) {
		eeClock();
		return 0xffff;
	}
	if (off >= 0x5000 && off < 0x6000) {
		eeSelect();
		return 0xffff;
	}
	switch (off) {
	case 0x0020: return J.intPending & 0x3f;
	case 0x0030: return 0;
	case 0x0032: return 0x0100 | (J.asiCtrl & 0x3f);  // nothing received, the transmitter free
	case 0x0034: return J.asiClk;
	case 0x0036:
	case 0x0038:
	case 0x003a:
	case 0x003c: {
		// The timers' counters as they stand.
		int const which = off >= 0x3a;
		u64 const next = jag.event[which ? EV_JPIT2 : EV_JPIT1], now = jagTime(who);
		if (next == JAG_NEVER || next <= now) {
			return 0;
		}
		u64 const left = next - now, pre = J.pit[2 * which] + 1u;
		return (u16) (off == 0x36 || off == 0x3a ? left % pre : left / pre);
	}
	case 0x4000: return joyRead(false);
	case 0x4002: return joyRead(true);
	default: return 0xffff;
	}
}

void jerryWrite16(u32 a, u16 v, u16 mask, int who) {
	u32 const off = a & 0xfffe;
	if (off >= 0xa000 && off < 0xe000) {
		dspBusWrite16(a, v, mask);
		return;
	}
	if (off >= 0x4800 && off < 0x5000) {
		// The bit going in is D0 of what is written: a cartridge's own routine writes each bit of a
		// command here (start bit, opcode, address), then reads here to clock the word out.
		if (mask & 1) {
			J.eeprom.in = v & 1;
		}
		eeClock();
		return;
	}
	if (off >= 0x5000 && off < 0x6000) {
		eeSelect();
		return;
	}
	switch (off) {
	case 0x0000:
	case 0x0002:
	case 0x0004:
	case 0x0006: {
		u16* reg = &J.pit[off >> 1];
		*reg = (u16) ((*reg & ~mask) | (v & mask));
		int const which = off >= 4;
		u64 const period = timerPeriod(which);
		jagSchedule(which ? EV_JPIT2 : EV_JPIT1, period ? jagTime(who) + period : JAG_NEVER);
		break;
	}
	case 0x0010:
	case 0x0012:
	case 0x0014:
		J.clk[(off - 0x10) >> 1] = v;
		break;
	case 0x0020:
		// The low byte enables; a bit of the high byte clears what is waiting.
		if (mask & 0x00ff) {
			J.intEnable = v & 0x3f;
		}
		if (mask & 0xff00) {
			J.intPending &= (u16) ~(v >> 8 & 0x3f);
		}
		lineUpdate();
		break;
	case 0x0032: J.asiCtrl = (u16) ((J.asiCtrl & ~mask) | (v & mask)); break;
	case 0x0034: J.asiClk = (u16) ((J.asiClk & ~mask) | (v & mask)); break;
	case 0x4000: {
		u64 const now = jagTime(who);
		jerryAudioRun(now > jag.now ? now : jag.now);
		J.joyOut = (u16) ((J.joyOut & ~mask) | (v & mask));
		break;
	}
	default:
		break;
	}
}

// ---- The wave table ROM: eight waves of 128 samples, each sample a long. Without a copy of the ROM
// these are made from what the manual calls them, so they are the right shapes and not the ROM's
// numbers.

// A sine of a 128-step circle, to 15 bits, in whole numbers so every host makes the same table.
static i32 sine128(u32 step) {
	step &= 127;
	u32 const quarter = step & 31;
	// The angle in the first quarter, as a 2.30 fraction of a radian: (pi / 2) * (n / 32).
	i64 const x = (i64) (step & 32 ? 32 - quarter : quarter) * 52707179;  // 2^30 * pi / 64
	i64 const x2 = x * x >> 30;
	// x - x^3/6 + x^5/120 - x^7/5040
	i64 term = x, sum = x;
	term = term * x2 >> 30;
	sum -= term / 6;
	term = term * x2 >> 30;
	sum += term / 120;
	term = term * x2 >> 30;
	sum -= term / 5040;
	i32 const value = (i32) (sum * 32767 >> 30);
	return step & 64 ? -value : value;
}

void jerryInit(void) {
	u32 noise = 0x1f2e3d4c;
	for (u32 i = 0; i < 128; i++) {
		i32 const triangle = i < 32 ? (i32) i * 1023 : i < 96 ? (i32) (64 - i) * 1023 : (i32) (i - 128) * 1023;
		noise = noise * 1664525 + 1013904223;
		i32 const hiss = (i32) (noise >> 16 & 0xffff) - 32768;
		jagWaveRom[i] = triangle;
		jagWaveRom[128 + i] = sine128(i);
		jagWaveRom[256 + i] = sine128(i) * (sine128(i / 2) < 0 ? -sine128(i / 2) : sine128(i / 2)) / 32767;
		jagWaveRom[384 + i] = (sine128(i) + sine128(2 * i)) / 2;
		jagWaveRom[512 + i] = sine128(i * i / 16);
		jagWaveRom[640 + i] = triangle * 3 / 4 + hiss / 4;
		jagWaveRom[768 + i] = i == 0 ? 32767 : 0;
		jagWaveRom[896 + i] = hiss;
	}
}

// A copy of the ROM: 4096 bytes, each long big-endian.
void jagSetWaveRom(const u8* rom, size_t size) {
	for (u32 i = 0; i < 1024 && 4 * i + 3 < size; i++) {
		jagWaveRom[i] = (i32) ((u32) rom[4 * i] << 24 | (u32) rom[4 * i + 1] << 16 | (u32) rom[4 * i + 2] << 8 | rom[4 * i + 3]);
	}
}

void jerryPower(void) {
	J.eeprom.out = 1;
	J.eeprom.state = EE_IDLE;
}
