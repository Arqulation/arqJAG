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
	u32 interrupts;
};

static struct Jaguar start, after[8];
static u8 mode;  // the recompiler's this round: MODE_FAST or MODE_BALANCED
static const struct Chip chips[2] = {
	{ "gpu", &jag.gpu, jag.gpuRam, 0xf03000, 0x1000, gpuRun, gpuInterrupt, gpuFlush, gpuInterpret, 5 },
	{ "dsp", &jag.dsp, jag.dspRam, 0xf1b000, 0x2000, dspRun, dspInterrupt, dspFlush, dspInterpret, 6 },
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
	u64 instructions = 0;
	for (unsigned round = 0; round < rounds && bad < 5; round++) {
		const struct Chip* c = &chips[round & 1];
		u64 const roundSeed = seed;
		mode = round & 2 ? MODE_BALANCED : MODE_FAST;
		jagPower(false, mode);
		setUp(c);
		start = jag;
		u64 times[8], wanted[8];
		u32 raised[8];
		// The recompiler's turns.
		c->flush();
		for (int turn = 0; turn < 8; turn++) {
			raised[turn] = rnd() % 3 ? 0 : 1u << rnd() % c->interrupts;
			if (raised[turn]) {
				c->interrupt((u32) __builtin_ctz(raised[turn]));
			}
			wanted[turn] = c->state->clock + 1 + rnd() % 400;
			c->run(wanted[turn]);
			times[turn] = c->state->clock;
			after[turn] = jag;
		}
		instructions += c->state->clock;
		// The interpreter's, to the same times.
		jag = start;
		jag.mode = MODE_EXACT;
		c->interpret(true);
		for (int turn = 0; turn < 8; turn++) {
			if (raised[turn]) {
				c->interrupt((u32) __builtin_ctz(raised[turn]));
			}
			// (Balanced: to where the turn was to end, so a turn the recompiler ran on past shows.)
			c->run(mode == MODE_FAST ? times[turn] : wanted[turn]);
			jag.mode = mode;
			if (memcmp(&jag, &after[turn], sizeof(jag))) {
				const struct Risc* a = c->state;
				const struct Risc* b = c == &chips[0] ? &after[turn].gpu : &after[turn].dsp;
				printf("%s round %u (seed 0x%llx) turn %d differs: interpreter pc %06x clock %llu, recompiler pc %06x clock %llu\n", c->name, round,
					(unsigned long long) roundSeed, turn, a->pc, (unsigned long long) a->clock, b->pc, (unsigned long long) b->clock);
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
				narrow(c, raised, times);
				bad++;
				break;
			}
			jag.mode = MODE_EXACT;
		}
		c->interpret(false);
	}
	printf("%u rounds, %llu ticks run, %u differences\n", rounds, (unsigned long long) instructions, bad);
	return bad ? 1 : 0;
}
