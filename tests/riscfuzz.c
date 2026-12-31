/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// riscfuzz: the two RISC processors' recompilers against their interpreter. Each round fills a
// processor's RAM and registers with made-up values, runs it a few turns with the recompiler (with
// interrupts raised between turns), then runs the interpreter from the same start to the same times,
// and compares the whole machine after each turn. Half the rounds run the recompiler as Fast does
// (blocks run to their ends) and half as Balanced does (each turn ends at the instruction the
// interpreter ends it at), and the interpreter must reach the same machine either way. The code is random, so it reaches the bus, the
// processor's own registers and its own code as well as ordinary instructions.
//
// Then as many rounds of the interpreter's faster loop (riscplain.inc) against the interpreter an
// instruction at a time. It is to end every turn where the interpreter does in every mode. Half of these
// rounds fill the RAM with small loops, most of them waits, for it to pass over: on a place in the RAM, on
// the blitter, on nothing, with turns long enough for many times round, and between turns the RAM written
// to from outside.
//
//   riscfuzz [rounds] [seed]

#include "jag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static u64 seed = 0x9e3779b97f4a7c15ull;

static u32 rnd(void) {
	seed ^= seed << 13;
	seed ^= seed >> 7;
	seed ^= seed << 17;
	return (u32) (seed >> 16);
}

// An instruction: any of the 64, with jumps kept from being a wait for an interrupt (which the
// recompiler passes over on purpose) and the commoner ones commoner.
static u16 instruction(void) {
	static const u8 common[] = { 0, 2, 3, 4, 6, 7, 9, 10, 11, 24, 25, 27, 30, 31, 34, 35, 38, 41, 43, 47, 49, 52, 53, 57 };
	u32 const code = rnd() % 3 ? common[rnd() % sizeof(common)] : rnd() & 63;
	u16 op = (u16) (code << 10 | (rnd() & 0x3ff));
	if (code == 53 && (op >> 5 & 31) == 31) {
		op &= (u16) ~(31u << 5);
	}
	return op;
}

struct Chip {
	const char* name;
	struct Risc* state;
	u32* ram;
	u32 base, size;
	void (*run)(u64 until);
	void (*interrupt)(u32 n);
	void (*flush)(void);
	void (*interpret)(bool on);
	void (*plain)(bool on);
	void (*write)(u32 a, u16 v, u16 mask);
	u32 interrupts;
};

static struct Jaguar start, after[8];
static u8 mode;     // the recompiler's this round: MODE_FAST or MODE_BALANCED
static bool plain;  // the interpreter's faster loop instead of the recompiler
static const struct Chip chips[2] = {
	{ "gpu", &jag.gpu, jag.gpuRam, 0xf03000, 0x1000, gpuRun, gpuInterrupt, gpuFlush, gpuInterpret, gpuPlain, gpuBusWrite16, 5 },
	{ "dsp", &jag.dsp, jag.dspRam, 0xf1b000, 0x2000, dspRun, dspInterrupt, dspFlush, dspInterpret, dspPlain, dspBusWrite16, 6 },
};

static void setUp(const struct Chip* c) {
	struct Risc* r = c->state;
	for (u32 i = 0; i < c->size / 4; i++) {
		c->ram[i] = (u32) instruction() << 16 | instruction();
	}
	for (u32 i = 0; i < 64; i++) {
		switch (rnd() % 6) {
		case 0: r->r[i] = rnd() & 0xff; break;
		case 1: r->r[i] = c->base + (rnd() & (c->size - 4)); break;       // its RAM
		case 2: r->r[i] = (c->base & 0xfff000) - 0xf00 + (rnd() & 0x1c); break;  // its registers
		case 3: r->r[i] = rnd() & 0x1ffffc; break;                        // main RAM
		case 4: r->r[i] = 0 - (rnd() & 0xff); break;
		default: r->r[i] = rnd() << 16 ^ rnd(); break;
		}
	}
	// Somewhere for interrupts to put the PC.
	r->r[31] = c->base + c->size - 0x100;
	if (!(rnd() % 8)) {
		// Now and then its own registers: a store there can stop it.
		r->r[31] = (c->base & 0xfff000) - 0xf00 + (rnd() & 0x1c) + 4;
	}
	r->bank = rnd() & 1 ? 32 : 0;
	r->flags = (r->bank ? RISC_REGPAGE : 0) | (rnd() & 0x1f0);
	r->fz = rnd() & 1;
	r->fc = rnd() & 1;
	r->fn = rnd() & 1;
	r->pc = c->base + 0x100 + (rnd() & 0x7fe);
	r->go = 1;
	r->hidata = rnd();
	r->mtxc = rnd() & 0x1f;
	r->mtxa = rnd() & 0xffc;
	r->divctrl = rnd() & 1;
	r->clock = jag.now;
}

