// hwtime: the bus probes timed on a console (a developer's NTSC Jaguar, December 2026), run here.
// Each probe is a cartridge made for it: the same 68000 loops, blitter set-ups and RISC programs
// as the console's probe, timed as it was, by VC's count of half lines (524 a frame here).
//
//   hwtime [exact|balanced|fast]

#include "jag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ROM_SIZE = 0x100000, CODE = 0x2000, STORE = 0x40000 };
static u8 rom[ROM_SIZE];
static u32 pc;  // where the next word of the stub goes, as an offset in rom

static void w16(u32 v) {
	rom[pc] = (u8) (v >> 8);
	rom[pc + 1] = (u8) v;
	pc += 2;
}
static void w32(u32 v) {
	w16(v >> 16);
	w16(v & 0xffff);
}
static void put16(u32 at, const u16* code, int n) {
	for (int i = 0; i < n; i++) {
		rom[at + 2 * i] = (u8) (code[i] >> 8);
		rom[at + 2 * i + 1] = (u8) code[i];
	}
}
// move.l #v,(a).l
static void moveL(u32 v, u32 a) {
	w16(0x23fc);
	w32(v);
	w32(a);
}
// move.w #v,(a).l
static void moveW(u32 v, u32 a) {
	w16(0x33fc);
	w16(v);
	w32(a);
}

// The probe's display (its video_init, NTSC): lines from 25 on (VDE past the last), the display
// from 123, RGB16 with a 320-wide CLUT; and its list: branches to the stop above line 25 and below
// line 507, then, if a picture is shown, a 320x200 8-bit bitmap at line 66, x 16.
enum { LIST = 0x1000, PIXELS = 0x100000, PIC_Y = 66, PIC_H = 200 };
static int picture;  // the list run() makes has the bitmap
static void probeVideo(void) {
	moveW(123, 0xf00038);
	moveW(123, 0xf0003a);
	moveW((704 - 1) | 0x400, 0xf0003c);
	moveW(25, 0xf00046);
	moveW(0xffff, 0xf00048);
	moveW(0x6c7, 0xf00028);
}

// VC into (to).l and 1 into (flag).l
static void stamp(u32 to, u32 flag) {
	w16(0x33f9);
	w32(0xf00006);
	w32(to);
	w16(0x33fc);
	w16(1);
	w32(flag);
}

static const u16 loopReg[] = { 0x202F, 0x0004, 0x5380, 0x66FC, 0x4E75 };
static const u16 loopRead[] = { 0x202F, 0x0004, 0x206F, 0x0008, 0x2210, 0x5380, 0x66FA, 0x4E75 };
static const u16 loopWrite[] = { 0x202F, 0x0004, 0x206F, 0x0008, 0x2081, 0x5380, 0x66FA, 0x4E75 };
static const u16 romSum[] = { 0x40E7, 0x007C, 0x0700, 0x322F, 0x0008, 0x3279, 0x00F0, 0x0000, 0x33C1, 0x00F0, 0x0000, 0x206F,
	0x000A, 0x202F, 0x000E, 0x7200, 0xD298, 0x5380, 0x66FA, 0x33C9, 0x00F0, 0x0000, 0x2001, 0x46DF, 0x4E75 };
enum { ROM_LOOPS = 0x3000, ROM_LONG = 0x3100 };  // offsets in rom: loops at 803000, 803020, 803040
enum { RAM_CODE = STORE };                       // in RAM: the same at STORE, +32, +64; romSum at +128

// A call of a loop: n turns, with at, from VC stamp to VC stamp.
static void callLoop(u32 code, u32 n, u32 at) {
	stamp(0x100, 0x104);
	w16(0x2f3c);
	w32(at);
	w16(0x2f3c);
	w32(n);
	w16(0x4eb9);
	w32(code);
	w16(0x508f);
	stamp(0x102, 0x106);
}

