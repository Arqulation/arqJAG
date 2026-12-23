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

// A converter takes the low 16 bits of what is written, as a signed sample: programs write longs with
// another sample, or nothing in particular, in the high half (open question 21).
static inline i16 sample(u32 v) {
	return (i16) (u16) v;
}

// ---- The serial port (F1A148 to F1A157, in the signal processor's space)
//
// With its own clock (SMODE's bit 0) a bit takes 2 * (SCLK + 1) ticks and a word 16 bits, the word
// strobe turning over with each word: left and right make one sample.

static u64 wordPeriod(void) {
	return 32ull * ((J.sclk & 0xff) + 1);
}

// On its own clock with none of its interrupts asked for, nothing but a read of the strobe sees a word
// go by: no event is made for each, and a read works the strobe out from when it last turned over.
static inline bool serialQuiet(void) {
	return (J.smode & 1) && !(J.smode & 0x38);
}

// The strobe brought up to time t, while no event turns it over (one is still to come for a word that
// began before the port went quiet).
static void serialCatchUp(u64 t) {
	if (!serialQuiet() || jag.event[EV_I2S] != JAG_NEVER || t <= J.wsAt) {
		return;
	}
	u64 const period = wordPeriod(), words = (t - J.wsAt) / period;
	J.ws ^= (u8) (words & 1);
	J.wsAt += words * period;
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
	if (serialQuiet()) {
		J.wsAt = jag.event[EV_I2S];
		jagSchedule(EV_I2S, JAG_NEVER);
		return;
	}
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
	case 0x10:
		serialCatchUp(jagTime(WHO_DSP));
		return (u32) J.ws | (u32) J.ws << 1;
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
	case 0x10:
		serialCatchUp(jagTime(who));
		J.sclk = v & 0xff;
		break;
	case 0x14: {
		bool const was = J.smode & 1, quiet = serialQuiet();
		serialCatchUp(jagTime(who));
		J.smode = v & 0x3f;
		if (!was && (v & 1)) {
			jagSchedule(EV_I2S, jagTime(who) + wordPeriod());
		} else if (!(v & 1)) {
			jagSchedule(EV_I2S, JAG_NEVER);
		} else if (quiet && !serialQuiet() && jag.event[EV_I2S] == JAG_NEVER) {
			// An interrupt asked for: words are events again, from the last turnover on.
			jagSchedule(EV_I2S, J.wsAt + wordPeriod());
		}
		break;
	}
	default: break;
	}
}

// ---- The asynchronous serial port. A character takes 11 bit times (start bit, eight bits, parity
// bit, stop bit), each 16 ticks of a clock that is the system clock divided by ASICLK + 1. Characters
// sent go to the other console in jagLinkSent; the other console's wait in the queue until they have
// arrived. Interrupts: the transmitter's while the holding register is empty, the receiver's while a
// character or an error waits; Jerry takes the rising edge of either.

#define U J.uart

enum { ASI_ODD = 1, ASI_PAREN = 2, ASI_TINTEN = 0x10, ASI_RINTEN = 0x20, ASI_CLRERR = 0x40, ASI_TXBRK = 0x4000 };
enum { ASI_RBF = 0x80, ASI_TBE = 0x100, ASI_PE = 0x200, ASI_FE = 0x400, ASI_OE = 0x800, ASI_ERROR = 0x8000 };

bool jagLinked;
void (*jagLinkTick)(void);
struct JagLinkChar jagLinkSent[JAG_LINK_MAX];
u32 jagLinkSentCount;

static u64 charTime(void) {
	return (u64) 11 * 16 * (U.clk + 1u);
}

// The parity bit sent with eight bits, or expected with them: with parity off, the ODD bit as it is.
static u16 parityBit(u8 data, u16 ctrl) {
	if (!(ctrl & ASI_PAREN)) {
		return ctrl & ASI_ODD ? LINK_PARITY : 0;
	}
	u32 const odd = (u32) __builtin_popcount(data) & 1;
	return (ctrl & ASI_ODD ? !odd : odd) ? LINK_PARITY : 0;
}

static void uartLine(void) {
	u8 const line = (U.ctrl & ASI_TINTEN && !U.holding) || (U.ctrl & ASI_RINTEN && (U.full || U.errors));
	if (line && !U.line) {
		jerryInterrupt(JINT_ASYNC);
	}
	U.line = line;
}

static void uartSend(u8 data, u64 now) {
	U.sending = (u16) (data | parityBit(data, U.ctrl));
	U.busy = 1;
	jagSchedule(EV_UART_TX, now + charTime());
}