// An instruction as a wait has them.
static u16 look(void) {
	static const u8 looks[] = { 41, 41, 41, 39, 40, 43, 44, 58, 59, 0, 2, 3, 3, 4, 7, 9, 9, 10, 13, 13, 24, 25, 30, 30, 31, 31, 31, 34, 34, 35, 37, 37, 57, 57 };
	return (u16) (looks[rnd() % sizeof(looks)] << 10 | (rnd() & 0xe7));
}

// The RAM filled with small loops, most of them with nothing in them that changes from one time round to
// the next, and registers for them to look with: at the RAM near them, and at the blitter's status.
static void setUpWaits(const struct Chip* c) {
	u32 const words = c->size / 2;
	u32 at = 0, before = 0;
	// Those that may store have no way to the blitter: a blit of any size at all, begun every round, never ends.
	bool const storing = rnd() % 2;
	while (at < words) {
		// (Some jump back to the loop before's start, which then has two jumps to it.)
		u32 const body = rnd() % 7, head = at - before < 12 && !(rnd() % 3) ? before : at;
		bool const any = storing && !(rnd() % 4);  // anything at all in this one
		u32 const start = at;
		bool const stores = storing && rnd() % 2;  // some of its instructions store
		bool const chain = !(rnd() % 3);  // moves among four registers, for one round to lead to the next
		for (u32 i = 0; i <= body + 1 && at < words; i++, at++) {
			u16 op = any ? instruction() : chain ? (u16) (34 << 10 | (rnd() & 0x63)) : look();
			// Some store, a count of the rounds among what they do.
			if (stores && !any && !(rnd() % 3)) {
				static const u8 kinds[] = { 45, 46, 47, 47, 47, 49, 50, 60, 61 };
				op = (u16) (rnd() % 2 ? kinds[rnd() % sizeof(kinds)] << 10 | (rnd() & 0x3ff) : (rnd() % 2 ? 3 : 7) << 10 | (rnd() & 0x3ff));
			}
			if (i == body) {
				static const u8 conditions[] = { 0, 0, 0, 1, 2, 4, 8, 5, 20, 24 };
				op = (u16) (53 << 10 | ((head - at - 1) & 31) << 5 | conditions[rnd() % sizeof(conditions)]);
			}
			u32* const l = &c->ram[at >> 1];
			*l = at & 1 ? (*l & 0xffff0000) | op : (*l & 0xffff) | (u32) op << 16;
		}
		// A count kept in the RAM, at the loop's start: loaded, added to, stored back (now and then elsewhere).
		if (stores && !any && body >= 3 && head == start && rnd() % 2) {
			u32 const n = rnd() & 31, m = rnd() & 31, to = rnd() % 8 ? m : rnd() & 31;
			u16 const kept[] = { (u16) (41 << 10 | m << 5 | n), (u16) ((rnd() % 2 ? 3 : 7) << 10 | (rnd() & 31) << 5 | n), (u16) (47 << 10 | to << 5 | n) };
			for (u32 i = 0; i < 3 && start + i < words; i++) {
				u32* const l = &c->ram[(start + i) >> 1];
				*l = (start + i) & 1 ? (*l & 0xffff0000) | kept[i] : (*l & 0xffff) | (u32) kept[i] << 16;
			}
		}
		before = head;
	}
	for (u32 i = 0; i < 64; i++) {
		if (rnd() % 4) {
			c->state->r[i] = c->base + (rnd() & (c->size - 4));
		} else if (rnd() % 2) {
			c->state->r[i] = c == &chips[0] && !storing ? 0xf02238 : rnd() & 0xff;
		}
	}
	c->state->r[31] = c->base + c->size - 0x100;
	jag.blit.busyUntil = jag.now + rnd() % 6000;
}

