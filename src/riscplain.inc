/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The RISC processor without its recompiler, included by risc.inc: for hosts that give no memory for
// code (a64_code_alloc returns NULL there) and hosts the recompiler has no code for. Two things make it
// faster than an instruction at a time (Step), and neither changes what the processor does or when:
//
// Each instruction in the local RAM is worked out once (Word: its registers, its number, what it leaves
// in the pipeline and what the instruction after it waits for) and kept until the RAM under it is
// written to. PlainRun goes from one to the next, with the flags and the clock in the host's registers,
// and looks for interrupts only where compiled code does: after a store or a load that has asked for the
// run loop (Exit). A turn ends at the instruction the interpreter would end it at, in every mode.
//
// And a wait is passed over (IdleLook), with rules of its own, so that it is exact in every mode:
// a loop that reads nothing outside the local RAM but whether the blitter is done, stores nothing but the
// same numbers in the same places of the local RAM, and works nothing out from one round to the next but
// how many there have been (in a register or a long of the local RAM). Such a round takes the same ticks
// every time and leaves everything else as the round before left it, so the clock is moved on by whole
// rounds, and the counts with it.
enum {
	WORD_JUMP = 64,  // JUMP and JR, so that one look tells them and these from the rest:
	WORD_JR,
	WORD_NEW,       // not worked out yet, or written to since
	WORD_STEP,      // too near the RAM's end: the interpreter's
	WORD_STEP_NEEDED = 3,  // how near: a MOVEI's two words, or a jump's instruction after it
};
enum { NEEDS_TWO = 1, NEEDS_FLAGS = 2, NEEDS_MEM = 4 };
struct RISC_NAME(Word) {
	u8 kind;    // the instruction's number, or one of the above
	u8 n, m;
	u8 length;  // in words
	u8 stall;   // what the instruction after it waits for it
	u8 needs;   // what it waits for besides the registers it reads (Stall)
	u8 when;    // a jump: which of the flags' eight states it is taken in
	u8 misses;  // a jump: how often in a row it was looked at as a wait's and wasn't one
	u32 number; // its number as it is used: a quick one, a MOVEI's, a relative jump's target
	u32 reads;  // the registers it reads, a bit each
	u32 pend;
	u32 least;  // a jump: the ticks left in a turn it is worth looking at with
	u32 leave;  // how many times more it is left alone first
	u32 spare;  // (32 bytes in all, a shift to find)
};
static struct RISC_NAME(Word) RISC_NAME(Words)[RISC_RAM_SIZE >> 1];
static bool RISC_NAME(WordsKnown);  // Words has been set up

// A loop found to be a wait, kept by the jump that ends it.
enum { LOOPS = 64, LOOP_STEPS = 32, LOOP_FAR = 64, LOOP_COUNTS = 2, LOOP_STORES = 4, LOOP_PLACES = 16, LOOP_MISSES = 10 };
struct RISC_NAME(Loop) {
	u32 at;      // the jump's word
	u32 made;    // CodeChanges when it was looked at
	u32 ticks;   // a round's
	u8 rounds;   // how many go by before each is like the one before (0: none kept here)
	u8 steps;    // the instructions in a round, a jump taken and the one after it as one
	u8 counts;   // registers that only count the rounds: which, and by how much
	bool blitter;  // it reads whether the blitter is done
	u8 count[LOOP_COUNTS];
	i8 by[LOOP_COUNTS];
	bool kept[LOOP_COUNTS];  // it is loaded from where it is stored: the count is the RAM's
	u16 way[LOOP_STEPS];  // the words a round goes by
	u32 ops[LOOP_STEPS];  // and what was in each and the one after it as it was learned
	bool stores;          // it stores, in the local RAM:
	u8 tallies;           // the longs a round's count is stored in: which, and by how much it goes up
	u16 tally[LOOP_STORES];
	i8 tallyBy[LOOP_STORES];
};
static struct RISC_NAME(Loop) RISC_NAME(Loops)[LOOPS];
static u32 RISC_NAME(CodeChanges);  // writes to words worked out
// The wait the processor was in when its last turn ended, and Touched then: NULL for none.
static const struct RISC_NAME(Loop)* RISC_NAME(Idle);
static u32 RISC_NAME(IdleTouched);

static void RISC_NAME(PlainFlush)(void) {
	u32 const words = RISC_RAM_SIZE >> 1;
	for (u32 i = 0; i < words; i++) {
		RISC_NAME(Words)[i].kind = i + WORD_STEP_NEEDED < words ? WORD_NEW : WORD_STEP;
	}
	for (u32 i = 0; i < RISC_RAM_SIZE >> 2; i++) {
		RISC_NAME(Code)[i] &= (u8) ~CODE_PLAIN;
	}
	RISC_NAME(WordsKnown) = true;
	RISC_NAME(CodeChanges)++;
	RISC_NAME(Idle) = NULL;
	memset(RISC_NAME(Loops), 0, sizeof(RISC_NAME(Loops)));
}

