#include "sms_patch.h"
#include <stdbool.h>
#include <string.h>

// The SC-3000 reads its joysticks on row 7 of the keyboard, and port C of its 8255
// selects the row: $DE, and $F2 too. SMS games are started with row 7 selected, but
// - many look for the SMS's FM sound chip at $F2, and leave another row selected
// - early ones look for the 8255, and not all of them read its keyboard properly.
// Those writes become NOPs, so that the games find neither and read the joysticks as
// on an SMS. Games that go on to scan the keyboard regardless still can.
//
// The SC-3000's sound chip takes writes to any port up to $7F, and its VDP those to
// $20-$3F. SMS games write to $3E and $3F, its memory and I/O control: that makes a noise
// until their sound starts. Those go too: there is nothing for them to control.

#define LD_A_N      0x3E
#define XOR_A       0xAF
#define INC_A       0x3C
#define AND_N       0xE6
#define OR_N        0xF6
#define XOR_N       0xEE
#define LD_NN_A     0x32        // LD A,(nn) is this + 8
#define LD_HL_NN    0x21
#define LD_DE_NN    0x11
#define LD_NN_HL    0x22
#define LD_HL_MEM   0x2A
#define IX          0xDD
#define OUT_N       0xD3
#define IN_N        0xDB
#define PPI_ROW     0xDE
#define PPI_CONTROL 0xDF
#define PPI_SETUP   0x92
#define FM_DETECT   0xF2
#define SMS_MEMORY  0x3E
#define SMS_IO      0x3F
#define SETUP_REACH 24          // the setup writes the row this soon after the control port

// is the OUT at p[i] preceded by something that sets A?
static int sets_a(const uint8_t *p, uint32_t i) {
	if (i >= 1 && (p[i - 1] == XOR_A || p[i - 1] == INC_A)) return 1;
	if (i >= 2 && (p[i - 2] == LD_A_N || p[i - 2] == AND_N || p[i - 2] == OR_N || p[i - 2] == XOR_N)) return 1;
	return i >= 3 && (p[i - 3] & ~8) == LD_NN_A && p[i - 1] >= 0xC0 && p[i - 1] < 0xE0;     // to or from the RAM
}

// is the OUT at p[i] followed by an IN from the same port?
static int reads_back(const uint8_t *p, uint32_t i, uint32_t n) {
	return i + 3 < n && p[i + 2] == IN_N && p[i + 3] == p[i + 1];
}

int sms_patch(uint8_t *p, uint32_t n) {
	int done = 0;
	uint32_t setup_end = 0;
	for (uint32_t i = 0; i + 1 < n; i++) {
		int hit = 0;
		if (p[i] != OUT_N) continue;
		switch (p[i + 1]) {
		case PPI_CONTROL:
			hit = i >= 2 && p[i - 2] == LD_A_N && p[i - 1] == PPI_SETUP;
			if (hit) setup_end = i + SETUP_REACH;
			break;
		case PPI_ROW:       // in the setup, or to see if it reads back
			hit = i < setup_end || reads_back(p, i, n);
			break;
		case SMS_MEMORY:
		case SMS_IO:
			hit = sets_a(p, i);
			break;
		case FM_DETECT:
			hit = reads_back(p, i, n) || sets_a(p, i)
			   || (i >= 2 && !p[i - 1] && !p[i - 2] && sets_a(p, i - 2));       // past two NOPs: a write already taken out
			break;
		}
		if (hit) { p[i] = p[i + 1] = 0; done++; }
	}
	return done;
}

// Code is full of instructions which load from the RAM or store to it, point at it, or use IX.
// Graphics, music and maps are not. It's the most of each kind in any 2K that counts, as some
// pages are only partly code, and loads and stores count double: they are the surest sign.
// This finds every page seen to run code in 84 games of more than 176K.
#define CODE_BLOCK  0x800
int sms_code(const uint8_t *p, uint32_t n) {
	enum { LOADS, POINTERS, INDEXED, KINDS };
	int most[KINDS] = { 0 }, here[KINDS];
	for (uint32_t i = 0; i + 2 < n; i++) {
		if (i % CODE_BLOCK == 0) memset(here, 0, sizeof(here));
		bool ram = p[i + 2] >= 0xC0 && p[i + 2] < 0xE0;
		int kind = KINDS;
		switch (p[i]) {
		case LD_NN_A: case LD_NN_A + 8:
			if (ram) kind = LOADS;
			break;
		case LD_HL_NN: case LD_DE_NN: case LD_NN_HL: case LD_HL_MEM:
			if (ram) kind = POINTERS;
			break;
		case IX:
			switch (p[i + 1]) {
			case 0x21: case 0x34: case 0x35: case 0x36: case 0x66: case 0x6E: case 0x77: case 0x7E: case 0xCB:
				kind = INDEXED;
			}
			break;
		}
		if (kind < KINDS && ++here[kind] > most[kind]) most[kind] = here[kind];
	}
	return 2 * most[LOADS] + most[POINTERS] + most[INDEXED];
}