// What is done to the processor from outside before a turn: maybe an interrupt, maybe a long written,
// maybe the PC put back where it began, to come to the same waits again.
struct Outside {
	u32 interrupt;  // a bit
	bool write, back;
	u32 at, value;
};

static void fromOutside(const struct Chip* c, const struct Outside* o) {
	if (o->interrupt) {
		c->interrupt((u32) __builtin_ctz(o->interrupt));
	}
	if (o->write) {
		c->write(o->at, (u16) (o->value >> 16), 0xffff);
		c->write(o->at + 2, (u16) o->value, 0xffff);
	}
	if (o->back) {
		u32 const pc = c == &chips[0] ? start.gpu.pc : start.dsp.pc, at = c == &chips[0] ? 0xf02110 : 0xf1a110;
		c->write(at, (u16) (pc >> 16), 0xffff);
		c->write(at + 2, (u16) pc, 0xffff);
	}
}

// Where two runs part: both again from the start, the recompiler a block at a time and the interpreter
// up to each block's end, until they differ; the block that did it is printed as its words.
// Which part of the machine two states first differ in.
static void where(const struct Jaguar* a, const struct Jaguar* b) {
	static const struct { const char* name; size_t at; } parts[] = {
		{ "now", offsetof(struct Jaguar, now) }, { "event", offsetof(struct Jaguar, event) }, { "nextEvent", offsetof(struct Jaguar, nextEvent) },
		{ "cpu", offsetof(struct Jaguar, cpu) }, { "gpu", offsetof(struct Jaguar, gpu) }, { "dsp", offsetof(struct Jaguar, dsp) },
		{ "tom", offsetof(struct Jaguar, tom) }, { "blit", offsetof(struct Jaguar, blit) }, { "jerry", offsetof(struct Jaguar, jerry) },
		{ "cd", offsetof(struct Jaguar, cd) }, { "gpuRam", offsetof(struct Jaguar, gpuRam) }, { "dspRam", offsetof(struct Jaguar, dspRam) },
		{ "ram", offsetof(struct Jaguar, ram) },
	};
	const u8* x = (const u8*) a;
	const u8* y = (const u8*) b;
	int shown = 0;
	for (size_t i = 0; i < sizeof(*a) && shown < 6; i++) {
		if (x[i] != y[i]) {
			int part = 0;
			for (int j = 0; j < (int) (sizeof(parts) / sizeof(parts[0])); j++) {
				if (parts[j].at <= i) {
					part = j;
				}
			}
			printf("    %s + 0x%zx: %02x, %02x\n", parts[part].name, i - parts[part].at, x[i], y[i]);
			shown++;
		}
	}
}

