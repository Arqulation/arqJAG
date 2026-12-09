/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_JAG_COMMON_H
#define ARQ_JAG_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t i8;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;

// One bit, or bits lo to hi, of a value.
#define BIT(x, n) ((unsigned) ((x) >> (n)) & 1u)
#define BITS(x, lo, hi) ((unsigned) ((x) >> (lo)) & ((1u << ((hi) - (lo) + 1)) - 1))

#if defined(__GNUC__) || defined(__clang__)
#define NOINLINE __attribute__((noinline))
#define ALWAYS_INLINE __attribute__((always_inline))
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define NOINLINE
#define ALWAYS_INLINE
#define LIKELY(x) (x)
#define UNLIKELY(x) (x)
#endif

// How the machine is run. Exact: the three processors take turns of one 68000 instruction. Balanced:
// turns of a few dozen clock ticks, a processor brought up to date before another touches it. Fast:
// longer turns, the two RISC processors recompiled, and their waiting loops passed over. Not in a
// state: a state saved in one mode loads in the others.
enum { MODE_EXACT, MODE_BALANCED, MODE_FAST };

#endif