// Long i of the RAM written to: what was worked out from it forgotten. An instruction depends on its own
// word and the three after it (a MOVEI's number and the instruction that follows it).
static void RISC_NAME(PlainForget)(u32 i) {
	u32 const words = RISC_RAM_SIZE >> 1, from = 2 * i < WORD_STEP_NEEDED ? 0 : 2 * i - WORD_STEP_NEEDED;
	for (u32 at = from; at < 2 * i + 2 && at + WORD_STEP_NEEDED < words; at++) {
		RISC_NAME(Words)[at].kind = WORD_NEW;
	}
	RISC_NAME(Code)[i] &= (u8) ~CODE_PLAIN;
	RISC_NAME(CodeChanges)++;
}

static inline u32 RISC_NAME(WordAt)(u32 i) {
	return RISC_RAM[i >> 1] >> (i & 1 ? 0 : 16) & 0xffff;
}

static NOINLINE void RISC_NAME(WordLearn)(struct RISC_NAME(Word)* w) {
	u32 const i = (u32) (w - RISC_NAME(Words)), op = RISC_NAME(WordAt)(i), code = op >> 10;
	u32 const n = op & 31, m = op >> 5 & 31, quick = m ? m : 32, uses = RISC_NAME(Uses)[code];
	bool const readN = uses & RISC_RN, readM = uses & RISC_RM, read14 = uses & RISC_R14, read15 = uses & RISC_R15;
	w->kind = (u8) code;
	w->n = (u8) n;
	w->m = (u8) m;
	w->length = code == 38 ? 3 : 1;
	w->pend = RISC_NAME(Pend)(op);
	w->stall = (u8) RISC_NAME(Stall)(w->pend, RISC_NAME(WordAt)(i + w->length));
	w->needs = (u8) ((readN + readM + read14 + read15 >= 2 ? NEEDS_TWO : 0) |
		((uses & RISC_USEF) || ((uses & RISC_JMP) && n) ? NEEDS_FLAGS : 0) | (uses & RISC_MEM ? NEEDS_MEM : 0));
	w->reads = (u32) readN << n | (u32) readM << m | (u32) read14 << 14 | (u32) read15 << 15;
	w->number = quick;
	w->least = w->leave = 0;
	w->misses = 0;
	switch (code) {
	case 31: w->number = (u32) ((i32) (m << 27) >> 27); break;
	case 38: w->number = RISC_NAME(WordAt)(i + 1) | RISC_NAME(WordAt)(i + 2) << 16; break;
	case 43:
	case 44:
	case 49:
	case 50: w->number = 4 * quick; break;
	case 52:
	case 53: {
		w->kind = code == 52 ? WORD_JUMP : WORD_JR;
		w->when = 0;
		for (u32 flags = 0; flags < 8; flags++) {
			u32 const z = flags & 1, flag = n & 16 ? flags >> 2 : flags >> 1 & 1;
			if (!((n & 1 && z) || (n & 2 && !z) || (n & 4 && flag) || (n & 8 && !flag))) {
				w->when |= (u8) (1u << flags);
			}
		}
		if (code == 53) {
			w->number = RISC_RAM_BASE + 2 * (i + 1 + (u32) ((i32) (op << 22) >> 27));
		}
		break;
	}
	default: break;
	}
	for (u32 at = i; at <= i + WORD_STEP_NEEDED; at++) {
		RISC_NAME(Code)[at >> 1] |= CODE_PLAIN;
	}
}

// ---- Waits

// What an instruction reads and writes, a bit each: the registers, and from bit 32 the Z, C and N flags.
enum { BIT_Z = 32, BIT_C = 33, BIT_N = 34 };
static u64 RISC_NAME(ReadBits)(u32 op) {
	u32 const code = op >> 10, n = op & 31, uses = RISC_NAME(Uses)[code];
	u64 bits = (u64) (uses & RISC_USEF ? 1 : 0) << BIT_C;
	if (uses & RISC_JMP) {
		bits |= (u64) (n & 3 ? 1 : 0) << BIT_Z | (u64) (n & 12 ? 1 : 0) << (n & 16 ? BIT_N : BIT_C);
	}
	return bits | (uses & RISC_RN ? 1u << n : 0) | (uses & RISC_RM ? 1u << (op >> 5 & 31) : 0) | (uses & RISC_R14 ? 1u << 14 : 0) |
		(uses & RISC_R15 ? 1u << 15 : 0);
}

static u64 RISC_NAME(WriteBits)(u32 op) {
	u32 const code = op >> 10, uses = RISC_NAME(Uses)[code];
	u64 bits = uses & (RISC_WB | RISC_LD) ? 1u << (op & 31) : 0;
	if (uses & RISC_SETF) {
		bits |= 1ull << BIT_Z | (u64) (code != 13) << BIT_N;
		if (code <= 8 || (code >= 22 && code <= 31) || (RISC_DSP && (code == 32 || code == 63))) {
			bits |= 1ull << BIT_C;
		}
	}
	return bits;
}