static void blitProbe(u32 size, u32 xadd, u32 cmd, u32 w, u32 h, u32 times) {
	u32 const dst = STORE + 65536, src = STORE + 262144;
	u32 wc = 0;
	for (u32 e = 2; e < 16 && !wc; e++)
		for (u32 m = 0; m < 4; m++)
			if (((4 + m) << e) >> 2 == 320) {
				wc = (e << 2 | m) << 9;
				break;
			}
	stamp(0x100, 0x104);
	w16(0x3c3c);
	w16(times - 1);
	u32 const top = pc;
	moveL(dst, 0xf02200);
	moveL(size | wc | xadd, 0xf02204);
	moveL(0, 0xf02208);
	moveL(0, 0xf0220c);
	moveL(1u << 16 | (u16) -w, 0xf02210);
	moveL(src, 0xf02224);
	moveL(size | wc | xadd, 0xf02228);
	moveL(0, 0xf02230);
	moveL(1u << 16 | (u16) -w, 0xf02234);
	moveL(0x01010101, 0xf02268);
	moveL(0x01010101, 0xf0226c);
	moveL(h << 16 | w, 0xf0223c);
	moveL(cmd, 0xf02238);
	w16(0x2039);  // move.l $f02238,d0
	w32(0xf02238);
	w16(0x0800);  // btst #0,d0
	w16(0);
	w16(0x67f4);  // beq.s back to the move
	w16(0x51ce);  // dbra d6,top
	w16((u16) (top - pc));
	stamp(0x102, 0x106);
}

// The RISC programs of the probe: turns counted in r3, kept at ..3F00.
static void riscProgram(int dsp, int spin, int dram) {
	u32 const count = dsp ? 0xF1BF00 : 0xF03F00, at = STORE + 131072;
	u16 p[16];
	int n = 0;
	if (spin) {
		p[n++] = 0xD7E0;
		p[n++] = 0xE400;
	} else {
		p[n++] = 0x9801, p[n++] = (u16) at, p[n++] = (u16) (at >> 16);
		p[n++] = 0x9803, p[n++] = 0, p[n++] = 0;
		p[n++] = 0x9804, p[n++] = (u16) count, p[n++] = (u16) (count >> 16);
		p[n++] = dram ? 0xA422 : 0xE400;
		p[n++] = 0x0823;
		p[n++] = 0xD7A0;
		p[n++] = 0xBC83;
		p[n++] = 0xE400;
	}
	while (n & 1)
		p[n++] = 0xE400;
	u32* ram = dsp ? jag.dspRam : jag.gpuRam;
	for (int k = 0; k < n; k += 2)
		ram[k / 2] = (u32) p[k] << 16 | p[k + 1];
	ram[(count & 0xfff) / 4] = 0;
}
static void riscGo(int dsp) {
	moveL(dsp ? 0xF1B000 : 0xF03000, dsp ? 0xF1A110 : 0xF02110);
	moveL(1, dsp ? 0xF1A114 : 0xF02114);
}
static void riscStop(int dsp) {
	moveL(0, dsp ? 0xF1A114 : 0xF02114);
}

// The cartridge's start, before a probe's code; and its end.
static void begin(void) {
	memset(rom, 0xff, sizeof(rom));
	pc = CODE;
	// The screen blank, as the probe's: a list of a stop object alone, the object processor on.
	moveL(0x10000000, 0xf00020);
	rom[0x400] = rom[0x401] = rom[0x402] = rom[0x403] = 0x04;  // 32 bits wide: MEMCON1 1865
	rom[0x404] = 0x00, rom[0x405] = 0x80, rom[0x406] = 0x20, rom[0x407] = 0x00;
	put16(ROM_LOOPS, loopReg, 5);
	put16(ROM_LOOPS + 0x20, loopRead, 8);
	put16(ROM_LOOPS + 0x40, loopWrite, 8);
	rom[ROM_LONG] = 0x12, rom[ROM_LONG + 1] = 0x34, rom[ROM_LONG + 2] = 0x56, rom[ROM_LONG + 3] = 0x78;
}
static void end(void) {
	w16(0x60fe);
}