static void narrow(const struct Chip* c, const u32* raised, const u64* times) {
	static struct Jaguar fast, slow;
	fast = start;
	slow = start;
	slow.mode = MODE_EXACT;
	int turn = 0;
	for (unsigned block = 0; block < 100000 && turn < 8; block++) {
		jag = fast;
		c->flush();
		if (c->state->clock >= times[turn]) {
			turn++;
			continue;
		}
		bool const first = !block || c->state->clock == (turn ? times[turn - 1] : start.now);
		if (first && raised[turn] && !(c->state->latch & raised[turn])) {
			c->interrupt((u32) __builtin_ctz(raised[turn]));
		}
		u32 const pc = c->state->pc;
		u64 const from = c->state->clock;
		c->run(c->state->clock + 1);
		fast = jag;
		u64 const to = c->state->clock;
		jag = slow;
		if (first && raised[turn] && !(c->state->latch & raised[turn])) {
			c->interrupt((u32) __builtin_ctz(raised[turn]));
		}
		static struct Jaguar before;
		before = jag;
		c->interpret(true);
		c->run(to);
		c->interpret(false);
		slow = jag;
		jag.mode = mode;
		if (memcmp(&jag, &fast, sizeof(jag))) {
			const struct Risc* a = c->state;
			const struct Risc* b = c == &chips[0] ? &fast.gpu : &fast.dsp;
			printf("  parted in the block at %06x (clock %llu to %llu; interpreter ends pc %06x clock %llu, recompiler pc %06x):", pc,
				(unsigned long long) from, (unsigned long long) to, a->pc, (unsigned long long) a->clock, b->pc);
			for (u32 at = pc; at < pc + 40 && at - c->base < c->size; at += 2) {
				u32 const word = start.gpuRam == NULL ? 0 : (c == &chips[0] ? fast.gpuRam : fast.dspRam)[(at - c->base) >> 2] >> (at & 2 ? 0 : 16) & 0xffff;
				printf(" %u:%u,%u", word >> 10, word >> 5 & 31, word & 31);
			}
			printf("\n");
			where(&jag, &fast);
			for (int i = 0; i < 64; i++) {
				if (a->r[i] != b->r[i]) {
					printf("    r%d (bank %d): %08x, %08x\n", i & 31, i >> 5, a->r[i], b->r[i]);
				}
			}
			printf("    flags z%u c%u n%u %05x latch %02x fw %u mac %u, z%u c%u n%u %05x latch %02x fw %u mac %u\n", a->fz, a->fc, a->fn, a->flags, a->latch,
				a->fw, a->mac, b->fz, b->fc, b->fn, b->flags, b->latch, b->fw, b->mac);
			// The interpreter's way through it.
			jag = before;
			c->interpret(true);
			printf("    at its start: flags %05x latch %02x fw %u mac %u bank %u\n", c->state->flags, c->state->latch, c->state->fw, c->state->mac, c->state->bank);
			while (c->state->clock < to) {
				u32 const at = c->state->pc;
				u32 const word = at - c->base < c->size ? c->ram[(at - c->base) >> 2] >> (at & 2 ? 0 : 16) & 0xffff : 0xffff;
				printf("    %06x %2u:%u,%u clock %llu\n", at, word >> 10, word >> 5 & 31, word & 31, (unsigned long long) c->state->clock);
				c->run(c->state->clock + 1);
			}
			c->interpret(false);
			return;
		}
	}
	printf("  (the runs didn't part a block at a time)\n");
}