// A store, but of a phrase. A wait may have some: the same number to the same place every round, or how
// many rounds there have been (PlaceNote looks at where).
static bool RISC_NAME(StoresLong)(u32 code) {
	return (code >= 45 && code <= 47) || code == 49 || code == 50 || code == 60 || code == 61;
}

static bool RISC_NAME(LoadsLong)(u32 code) {
	return code == 41 || code == 43 || code == 44 || code == 58 || code == 59;
}

// The registers a store works its address out from.
static u64 RISC_NAME(PlaceBits)(u32 op) {
	u32 const code = op >> 10;
	return (code != 49 && code != 50 ? 1u << (op >> 5 & 31) : 0) | (code == 49 || code == 60 ? 1u << 14 : 0) |
		(code == 50 || code == 61 ? 1u << 15 : 0);
}

// Whether a wait may have it: not those that store a phrase, multiply and add up, divide, write the other
// bank or a register that isn't in either, or take their time from a register.
static bool RISC_NAME(Waits)(u32 code) {
	return !((code >= 18 && code <= 21) || code == 36 || (!RISC_DSP && (code == 42 || code == 48)) || code == 54);
}

// Goes round once from the PC, noting the way, and works out from the instructions gone by whether every
// round that goes that way will come to be like the one before. A register's value or a flag written
// in the round isn't known as it begins, and is known once an instruction that reads only known ones
// has written it; from the first round that reads nothing unknown on, every round does the same, the
// jumps in it too. A register that only an ADDQT or SUBQT touches just counts the rounds.
// false: it isn't a wait, or (*early) the turn was over first.
static bool RISC_NAME(LoopLearn)(struct RISC_NAME(Loop)* l, u32 at, u64 until, bool* early) {
	u32 const head = CHIP.pc;
	*l = (struct RISC_NAME(Loop)) { .at = at, .made = RISC_NAME(CodeChanges) };
	RISC_NAME(Idle) = NULL;
	u16 ops[2 * LOOP_STEPS];
	u32 count = 0;
	do {
		*early = CHIP.clock >= until;
		if (*early || l->steps == LOOP_STEPS || !RISC_NAME(InRam)(CHIP.pc) || !RISC_NAME(InRam)(CHIP.pc + 2)) {
			return false;
		}
		u32 const word = (CHIP.pc - RISC_RAM_BASE) >> 1, op = RISC_NAME(WordAt)(word), code = op >> 10;
		if (!RISC_NAME(Waits)(code)) {
			return false;
		}
		l->ops[l->steps] = op << 16 | RISC_NAME(WordAt)(word + 1);
		l->way[l->steps++] = (u16) word;
		ops[count++] = (u16) op;
		if ((code == 52 || code == 53) && RISC_NAME(Condition)(op & 31)) {
			u32 const slot = RISC_NAME(WordAt)(word + 1);
			if (!RISC_NAME(Waits)(slot >> 10) || slot >> 10 == 52 || slot >> 10 == 53) {
				return false;
			}
			ops[count++] = (u16) slot;
		}
		RISC_NAME(Step)();
		// (A store the run loop has to see to: its own flags or control register, or code.)
		if (RISC_NAME(Exit)) {
			return false;
		}
	} while (CHIP.pc != head);
	// By another jump back to the same place: that one will be looked at in its turn. (The first round's
	// ticks would be told by what this one left in the pipeline.)
	if (l->way[l->steps - 1] != at) {
		return false;
	}
	u64 reads = 0, writes = 0, twice = 0, adds = 0;
	for (u32 i = 0; i < count; i++) {
		u32 const code = ops[i] >> 10;
		u64 const written = RISC_NAME(WriteBits)(ops[i]);
		bool const add = code == 3 || code == 7;
		bool const store = RISC_NAME(StoresLong)(code);
		l->stores |= store;
		reads |= add ? 0 : store ? RISC_NAME(PlaceBits)(ops[i]) : RISC_NAME(ReadBits)(ops[i]);
		adds |= add ? written : 0;
		twice |= writes & written;
		writes |= written;
	}
	u64 counts = adds & ~twice & ~reads;
	// A count kept in the RAM: loaded, added to and stored back (PlaceNote sees that it is to the same
	// place), its register used for nothing else.
	u64 kept = 0;
	for (u32 i = 0; l->stores && i < count; i++) {
		u32 const n = ops[i] & 31;
		if (!RISC_NAME(StoresLong)(ops[i] >> 10) || (reads >> n & 1)) {
			continue;
		}
		u32 step = 0;  // loaded, added to, stored
		for (u32 k = 0; k < count; k++) {
			u32 const other = ops[k] >> 10;
			bool const store = RISC_NAME(StoresLong)(other);
			if ((ops[k] & 31) != n || !((RISC_NAME(WriteBits)(ops[k]) >> n & 1) || store)) {
				continue;
			}
			bool const next = step == 0 ? RISC_NAME(LoadsLong)(other) : step == 1 ? other == 3 || other == 7 : step == 2 && store;
			step = next ? step + 1 : 4;
		}
		kept |= step == 3 ? 1ull << n : 0;
	}
	counts |= kept;
	for (u32 i = 0; i < count; i++) {
		u32 const m = ops[i] >> 5 & 31, by = m ? m : 32;
		if ((ops[i] >> 10 == 3 || ops[i] >> 10 == 7) && (RISC_NAME(WriteBits)(ops[i]) & counts)) {
			if (l->counts == LOOP_COUNTS) {
				return false;
			}
			l->count[l->counts] = (u8) (ops[i] & 31);
			l->kept[l->counts] = kept >> (ops[i] & 31) & 1;
			l->by[l->counts++] = (i8) (ops[i] >> 10 == 3 ? by : 0 - by);
		}
	}
	u64 unknown = writes & ~counts;
	bool alike = false;
	u8 rounds = 0;
	while (!alike && rounds < 4) {
		alike = true;
		rounds++;
		for (u32 i = 0; i < count; i++) {
			u64 const written = RISC_NAME(WriteBits)(ops[i]);
			// (A count isn't among the unknown, but where one is loaded from may be.)
			bool const known = !(RISC_NAME(ReadBits)(ops[i]) & unknown);
			alike = alike && known;
			if (written & counts) {
				continue;
			}
			unknown = known ? unknown & ~written : unknown | written;
		}
	}
	if (!alike) {
		return false;
	}
	l->rounds = rounds;
	for (u32 i = 0; i < l->steps; i++) {
		// (A word, a MOVEI's number or the instruction after a jump.)
		for (u32 word = l->way[i]; word <= l->way[i] + 2u && word < RISC_RAM_SIZE >> 1; word++) {
			RISC_NAME(Code)[word >> 1] |= CODE_PLAIN;
		}
	}
	return true;
}