static void uartOut(u16 bits, u64 when) {
	if (jagLinked && jagLinkSentCount < JAG_LINK_MAX) {
		jagLinkSent[jagLinkSentCount].at = when > U.sliceStart ? when - U.sliceStart : 0;
		jagLinkSent[jagLinkSentCount].bits = bits;
		jagLinkSentCount++;
	}
}

void jerryUartSent(void) {
	u64 const when = jag.event[EV_UART_TX];
	jagSchedule(EV_UART_TX, JAG_NEVER);
	uartOut(U.sending, when);
	U.busy = 0;
	if (U.holding) {
		U.holding = 0;
		uartSend(U.hold, when);
	}
	uartLine();
}

// The receiver is double buffered (the manual): while the last character is unread, the next can
// still come in and wait in the shift register, and one that comes behind that is lost, an overrun.
// The one waiting moves up a bit time after the last is read. When the next event is: that move, or
// the next character's arrival.
static void nextArrival(u64 soonest) {
	u64 at = JAG_NEVER;
	if (!U.full && U.waiting) {
		at = soonest;
	} else if (U.queueCount) {
		at = jag.linkQueue[U.queueAt].at > soonest ? jag.linkQueue[U.queueAt].at : soonest;
	}
	jagSchedule(EV_UART_RX, at);
}

void jagLinkReceive(const struct JagLinkChar* chars, u32 count) {
	for (u32 i = 0; i < count && U.queueCount < JAG_LINK_MAX; i++) {
		struct JagLinkChar* const c = &jag.linkQueue[(U.queueAt + U.queueCount) % JAG_LINK_MAX];
		u64 const soonest = U.lastAt + charTime();
		c->at = jag.now + chars[i].at;
		c->at = c->at > soonest ? c->at : soonest;
		c->bits = chars[i].bits;
		U.lastAt = c->at;
		U.queueCount++;
	}
	nextArrival(jag.now);
}

// A character has come in (or moved up from the shift register); a break comes as a zero without its
// stop bit.
static void take(u16 bits) {
	U.full = 1;
	if (bits & LINK_BREAK) {
		U.data = 0;
		U.errors |= ASI_FE;
	} else {
		U.data = (u8) bits;
		if (U.ctrl & ASI_PAREN && (bits & LINK_PARITY) != parityBit((u8) bits, U.ctrl)) {
			U.errors |= ASI_PE;
		}
	}
}

void jerryUartArrived(void) {
	if (!U.full && U.waiting) {
		U.waiting = 0;
		take(U.waitingBits);
	} else if (U.queueCount) {
		u16 const bits = jag.linkQueue[U.queueAt].bits;
		U.queueAt = (u16) ((U.queueAt + 1) % JAG_LINK_MAX);
		U.queueCount--;
		if (!U.full) {
			take(bits);
		} else if (!U.waiting) {
			U.waiting = 1;
			U.waitingBits = bits;
		} else {
			U.errors |= ASI_OE;
		}
	}
	nextArrival(jag.now);
	uartLine();
}

void jerryUartSlice(void) {
	U.sliceStart = jag.now;
	jagLinkSentCount = 0;
}

static u16 uartStatus(void) {
	return (u16) ((U.ctrl & (0x3f | ASI_TXBRK)) | (U.holding ? 0 : ASI_TBE) | (U.full ? ASI_RBF : 0) | U.errors |
		(U.errors ? ASI_ERROR : 0));
}

// ---- The EEPROM: a 93C46 (or a bigger one of its family) on the first controller port's lines. Any
// access at F15000 is its chip select, any at F14800 a clock pulse; its data in is the controller
// register's bit 0 as written and its data out that bit as read. A command is a start bit, two bits
// of what to do, and an address, the most significant bit first. The CD unit's own 93C46 (cd.c)
// goes through the same two functions.

enum { EE_IDLE, EE_START, EE_COMMAND, EE_READ, EE_WRITE, EE_WRITE_ALL, EE_UNLOCKED };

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

void jagEeSelect(struct Eeprom* e) {
	// A size not known from the program is settled by its first unlock: the clocks it gives after the
	// part has the command are the address bits a 93C46 doesn't have.
	if (e->state == EE_UNLOCKED && e->guessed) {
		e->guessed = 0;
		if (e->count == 2 || e->count == 4) {
			e->addressBits = (u8) (6 + e->count);
			e->words = (u16) (1u << e->addressBits);
		}
	}
	e->state = EE_START;
	e->out = 1;
}