int main(int argc, char** argv) {
	unsigned rounds = argc > 1 ? (unsigned) atoi(argv[1]) : 2000;
	if (argc > 2) {
		seed = strtoull(argv[2], NULL, 0) | 1;
	}
	jagInit();
	jagLoad(NULL, 0);
	unsigned bad = 0;
	u64 instructions = 0, plainTicks = 0;
	for (unsigned round = 0; round < 2 * rounds && bad < 5; round++) {
		const struct Chip* c = &chips[round & 1];
		plain = round >= rounds;
		mode = round & 2 ? MODE_BALANCED : MODE_FAST;
		// (In Fast the recompiler's turns run on past where they were to end, so what is written between them
		// comes at another time: its waits are gone round in Balanced.)
		bool const waits = (plain || mode == MODE_BALANCED) && (round & 4);
		u64 const roundSeed = seed;
		jagPower(false, mode);
		setUp(c);
		if (waits) {
			setUpWaits(c);
		}
		start = jag;
		u64 times[8], wanted[8];
		u32 raised[8];
		struct Outside outside[8];
		memset(outside, 0, sizeof(outside));
		// The recompiler's turns, or the faster loop's.
		c->plain(plain);
		c->flush();
		for (int turn = 0; turn < 8; turn++) {
			raised[turn] = rnd() % 3 ? 0 : 1u << rnd() % c->interrupts;
			outside[turn].interrupt = raised[turn];
			if (waits) {
				if (rnd() % 2) {
					outside[turn].interrupt = 0;
				}
				outside[turn].write = !(rnd() % 4);
				outside[turn].back = !(rnd() % 3);
				outside[turn].at = c->base + (rnd() & (c->size - 4));
				outside[turn].value = rnd();
				if (rnd() % 2) {
					// In the loop it is in, or near it.
					outside[turn].at = c->base + ((c->state->pc + 4 * (rnd() % 7) - 12) & (c->size - 4));
					outside[turn].value = (u32) look() << 16 | look();
				}
			}
			fromOutside(c, &outside[turn]);
			wanted[turn] = c->state->clock + 1 + rnd() % (waits && rnd() % 2 ? 4000 : 400);
			// The recompiler looks for waits where many turns end, so it is given many short ones.
			for (u64 part = c->state->clock + 24 + 8 * (round >> 3 & 7); waits && !plain && part < wanted[turn]; part += 24 + 8 * (round >> 3 & 7)) {
				c->run(part);
			}
			c->run(wanted[turn]);
			times[turn] = c->state->clock;
			after[turn] = jag;
		}
		*(plain ? &plainTicks : &instructions) += c->state->clock;
		c->plain(false);
		// The interpreter's, to the same times.
		jag = start;
		jag.mode = MODE_EXACT;
		c->interpret(true);
		for (int turn = 0; turn < 8; turn++) {
			fromOutside(c, &outside[turn]);
			// (Balanced: to where the turn was to end, so a turn the recompiler ran on past shows.)
			c->run(mode == MODE_FAST && !plain ? times[turn] : wanted[turn]);
			jag.mode = mode;
			if (memcmp(&jag, &after[turn], sizeof(jag))) {
				const struct Risc* a = c->state;
				const struct Risc* b = c == &chips[0] ? &after[turn].gpu : &after[turn].dsp;
				printf("%s round %u (seed 0x%llx) turn %d differs: interpreter pc %06x clock %llu, %s pc %06x clock %llu\n", c->name, round,
					(unsigned long long) roundSeed, turn, a->pc, (unsigned long long) a->clock, plain ? "faster loop" : "recompiler", b->pc, (unsigned long long) b->clock);
				for (int i = 0; i < 64; i++) {
					if (a->r[i] != b->r[i]) {
						printf("  r%d (bank %d): %08x, %08x\n", i & 31, i >> 5, a->r[i], b->r[i]);
					}
				}
				if (a->fz != b->fz || a->fc != b->fc || a->fn != b->fn || a->flags != b->flags || a->latch != b->latch) {
					printf("  flags z%u c%u n%u %05x latch %02x, z%u c%u n%u %05x latch %02x\n", a->fz, a->fc, a->fn, a->flags, a->latch, b->fz, b->fc, b->fn,
						b->flags, b->latch);
				}
				if (memcmp(jag.ram, after[turn].ram, sizeof(jag.ram))) {
					printf("  main RAM differs\n");
				}
				if (memcmp(jag.gpuRam, after[turn].gpuRam, sizeof(jag.gpuRam)) || memcmp(jag.dspRam, after[turn].dspRam, sizeof(jag.dspRam))) {
					printf("  local RAM differs\n");
				}
				c->interpret(false);
				if (!waits) {
					c->plain(plain);
					narrow(c, raised, times);
					c->plain(false);
				}
				bad++;
				break;
			}
			jag.mode = MODE_EXACT;
		}
		c->interpret(false);
	}
	printf("%u rounds, %llu ticks run, and %llu by the faster loop, %u differences\n", rounds, (unsigned long long) instructions,
		(unsigned long long) plainTicks, bad);
	return bad ? 1 : 0;
}