// The places in the local RAM a round loads from and stores to, as it is gone round.
struct RISC_NAME(Places) {
	u32 loads, stores;
	u16 load[LOOP_PLACES], store[LOOP_STORES];
	u16 keep[LOOP_COUNTS];  // where a count kept is loaded from
};

// The instruction op, about to be done, is noted if it loads or stores. false: the round can't be passed
// over, for where it stores: anywhere but the local RAM, or over code.
static bool RISC_NAME(PlaceNote)(struct RISC_NAME(Loop)* l, struct RISC_NAME(Places)* p, u32 op) {
	u32 const code = op >> 10, n = op & 31, m = op >> 5 & 31;
	u32 a;
	switch (code) {
	case 39: case 40: case 41: case 45: case 46: case 47: a = REG(m); break;
	case 43: case 49: a = REG(14) + 4 * (m ? m : 32); break;
	case 44: case 50: a = REG(15) + 4 * (m ? m : 32); break;
	case 58: case 60: a = REG(14) + REG(m); break;
	case 59: case 61: a = REG(15) + REG(m); break;
	default: return true;
	}
	bool const here = RISC_NAME(InRam)(a);
	u16 const at = here ? (u16) RAM_INDEX(a) : 0;
	if (!RISC_NAME(StoresLong)(code)) {
		// (One from outside is for Strayed to tell.)
		for (u32 i = 0; i < l->counts; i++) {
			if (l->kept[i] && l->count[i] == n) {
				p->keep[i] = at;
				return here;
			}
		}
		if (here && p->loads == LOOP_PLACES) {
			return false;
		}
		if (here) {
			p->load[p->loads++] = at;
		}
		return true;
	}
	if (!here || (RISC_NAME(Code)[at] && RISC_RAM[at] != REG(n)) || p->stores == LOOP_STORES) {
		return false;
	}
	// Nor over the wait itself, even with what is there: not all of it need be marked as code.
	for (u32 i = 0; i < l->steps; i++) {
		u32 const kind = l->ops[i] >> 26, more = kind == 38 ? 2 : kind == 52 || kind == 53 ? 1 : 0;
		if (at >= l->way[i] >> 1 && at <= (l->way[i] + more) >> 1) {
			return false;
		}
	}
	p->store[p->stores++] = at;
	for (u32 i = 0; i < l->counts; i++) {
		if (l->count[i] == n) {
			if (RISC_NAME(Code)[at] || (l->kept[i] && p->keep[i] != at)) {
				return false;
			}
			l->tally[l->tallies] = at;
			l->tallyBy[l->tallies++] = l->by[i];
		}
	}
	return true;
}

// Whether no place stored to is loaded from or stored to again in the round.
static bool RISC_NAME(PlacesApart)(const struct RISC_NAME(Places)* p) {
	for (u32 i = 0; i < p->stores; i++) {
		for (u32 k = 0; k < p->loads; k++) {
			if (p->load[k] == p->store[i]) {
				return false;
			}
		}
		for (u32 k = 0; k < i; k++) {
			if (p->store[k] == p->store[i]) {
				return false;
			}
		}
	}
	return true;
}