static int mode = MODE_EXACT;
static int riscSet[2][3];  // which programs to put in the RISC RAMs: [dsp] = {on, spin, dram}

// Runs the cartridge made; the half lines between its two stamps.
static long run(void) {
	jagLoad(rom, sizeof(rom));
	jagPower(false, mode);
	// The code the probe runs from RAM.
	for (int i = 0; i < 5; i++) ramWrite16(RAM_CODE + 2 * i, loopReg[i]);
	for (int i = 0; i < 8; i++) ramWrite16(RAM_CODE + 32 + 2 * i, loopRead[i]);
	for (int i = 0; i < 8; i++) ramWrite16(RAM_CODE + 64 + 2 * i, loopWrite[i]);
	for (int i = 0; i < 25; i++) ramWrite16(RAM_CODE + 128 + 2 * i, romSum[i]);
	ramWrite32(0x1000, 0);
	ramWrite32(0x1004, 4);
	if (picture) {
		u32 const stop = LIST + 0x20, bitmap = LIST + 0x10;
		u32 const p0 = PIXELS << 8 | stop >> 11, p1 = stop << 21 | (u32) PIC_H << 14 | (u32) PIC_Y << 3;
		ramWrite32(LIST, stop >> 11);
		ramWrite32(LIST + 4, stop << 21 | 2u << 14 | 507u << 3 | 3);
		ramWrite32(LIST + 8, stop >> 11);
		ramWrite32(LIST + 12, stop << 21 | 1u << 14 | 25u << 3 | 3);
		ramWrite32(bitmap, p0);
		ramWrite32(bitmap + 4, p1);
		ramWrite32(bitmap + 8, 40u >> 4);
		ramWrite32(bitmap + 12, 40u << 28 | 40u << 18 | 1u << 15 | 3u << 12 | 16);
		ramWrite32(stop, 0);
		ramWrite32(stop + 4, 4);
	}
	for (int d = 0; d < 2; d++)
		if (riscSet[d][0]) riscProgram(d, riscSet[d][1], riscSet[d][2]);
	u32 const per = (jag.tom.reg[T_VP] & 0x7ff) + 1;
	long from = -1, to = -1;
	for (int f = 0; f < 4000 && to < 0; f++) {
		jagRunFrame();
		// The probe's blank handler: the bitmap's first phrase, which the object processor changes
		// as it draws, put back.
		if (picture) {
			ramWrite32(LIST + 0x10, (u32) PIXELS << 8 | (u32) (LIST + 0x20) >> 11);
			ramWrite32(LIST + 0x14, (u32) (LIST + 0x20) << 21 | (u32) PIC_H << 14 | (u32) PIC_Y << 3);
		}
		if (from < 0 && ramRead16(0x104)) from = (long) f * per + (ramRead16(0x100) & 0x7ff);
		if (to < 0 && ramRead16(0x106)) to = (long) f * per + (ramRead16(0x102) & 0x7ff);
	}
	return from >= 0 && to >= 0 ? to - from : -1;
}

static u32 risc(int dsp) {
	u32 const* ram = dsp ? jag.dspRam : jag.gpuRam;
	return ram[0xf00 / 4] / 100;
}