void jagEeClock(struct Eeprom* e) {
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
			case 3:
				e->writable = 1;
				e->state = EE_UNLOCKED;
				e->count = 0;
				break;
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
	case EE_UNLOCKED:
		e->count += e->count < 255;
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

static void padRows(u32 held, u32 rows, u32* four, u32* two) {
	static const u32 matrix[4][4] = {
		{ PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT },
		{ PAD_STAR, PAD_7, PAD_4, PAD_1 },
		{ PAD_0, PAD_8, PAD_5, PAD_2 },
		{ PAD_HASH, PAD_9, PAD_6, PAD_3 },
	};
	static const u32 fire[4][2] = { { PAD_PAUSE, PAD_A }, { 0, PAD_B }, { 0, PAD_C }, { 0, PAD_OPTION } };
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

// A port's four select lines, J3 to J0 on the first port (bit 3 to 0 of the value) and J4 to J7 on
// the second, which are a code for one row of one socket (Atari's hardware release notes): a single
// zero is the row of socket 0, a controller plugged straight in, and the other twelve codes are the
// other sockets' rows. A controller answers its own socket's four codes, and a plain one any code
// with a zero on a row's line. B0 (B2 on the second port) is C1, C2 and C3 on rows 1 to 3, which say
// what a controller is: all three are 1 on a plain controller and on an empty socket.
static void portRows(u32 port, u32 lines, u32* four, u32* two) {
	static const u8 tap[16] = {  // socket << 2 | row, for each code
		1 << 2 | 0, 1 << 2 | 1, 1 << 2 | 2, 1 << 2 | 3, 2 << 2 | 0, 2 << 2 | 1, 2 << 2 | 2, 0 << 2 | 3,
		2 << 2 | 3, 3 << 2 | 0, 3 << 2 | 1, 0 << 2 | 2, 3 << 2 | 2, 0 << 2 | 1, 0 << 2 | 0, 3 << 2 | 3,
	};
	u32 const socket = tap[lines & 15] >> 2, row = tap[lines & 15] & 3;
	switch (jagPort[port]) {
	case JAG_PORT_TEAMTAP:
		// Each socket's controller sees its own codes as socket 0's, one row at a time. The adaptor's
		// fourth socket has C1 at 0, which is how a program finds the adaptor.
		padRows(jagPads[port * 4 + socket], 15 & ~(1u << row), four, two);
		if (socket == 3 && row == 1) {
			*two &= ~1u;
		}
		return;
	case JAG_PORT_ROTARY:
		// The rotary controller answers socket 1's codes, its two phases on J10 and J11 (J14 and J15)
		// of row 0 and C3 at 0; the controller plugged through it answers the rest.
		if (socket == 1) {
			*four = 0xf;
			*two = 3;
			if (row == 0) {
				// Turned clockwise the phases go 00, 01, 11, 10 (J10 first): one quarter cycle a read,
				// toward where the player has turned the wheel, so a program that reads it sees every step.
				i32* const at = &J.rotaryAt[port];
				i32 const to = J.rotaryTo[port];
				*at += to > *at ? 1 : to < *at ? -1 : 0;
				static const u8 phases[4] = { 0, 2, 3, 1 };  // J11 << 1 | J10
				*four = 3 | phases[*at & 3] << 2;
			} else if (row == 3) {
				*two &= ~1u;
			}
			return;
		}
		break;
	default:
		break;
	}
	padRows(jagPads[port * 4], lines, four, two);
}

static u16 joyRead(bool buttons) {
	u32 four[2], two[2];
	// The select lines are driven only while bit 15 is set; otherwise they are pulled up.
	u32 const lines = J.joyOut & 0x8000 ? J.joyOut & 0xff : 0xff;
	// The second controller's rows are selected by bits 7 down to 4.
	u32 const high = lines >> 4 & 15;
	portRows(0, lines & 15, &four[0], &two[0]);
	portRows(1, (high & 1) << 3 | (high & 2) << 1 | (high & 4) >> 1 | (high & 8) >> 3, &four[1], &two[1]);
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
		jagEeClock(&J.eeprom);
		return 0xffff;
	}
	if (off >= 0x5000 && off < 0x6000) {
		jagEeSelect(&J.eeprom);
		return 0xffff;
	}
	switch (off) {
	case 0x0020: return J.intPending & 0x3f;
	case 0x0030: {
		// Reading takes the character, and lets the next in.
		u64 const now = jagTime(who);
		U.full = 0;
		nextArrival((now > jag.now ? now : jag.now) + 16u * (U.clk + 1u));
		uartLine();
		return U.data;
	}
	case 0x0032: return uartStatus();
	case 0x0034: return U.clk;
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
		jagEeClock(&J.eeprom);
		return;
	}
	if (off >= 0x5000 && off < 0x6000) {
		jagEeSelect(&J.eeprom);
		return;
	}
	switch (off) {
	case 0x6014:
	case 0x6016: {
		// A GameDrive's page register, in the cartridge's general purpose decode (jagCartPages).
		u32 const shift = off == 0x6014 ? 16 : 0;
		u32 const now = jag.cartPages;
		u32 const word = (now >> shift & ~(u32) mask & 0xffff) | (v & mask);
		jag.cartPages = (now & ~(0xffffu << shift)) | word << shift;
		jagCartPages();
		break;
	}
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
	case 0x0030:
		if (mask & 0x00ff) {
			u64 const now = jagTime(who);
			if (!U.busy) {
				uartSend((u8) v, now > jag.now ? now : jag.now);
			} else {
				U.hold = (u8) v;
				U.holding = 1;
			}
			uartLine();
		}
		break;
	case 0x0032: {
		u16 const was = U.ctrl;
		U.ctrl = (u16) ((U.ctrl & ~mask) | (v & mask));
		if (U.ctrl & ASI_CLRERR) {
			U.errors = 0;
		}
		if (U.ctrl & ASI_TXBRK && !(was & ASI_TXBRK)) {
			u64 const now = jagTime(who);
			uartOut(LINK_BREAK, now > jag.now ? now : jag.now);
		}
		uartLine();
		break;
	}
	case 0x0034: U.clk = (u16) ((U.clk & ~mask) | (v & mask)); break;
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

// ---- The wave table ROM: eight waves of 128 samples, signed 16-bit and read as longs (the manual's
// list of them). Programs that make their instruments by frequency modulation through these tables
// need the console's numbers, not just the right shapes, and these formulas give them: the triangle,
// sines, spike and chirp are the console's to the last bit (the chirp but for one sample, a step out)
// with sample n of 128 at angle n + 1. The console's two noises are numbers no formula makes, so these
// are noise of the same loudness and spread: a sum of four even draws.

// sin(pi * m / den), den a power of two: the angle folded into the first quarter in whole numbers (so
// the quarter points are exact), then a series in doubles, the same on every host.
static double sinTurn(u32 m, u32 den) {
	m %= 2 * den;
	double sign = 1;
	if (m >= den) {
		m -= den;
		sign = -1;
	}
	if (2 * m > den) {
		m = den - m;
	}
	if (2 * m == den) {
		return sign;
	}
	double const x = 3.14159265358979323846 * m / den, x2 = x * x;
	double term = x, sum = x;
	for (int k = 2; k <= 18; k += 2) {
		term *= -x2 / (k * (k + 1));
		sum += term;
	}
	return sign * sum;
}

// The console's triangle: 512 a step from the middle, a step less than that away from it.
static i32 waveTriangle(u32 i) {
	i32 const k = i < 64 ? (i32) i - 31 : 95 - (i32) i;
	return k > 0 ? 512 * k - 1 : k < 0 ? 512 * k + 1 : 0;
}

void jerryInit(void) {
	u32 noise = 0x1f2e3d4c;
	for (u32 i = 0; i < 128; i++) {
		u32 const n = i + 1;
		i32 hiss[2] = { 0, 0 };
		for (int k = 0; k < 8; k++) {
			noise = noise * 1664525 + 1013904223;
			hiss[k & 1] += (i32) (noise >> 16) - 32768;
		}
		i32 const spike = 4 - (i32) (i > 63 ? i - 63 : 63 - i);
		jagWaveRom[i] = waveTriangle(i);
		jagWaveRom[128 + i] = (i32) (32767 * sinTurn(n, 64));
		jagWaveRom[256 + i] = (i32) (32767 * sinTurn(n, 64) * n / 100);
		jagWaveRom[384 + i] = (i32) (16383.5 * (sinTurn(n, 64) + sinTurn(2 * n, 64)));
		jagWaveRom[512 + i] = (i32) (32767 * sinTurn(256 * n + 30 * n * n, 16384));
		jagWaveRom[640 + i] = waveTriangle(i) * 952 / 1000 + hiss[1] / 73;
		jagWaveRom[768 + i] = spike > 0 ? 8192 * spike - 1 : 0;
		jagWaveRom[896 + i] = hiss[0] * 13 / 72;
	}
}

// Another copy of the ROM from the system folder, in place of the one above: 4096 bytes, each long
// big-endian.
void jagSetWaveRom(const u8* rom, size_t size) {
	for (u32 i = 0; i < 1024 && 4 * i + 3 < size; i++) {
		jagWaveRom[i] = (i32) ((u32) rom[4 * i] << 24 | (u32) rom[4 * i + 1] << 16 | (u32) rom[4 * i + 2] << 8 | rom[4 * i + 3]);
	}
}

void jerryPower(void) {
	J.eeprom.out = 1;
	J.eeprom.state = EE_IDLE;
}