// The clock moved on by the wait's whole rounds that end before until, and before the blitter is done if
// that is waited for. false: it isn't known to go on to the end of the turn.
static bool RISC_NAME(IdleSkip)(const struct RISC_NAME(Loop)* l, u64 until) {
	u64 end = until - 1;
	bool on = true;
	if (l->blitter) {
		// (The turn's last instruction may begin before until and read the blitter a little after.)
		on = jag.blit.busyUntil > until + 16;
		if (jag.blit.busyUntil <= CHIP.clock) {
			return false;
		}
		end = on ? end : jag.blit.busyUntil - 1 < end ? jag.blit.busyUntil - 1 : end;
	}
	if (end > CHIP.clock) {
		u64 const rounds = (end - CHIP.clock) / l->ticks;
		CHIP.clock += rounds * l->ticks;
		for (u32 i = 0; i < l->counts; i++) {
			REG(l->count[i]) += (u32) rounds * (u32) (i32) l->by[i];
		}
		for (u32 i = 0; i < l->tallies; i++) {
			RISC_RAM[l->tally[i]] += (u32) rounds * (u32) (i32) l->tallyBy[i];
		}
	}
	return on;
}

// The jump w wasn't a wait's this time. A wait is often come to first as it is over, so it is looked at
// again, but after twice as many times round for each time in a row.
static void RISC_NAME(LoopMiss)(struct RISC_NAME(Word)* w) {
	w->misses += w->misses < LOOP_MISSES;
	w->leave = 1u << w->misses;
}

// The jump w has just been made, back to what may be the start of a wait. The rounds until each is like
// the one before are gone round an instruction at a time, and those after passed over.
static NOINLINE void RISC_NAME(IdleLook)(struct RISC_NAME(Word)* w, u64 until) {
	u32 const at = (u32) (w - RISC_NAME(Words)), head = CHIP.pc;
	struct RISC_NAME(Loop)* l = &RISC_NAME(Loops)[at % LOOPS];
	u64 const begun = CHIP.clock;
	bool early = false;
	RISC_NAME(Strayed) = 0;
	if (!l->rounds || l->at != at || l->made != RISC_NAME(CodeChanges) || l->way[0] != (head - RISC_RAM_BASE) >> 1) {
		if (!RISC_NAME(LoopLearn)(l, at, until, &early)) {
			l->rounds = 0;
			if (early) {
				// Not looked at again with as little time.
				w->least = (u32) (until - begun);
			} else {
				RISC_NAME(LoopMiss)(w);
			}
			return;
		}
	}
	u64 from = CHIP.clock;
	struct RISC_NAME(Places) places = { 0 }, before;
	bool told = true;
	RISC_NAME(Idle) = NULL;
	for (u32 round = 0; round < l->rounds; round++) {
		from = CHIP.clock;
		RISC_NAME(Strayed) = 0;
		before = places;
		places.loads = places.stores = 0;
		l->tallies = 0;
		for (u32 step = 0; step < l->steps; step++) {
			// (Another way gone: the wait is over.)
			if (CHIP.clock >= until || CHIP.pc != RISC_RAM_BASE + 2u * l->way[step]) {
				return;
			}
			if (l->stores) {
				u32 const word = l->way[step], op = RISC_NAME(WordAt)(word), code = op >> 10;
				// (The round it was learned from may have stored over it.)
				told = told && l->ops[step] == (op << 16 | RISC_NAME(WordAt)(word + 1));
				told = told && RISC_NAME(PlaceNote)(l, &places, op);
				if ((code == 52 || code == 53) && RISC_NAME(Condition)(op & 31)) {
					told = told && RISC_NAME(PlaceNote)(l, &places, RISC_NAME(WordAt)(word + 1));
				}
			}
			RISC_NAME(Step)();
			if (RISC_NAME(Exit)) {
				RISC_NAME(LoopMiss)(w);
				return;
			}
		}
		if (CHIP.pc != head) {
			return;
		}
		// In every round, not the last alone: what one of them stored elsewhere, a later one may load.
		if (l->stores) {
			told = told && RISC_NAME(PlacesApart)(&places) && (!round || !memcmp(places.store, before.store, places.stores * sizeof(places.store[0])));
		}
	}
	if ((RISC_NAME(Strayed) & STRAYED_FAR) || !told) {
		RISC_NAME(LoopMiss)(w);
		return;
	}
	w->misses = 0;
	l->blitter = RISC_NAME(Strayed) & STRAYED_BLITTER;
	l->ticks = (u32) (CHIP.clock - from);
	w->least = (l->rounds + 1u) * l->ticks;
	if (CHIP.clock < until && RISC_NAME(IdleSkip)(l, until)) {
		RISC_NAME(Idle) = l;
		RISC_NAME(IdleTouched) = RISC_NAME(Touched);
	}
}

// A turn begun in the wait the last one ended in, if nothing outside has changed the processor since.
static void RISC_NAME(IdleTurn)(u64 until) {
	const struct RISC_NAME(Loop)* const l = RISC_NAME(Idle);
	if (RISC_NAME(Touched) != RISC_NAME(IdleTouched) || CHIP.clock >= until || !RISC_NAME(IdleSkip)(l, until)) {
		if (CHIP.clock < until || RISC_NAME(Touched) != RISC_NAME(IdleTouched)) {
			RISC_NAME(Idle) = NULL;
		}
	}
}

// ---- Running