int main(int argc, char** argv) {
	if (argc > 1) mode = !strcmp(argv[1], "fast") ? MODE_FAST : !strcmp(argv[1], "balanced") ? MODE_BALANCED : MODE_EXACT;
	jagInit();
	u32 const n = 200000, rl = 0x800000 + ROM_LOOPS, ramAt = STORE + 4096, romAt = 0x800000 + ROM_LONG;
	struct {
		const char* name;
		u32 code, at;
		long console;
	} const loops[] = {
		{ "68000 in ROM, registers only", rl, 0, 16370 },
		{ "68000 in ROM, + read RAM", rl + 0x20, ramAt, 25897 },
		{ "68000 in ROM, + write RAM", rl + 0x40, ramAt, 26930 },
		{ "68000 in ROM, + read ROM", rl + 0x20, romAt, 29829 },
		{ "68000 in RAM, registers only", RAM_CODE, 0, 10470 },
		{ "68000 in RAM, + read RAM", RAM_CODE + 32, ramAt, 19943 },
		{ "68000 in RAM, + write RAM", RAM_CODE + 64, ramAt, 20905 },
		{ "68000 in RAM, + read ROM", RAM_CODE + 32, romAt, 21915 },
	};
	printf("%-48s %8s %8s %7s\n", "probe (half lines)", "console", "here", "here/c");
	for (unsigned i = 0; i < sizeof(loops) / sizeof(loops[0]); i++) {
		begin();
		callLoop(loops[i].code, n, loops[i].at);
		end();
		long const t = run();
		printf("%-48s %8ld %8ld %7.3f\n", loops[i].name, loops[i].console, t, (double) t / loops[i].console);
	}
	// The registers loops with the probe's display, blank and with the picture: the picture's cost is
	// the difference (the console's figures have its blank handler's time in both).
	{
		long t[2][2];
		for (int pic = 0; pic < 2; pic++)
			for (int ram = 0; ram < 2; ram++) {
				begin();
				probeVideo();
				callLoop(ram ? RAM_CODE : rl, n, 0);
				end();
				picture = pic;
				t[pic][ram] = run();
				picture = 0;
			}
		printf("%-48s %8ld %8ld %7.3f\n", "68000 in ROM, the probe's display blank", 16370L, t[0][0], (double) t[0][0] / 16370);
		printf("%-48s %8ld %8ld %7.3f\n", "68000 in ROM, a 320x200 8-bit bitmap shown", 17829L, t[1][0], (double) t[1][0] / 17829);
		printf("%-48s %8ld %8ld %7.3f\n", "  the bitmap's cost", 17829L - 16370, t[1][0] - t[0][0], (double) (t[1][0] - t[0][0]) / (17829 - 16370));
		printf("%-48s %8ld %8ld %7.3f\n", "68000 in RAM, the probe's display blank", 10470L, t[0][1], (double) t[0][1] / 10470);
		printf("%-48s %8ld %8ld %7.3f\n", "68000 in RAM, a 320x200 8-bit bitmap shown", 11399L, t[1][1], (double) t[1][1] / 11399);
		printf("%-48s %8ld %8ld %7.3f\n", "  the bitmap's cost", 11399L - 10470, t[1][1] - t[0][1], (double) (t[1][1] - t[0][1]) / (11399 - 10470));
	}
	// The RISC processors beside the registers loop in ROM.
	struct {
		const char* name;
		int on[2], spin, dram;
		long console, gpu, dsp;
	} const riscs[] = {
		{ "68000 loop, the GPU spinning", { 1, 0 }, 1, 0, 16370, -1, -1 },
		{ "68000 loop, the GPU reading RAM", { 1, 0 }, 0, 1, 21378, 6032, -1 },
		{ "68000 loop, the DSP spinning", { 0, 1 }, 1, 0, 16370, -1, -1 },
		{ "68000 loop, the DSP reading RAM", { 0, 1 }, 0, 1, 30785, -1, 6411 },
		{ "68000 loop, both reading RAM", { 1, 1 }, 0, 1, 32340, 6017, 6434 },
		{ "68000 loop, the GPU's loop without the read", { 1, 0 }, 0, 0, 16370, 19766, -1 },
		{ "68000 loop, the DSP's loop without the read", { 0, 1 }, 0, 0, 16370, -1, 19767 },
	};
	for (unsigned i = 0; i < sizeof(riscs) / sizeof(riscs[0]); i++) {
		begin();
		for (int d = 0; d < 2; d++) {
			riscSet[d][0] = riscs[i].on[d], riscSet[d][1] = riscs[i].spin, riscSet[d][2] = riscs[i].dram;
			if (riscs[i].on[d]) riscGo(d);
		}
		callLoop(rl, n, 0);
		for (int d = 0; d < 2; d++)
			if (riscs[i].on[d]) riscStop(d);
		end();
		long const t = run();
		printf("%-48s %8ld %8ld %7.3f\n", riscs[i].name, riscs[i].console, t, (double) t / riscs[i].console);
		for (int d = 0; d < 2; d++) {
			long const c = d ? riscs[i].dsp : riscs[i].gpu;
			if (c >= 0)
				printf("%-48s %8ld %8u %7.3f\n", d ? "  the DSP's turns, hundreds" : "  the GPU's turns, hundreds", c, risc(d),
					(double) risc(d) / c);
		}
		riscSet[0][0] = riscSet[1][0] = 0;
	}
	// The blitter, the screen blank.
	enum { P8 = 0x18, P16 = 0x20, PHR = 0, PIX = 0x10000, SRC = 1, DST = 8, A1 = 0x200, A2 = 0x400, REP = 0x01800000, PAT = 0x10000 };
	struct {
		const char* name;
		u32 size, xadd, cmd, w, h, times;
		long console;
	} const blits[] = {
		{ "32 fills 320x100, 8-bit, phrase", P8, PHR, PAT | A1, 320, 100, 32, 637 },
		{ "16 copies 320x100", P8, PHR, SRC | A1 | A2 | REP, 320, 100, 16, 1015 },
		{ "16 copies reading the destination", P8, PHR, SRC | DST | A1 | A2 | REP, 320, 100, 16, 1187 },
		{ "8 fills 320x100 a pixel at a time", P8, PIX, PAT | A1, 320, 100, 8, 713 },
		{ "256 fills of 1x1", P8, PHR, PAT | A1, 1, 1, 256, 2398 },
		{ "32 fills 320x100, 16-bit", P16, PHR, PAT | A1, 320, 100, 32, 949 },
		{ "8 copies 320x100, 16-bit", P16, PHR, SRC | A1 | A2 | REP, 320, 100, 8, 942 },
		{ "64 fills 64x64", P8, PHR, PAT | A1, 64, 64, 64, 698 },
		{ "64 copies 64x64", P8, PHR, SRC | A1 | A2 | REP, 64, 64, 64, 1048 },
		{ "256 fills 320x1", P8, PHR, PAT | A1, 320, 1, 256, 2408 },
		{ "256 copies 320x1", P8, PHR, SRC | A1 | A2 | REP, 320, 1, 256, 2533 },
		{ "64 fills 8x100", P8, PHR, PAT | A1, 8, 100, 64, 625 },
		{ "64 copies 8x100", P8, PHR, SRC | A1 | A2 | REP, 8, 100, 64, 697 },
	};
	for (unsigned i = 0; i < sizeof(blits) / sizeof(blits[0]); i++) {
		begin();
		blitProbe(blits[i].size, blits[i].xadd, blits[i].cmd, blits[i].w, blits[i].h, blits[i].times);
		end();
		long const t = run();
		printf("%-48s %8ld %8ld %7.3f\n", blits[i].name, blits[i].console, t, (double) t / blits[i].console);
	}
	// The ROM's speed: 4096 longs of ROM summed from RAM, in half lines (the console's to the line).
	static const long romConsole[4] = { 459, 439, 420, 419 };
	for (u32 speed = 0; speed < 4; speed++) {
		begin();
		stamp(0x100, 0x104);
		w16(0x2f3c);
		w32(4096);
		w16(0x2f3c);
		w32(0x802000);
		w16(0x2f3c);
		w32((0x1865 & ~0x18u) | speed << 3);
		w16(0x4eb9);
		w32(RAM_CODE + 128);
		w16(0x4fef);  // lea 12(sp),sp
		w16(12);
		stamp(0x102, 0x106);
		end();
		long const t = run();
		printf("ROM speed %u: 4096 longs summed%22s %8ld %8ld %7.3f\n", speed, "", romConsole[speed], t, (double) t / romConsole[speed]);
	}
	return 0;
}