struct RISC_NAME(Now) {
	u32 z, c, n;
	u64 clock;
};

// Stall, from what WordLearn has worked out.
static inline u32 RISC_NAME(WordStall)(u32 pend, const struct RISC_NAME(Word)* w) {
	u32 const ld = pend >> 8 & 63, wb = pend & 63;
	if (ld && (w->reads >> (ld - 1) & 1)) {
		return 2;
	}
	if (wb && ((w->needs & NEEDS_TWO) || (w->reads >> (wb - 1) & 1))) {
		return 1;
	}
	return ((pend & RISC_PEND_FLAGS) && (w->needs & NEEDS_FLAGS)) || ((pend & RISC_PEND_MEM) && (w->needs & NEEDS_MEM));
}

// The processor as the interpreter would have it while it does w, for a function called from there.
static inline void RISC_NAME(PlainStore)(const struct RISC_NAME(Now)* s, const struct RISC_NAME(Word)* w) {
	CHIP.fz = s->z;
	CHIP.fc = s->c;
	CHIP.fn = s->n;
	CHIP.clock = s->clock;
	CHIP.pc = RISC_RAM_BASE + 2 * ((u32) (w - RISC_NAME(Words)) + w->length);
}

#define PLAIN_ZN(v) (s->z = (v) == 0, s->n = (v) >> 31)

// An instruction other than a jump, of the kind given (w's), as Exec does it. true: it has asked for the run loop, and the
// processor is as the instruction left it.
static inline ALWAYS_INLINE bool RISC_NAME(PlainDo)(const struct RISC_NAME(Word)* w, u32 kind, u32* r, struct RISC_NAME(Now)* s) {
	u32 const n = w->n, m = w->m, number = w->number;
	u32 d = r[n], v, res, a, size;
	s->clock += RISC_T_WRITE;
	switch (kind) {
	case 0:  // ADD
		res = d + r[m];
		s->c = res < d;
		break;
	case 1: {  // ADDC
		u64 const sum = (u64) d + r[m] + s->c;
		res = (u32) sum;
		s->c = (u32) (sum >> 32);
		break;
	}
	case 2:  // ADDQ
		res = d + number;
		s->c = res < d;
		break;
	case 3:  // ADDQT
		r[n] = d + number;
		return false;
	case 4:  // SUB
		v = r[m];
		res = d - v;
		s->c = v > d;
		break;
	case 5: {  // SUBC
		u64 const take = (u64) r[m] + s->c;
		res = (u32) (d - take);
		s->c = take > d;
		break;
	}
	case 6:  // SUBQ
		res = d - number;
		s->c = number > d;
		break;
	case 7:  // SUBQT
		r[n] = d - number;
		return false;
	case 8:  // NEG
		res = 0u - d;
		s->c = d != 0;
		break;
	case 9: res = d & r[m]; break;    // AND
	case 10: res = d | r[m]; break;   // OR
	case 11: res = d ^ r[m]; break;   // XOR
	case 12: res = ~d; break;         // NOT
	case 13:  // BTST
		s->z = !(d >> m & 1);
		return false;
	case 14: res = d | 1u << m; break;     // BSET
	case 15: res = d & ~(1u << m); break;  // BCLR
	case 16: res = (u32) (u16) r[m] * (u16) d; break;                  // MULT
	case 17: res = (u32) ((i32) (i16) r[m] * (i16) d); break;          // IMULT
	case 18:  // IMULTN
		res = (u32) ((i32) (i16) r[m] * (i16) d);
		CHIP.acc = (i32) res;
		PLAIN_ZN(res);
		return false;
	case 19:  // RESMAC
		r[n] = (u32) CHIP.acc;
		return false;
	case 20:  // IMACN
		CHIP.acc += (i32) (i16) r[m] * (i16) d;
#if RISC_DSP
		CHIP.acc = RISC_NAME(Acc40)(CHIP.acc);
#endif
		return false;
	case 22:  // ABS
		s->c = d >> 31;
		res = s->c ? 0u - d : d;
		r[n] = res;
		s->z = res == 0;
		s->n = 0;
		return false;
	case 23: {  // SH
		i32 const count = (i32) r[m];
		res = count < 0 ? (count <= -32 ? 0 : d << -count) : count >= 32 ? 0 : d >> count;
		s->c = count < 0 ? d >> 31 : d & 1;
		break;
	}
	case 24:  // SHLQ
		res = d << (32 - number);
		s->c = d >> 31;
		break;
	case 25:  // SHRQ
		res = number == 32 ? 0 : d >> number;
		s->c = d & 1;
		break;
	case 26: {  // SHA
		i32 const count = (i32) r[m];
		res = count < 0 ? (count <= -32 ? 0 : d << -count) : (u32) ((i32) d >> (count >= 32 ? 31 : count));
		s->c = count < 0 ? d >> 31 : d & 1;
		break;
	}
	case 27:  // SHARQ
		res = (u32) ((i32) d >> (number == 32 ? 31 : number));
		s->c = d & 1;
		break;
	case 28:    // ROR
	case 29: {  // RORQ
		u32 const count = (kind == 28 ? r[m] : number) & 31;
		res = d >> count | d << (-count & 31);
		s->c = d >> 31;
		break;
	}
	case 30:  // CMP
		v = r[m];
		res = d - v;
		s->c = v > d;
		PLAIN_ZN(res);
		return false;
	case 31:  // CMPQ
		res = d - number;
		s->c = number > d;
		PLAIN_ZN(res);
		return false;
#if !RISC_DSP
	case 32: res = (i32) d < 0 ? 0 : d > 0xff ? 0xff : d; break;      // SAT8
	case 33: res = (i32) d < 0 ? 0 : d > 0xffff ? 0xffff : d; break;  // SAT16
#endif
	case 34:  // MOVE
		r[n] = r[m];
		return false;
	case 35:  // MOVEQ
		r[n] = m;
		return false;
	case 36:  // MOVETA
		CHIP.r[(CHIP.bank ^ 32) + n] = r[m];
		return false;
	case 37:  // MOVEFA
		r[n] = CHIP.r[(CHIP.bank ^ 32) + m];
		return false;
	case 38:  // MOVEI
		s->clock += RISC_T_MOVEI - RISC_T_WRITE;
		r[n] = number;
		return false;
	case 39:  // LOADB
	case 40:  // LOADW
	case 41:  // LOAD
		a = r[m];
		size = w->kind - 39u;
		goto load;
	case 43:  // LOAD (R14+n)
	case 44:  // LOAD (R15+n)
		s->clock += 2;
		a = r[w->kind - 29] + number;
		size = 2;
		goto load;
	case 58:  // LOAD (R14+Rm)
	case 59:  // LOAD (R15+Rm)
		s->clock += 2;
		a = r[w->kind - 44] + r[m];
		size = 2;
	load:
		if (LIKELY(RISC_NAME(InRam)(a))) {
			r[n] = RISC_RAM[RAM_INDEX(a)];
			return false;
		}
		RISC_NAME(PlainStore)(s, w);
		r[n] = RISC_NAME(LoadOut)(a, size);
		s->clock = CHIP.clock;
		return RISC_NAME(Exit);
	case 45:  // STOREB
	case 46:  // STOREW
	case 47:  // STORE
		a = r[m];
		size = w->kind - 45u;
		goto store;
	case 49:  // STORE (R14+n)
	case 50:  // STORE (R15+n)
		s->clock += 1;
		a = r[w->kind - 35] + number;
		size = 2;
		goto store;
	case 60:  // STORE (R14+Rm)
	case 61:  // STORE (R15+Rm)
		s->clock += 1;
		a = r[w->kind - 46] + r[m];
		size = 2;
	store:
		if (LIKELY(RISC_NAME(InRam)(a) && !RISC_NAME(Code)[RAM_INDEX(a)])) {
			RISC_RAM[RAM_INDEX(a)] = d;
			return false;
		}
		RISC_NAME(PlainStore)(s, w);
		RISC_NAME(Store)(a, d, size);
		s->clock = CHIP.clock;
		return RISC_NAME(Exit);
	case 51:  // MOVE PC
		r[n] = RISC_RAM_BASE + 2 * (u32) (w - RISC_NAME(Words));
		return false;
	case 57:  // NOP
		return false;
	default:
		// The rest, and a jump in another's delay slot, as the interpreter has them; it counts their ticks itself.
		s->clock -= RISC_T_WRITE;
		RISC_NAME(PlainStore)(s, w);
		RISC_NAME(Exec)(RISC_NAME(WordAt)((u32) (w - RISC_NAME(Words))));
		s->clock = CHIP.clock;
		s->z = CHIP.fz;
		s->c = CHIP.fc;
		s->n = CHIP.fn;
		return RISC_NAME(Exit);
	}
	r[n] = res;
	PLAIN_ZN(res);
	return false;
}

static inline bool RISC_NAME(WordMac)(const struct RISC_NAME(Word)* w) {
	return w->kind == 18 || w->kind == 20;
}

// Runs from the PC, in the local RAM, until the turn is over, or something needs the run loop, or the
// next instruction is the interpreter's. false: the first one is.
static bool RISC_NAME(PlainRun)(u64 until) {
	if (UNLIKELY(!RISC_NAME(WordsKnown))) {
		RISC_NAME(PlainFlush)();
	}
	struct RISC_NAME(Word)* w = &RISC_NAME(Words)[(CHIP.pc - RISC_RAM_BASE) >> 1];
	if (w->kind == WORD_NEW) {
		RISC_NAME(WordLearn)(w);
	}
	if (w->kind == WORD_STEP) {
		return false;
	}
	RISC_NAME(Exit) = 0;
	u32* r = &REG(0);
	const struct RISC_NAME(Word)* last = w;  // the instruction done last
	struct RISC_NAME(Now) now = { CHIP.fz & 1, CHIP.fc & 1, CHIP.fn & 1, CHIP.clock + RISC_NAME(WordStall)(CHIP.pend, w) };
	u32 pc;
	// Each kind of instruction has the loop's end and the way on to the next one's kind to itself, which
	// is what makes this faster than one switch: PlainDo is compiled into it for that kind alone.
#define PLAIN_KINDS(X) \
	X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) X(16) X(17) X(18) X(19) X(20) X(21) \
	X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31) X(32) X(33) X(34) X(35) X(36) X(37) X(38) X(39) X(40) X(41) \
	X(42) X(43) X(44) X(45) X(46) X(47) X(48) X(49) X(50) X(51) X(54) X(55) X(56) X(57) X(58) X(59) X(60) X(61) X(62) X(63)
#define PLAIN_PLACE(k) [k] = &&kind##k,
	static const void* const places[] = {
		PLAIN_KINDS(PLAIN_PLACE)
		[WORD_JUMP] = &&other, [WORD_JR] = &&other, [WORD_NEW] = &&other, [WORD_STEP] = &&other,
	};
#undef PLAIN_PLACE
#define PLAIN_KIND(k) \
	kind##k: \
		if (RISC_NAME(PlainDo)(w, k, r, &now)) { \
			goto asked; \
		} \
		last = w; \
		w += k == 38 ? 3 : 1; \
		if (now.clock >= until) { \
			goto over; \
		} \
		now.clock += last->stall; \
		goto *places[w->kind];
	for (;;) {
		goto *places[w->kind];
		PLAIN_KINDS(PLAIN_KIND)
#undef PLAIN_KIND
#undef PLAIN_KINDS
	other:
		{
			if (w->kind == WORD_NEW) {
				RISC_NAME(WordLearn)(w);
				continue;
			}
			if (w->kind == WORD_STEP) {
				// (Come to from the word before: that one's wait not begun.)
				now.clock -= last->stall;
				pc = RISC_RAM_BASE + 2 * (u32) (w - RISC_NAME(Words));
				break;
			}
			if (w->when >> (now.z | now.c << 1 | now.n << 2) & 1) {
				struct RISC_NAME(Word)* const slot = w + 1;
				if (slot->kind == WORD_NEW) {
					RISC_NAME(WordLearn)(slot);
				}
				if (slot->kind == WORD_STEP) {
					// The jump and the instruction after it are one step: the rest of it as the interpreter
					// has it.
					now.clock += RISC_T_PLAIN;
					RISC_NAME(PlainStore)(&now, w);
					CHIP.pend = w->pend;
					CHIP.mac = 0;
					RISC_NAME(Taken)(RISC_NAME(WordAt)((u32) (w - RISC_NAME(Words))));
					return true;
				}
				pc = w->kind == WORD_JR ? w->number : r[w->m] & ~1u;
				// (Looked at first: the instruction after the jump may write over it.)
				u32 const more = w->kind == WORD_JR ? RISC_T_JR : RISC_T_JUMP;
				now.clock += RISC_T_PLAIN + w->stall;
				last = slot;
				bool const asked = RISC_NAME(PlainDo)(slot, slot->kind, r, &now);
				now.clock += more;
				if (asked) {
					// Flags the instruction after the jump stored are in force from its target on.
					if (CHIP.fw) {
						RISC_NAME(Commit)();
					}
					CHIP.pc = pc;
					CHIP.clock = now.clock;
					CHIP.pend = slot->pend;
					CHIP.mac = RISC_NAME(WordMac)(slot);
					return true;
				}
				if (now.clock >= until || !RISC_NAME(InRam)(pc)) {
					break;
				}
				struct RISC_NAME(Word)* const to = &RISC_NAME(Words)[(pc - RISC_RAM_BASE) >> 1];
				if (to <= w && w - to < LOOP_FAR && until - now.clock > w->least && (!w->leave || !w->leave--)) {
					RISC_NAME(PlainStore)(&now, slot);
					CHIP.pc = pc;
					CHIP.pend = slot->pend;
					CHIP.mac = RISC_NAME(WordMac)(slot);
					RISC_NAME(IdleLook)(w, until);
					return true;
				}
				w = to;
				if (w->kind == WORD_NEW) {
					RISC_NAME(WordLearn)(w);
				}
				if (w->kind == WORD_STEP) {
					break;
				}
				now.clock += RISC_NAME(WordStall)(slot->pend, w);
				continue;
			}
			now.clock += RISC_T_PLAIN;
		}
		last = w++;
		if (now.clock >= until) {
		over:
			pc = RISC_RAM_BASE + 2 * (u32) (w - RISC_NAME(Words));
			break;
		}
		now.clock += last->stall;
		continue;
	asked:
		CHIP.pend = w->pend;
		CHIP.mac = RISC_NAME(WordMac)(w);
		if (CHIP.fw == 1) {
			CHIP.fw = 2;
		}
		return true;
	}
	CHIP.fz = now.z;
	CHIP.fc = now.c;
	CHIP.fn = now.n;
	CHIP.clock = now.clock;
	CHIP.pc = pc;
	CHIP.pend = last->pend;
	CHIP.mac = RISC_NAME(WordMac)(last);
	return true;
}

#undef PLAIN_ZN
