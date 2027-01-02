/*
//                       SD-1000 MultiCART by Andrea Ottaviani 2024
//
//  SEGA SC-3000 - SG-1000  multicart based on Raspberry Pico board -
//
//  More info on https://github.com/aotta/
//
//   parts of code are directly from the A8PicoCart project by Robin Edwards 2023
//
//   SD-1000-VR: the memory layout, USB command port and hot-plug drive of
//   PiCOLECO-VR, with the SD-1000 bus (A0-A15, /MEMR, /MEMW, /MREQ) under it.
//
//  Memory
//  ------
//  ROM[]  is the bottom 192k of main RAM (the top 64k is our code: see memmap_sd1000.ld).
//         Flat (the menu, ROMs up to 64k): ROM[0..0xFFFF] is the console's
//         address space, ROM and RAM alike, as in the original firmware.
//         Sega mapper (ROMs over 64k): pages 0-2 at ROM[0], the console's RAM at
//         ROM[0xC000], pages 3.. from ROM[0x10000] up. What does not fit (ROMs
//         over 192k: 11 pages in RAM) is read from where it lies in the flash, 16k page by page,
//         through tables of flash addresses kept at the very top of ROM[]
//         (the method of mvancopp1's PiCOLECO fork).
//  SVC    variables ("service zone") overlay the top 104k of ROM[]: the flash
//         FS map, the directory listing. svc_enter() brings the zone to life,
//         svc_leave() must be called before a ROM is loaded over it.
//  The serving loops, .bss and the stacks live in the 8k of scratch RAM.
*/

#include "hardware/structs/interp.h"
#include "hardware/structs/busctrl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/multicore.h"
#include "hardware/gpio.h"
#include "pico/platform.h"
#include "pico/stdlib.h"
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/structs/timer.h"
#include "hardware/structs/ssi.h"
#include "hardware/structs/xip_ctrl.h"
#include "menu_rom.h"
#include "tusb.h"
#include "ff.h"
#include "fatfs_disk.h"
#include "flash_fs.h"
#include "sms_patch.h"
#include "cart.h"

// Pico pin usage: GPIO0-15 = A0-A15, GPIO16-23 = D0-D7
#define MEMR_PIN    24
#define MEMW_PIN    25
#define MREQ_PIN    26
#define CEROM2_PIN  27
#define DSRAM_PIN   28
#define IOR_PIN     29

#define MEMR_PIN_MASK   0x01000000L
#define MEMW_PIN_MASK   0x02000000L
#define MREQ_PIN_MASK   0x04000000L
#define CEROM2_PIN_MASK 0x08000000L
#define IOR_PIN_MASK    0x20000000L
#define ALL_GPIO_MASK   0x3FFFFFFFL
#define BUS_PIN_MASK    0x0000FFFFL
#define DATA_PIN_MASK   0x00FF0000L

#define SET_DATA_MODE_OUT   gpio_set_dir_out_masked(DATA_PIN_MASK)
#define SET_DATA_MODE_IN    gpio_set_dir_in_masked(DATA_PIN_MASK)

#define SVC_BSS __attribute__((section(".svc_bss")))
extern char __svc_start__[], __svc_end__[];
extern char __svc_code_start__[], __svc_code_end__[], __svc_code_source__[];

#define FLAT_SIZE   0x10000         // the console's address space
#define RAM_AT      0xC000          // RAM, which the cart supplies (the console's is not usable with it in)
// While a mapper ROM fills ROM[]: the console's 2k of RAM, repeated up to $FFFF,
// kept in the top half of the USB controller's RAM, which TinyUSB never reaches
// (its endpoint buffers take well under 1k from $180).
#define MAP_RAM     ((uint8_t *)(USBCTRL_DPRAM_BASE + 0x800))
#define MAP_RAM_MASK 0x7FF
#define PAGE        0x4000
// SMS games always have the mapper, and the SMS's 8k of RAM, repeated up to $FFFF: it's in the
// page after the last that SMS_PAGES leaves for the ROM. The tables of flash pages are above it.
// Their loops are in the main RAM with the other code: the 8k of scratch RAM is full.
#define SMS_PAGES   11
#define SMS_RAM     (ROM + SMS_PAGES * PAGE)    // serve_flash.S has this address too
#define SMS_RAM_MASK 0x1FFF
#define MAX_PAGES   64              // 1M
#define ROM_MAX     (MAX_PAGES * PAGE)

typedef struct {
	char isDir;
	char filename[13];
	char long_filename[64];
	uint32_t size;
} DIR_ENTRY;
#define MAX_ENTRIES 99

SVC_BSS static DIR_ENTRY files[MAX_ENTRIES];
SVC_BSS static char curPath[256];
SVC_BSS static char path[300];
SVC_BSS static FATFS menu_fs;
SVC_BSS static DIR menu_dir;
SVC_BSS static FILINFO fno;
SVC_BSS static int fileda, filea, num_dir_entries;

static volatile int cart_state = CART_NOCONSOLE;
static bool svc_active;
static int romsize, rom_mapper;         // mapper: 0 flat, 1 Sega
static bool flash_is_fast;
static uint8_t last_park, last_boot;
static uint32_t core1_stack[64];
int cart_error;

// core 1
static volatile uint32_t __not_in_flash("cart") c1_cmd;     // while parked: 1 stay, 2 restart
static volatile uint32_t __not_in_flash("cart") c1_parked;
static volatile uint32_t __not_in_flash("cart") map_mask;   // 0 = flat, else page mask
static volatile uint32_t __not_in_flash("cart") map_flash;  // some pages are in the flash
// a page: its address in RAM, or (bit 0 set) a table of 32 flash addresses, one per 512 bytes
static uintptr_t __not_in_flash("cart") map_page[MAX_PAGES];

static void svc_enter(void);
static void svc_leave(void);
static void big_hold(void);
static void big_wait(void);
static bool big_pending;

////////////////////////////////////////////////////////////////////////////////////
//                     Error(N)
////////////////////////////////////////////////////////////////////////////////////
void error(int numblink){
	gpio_set_dir(PICO_DEFAULT_LED_PIN,GPIO_OUT);
	cart_state = CART_ERROR;
	cart_error = numblink;
	while(1){
		// never returns, but USB stays alive so that the PC can still see what
		// happened and reboot the cart ("reboot" / "bootsel")
		for(int i=0;i<numblink;i++) {
			gpio_put(PICO_DEFAULT_LED_PIN,true);
			usb_sleep_ms(600);
			gpio_put(PICO_DEFAULT_LED_PIN,false);
			usb_sleep_ms(500);
		}
		usb_sleep_ms(2000);
		usb_cmd_task();
	}
}

////////////////////////////////////////////////////////////////////////////////////
//                     core 1: the console's bus
////////////////////////////////////////////////////////////////////////////////////
/*
 Every read is answered by putting the byte on the bus and holding it until the
 console ends the read.

 As on PiCOLECO-VR, core 1 runs one small loop made for what is being served
 (flat 64k, or the Sega mapper with every page in RAM, or with pages in the
 flash), chosen once when it starts: the SC-3000 gives an opcode fetch no wait
 state, so nothing else may be done between MREQ and the data.

 Parking: to change what is in ROM[] under a running console, core 0 resets
 core 1 and starts it in core1_park(), which feeds the Z80 its own program,
 whatever the address: interrupts off, sound off, screen blanked, then DI for
 as long as it takes. Writes are ignored. With c1_cmd = 2 it feeds a jump to 0
 and goes into the serving loop, so the new contents start from their first
 byte. (A Z80 stopped in HALT with interrupts off cannot be parked: the
 cartridge port has no reset line.)
*/
#pragma GCC push_options
#pragma GCC optimize ("O3")

// Wait for the next memory read and return its address; -1 if c1_cmd
// changed from 'while_cmd' first. The caller then calls drive().
static inline int32_t next_read(uint32_t while_cmd) {
	while (!(gpio_get_all() & MEMR_PIN_MASK))
		if (c1_cmd != while_cmd) return -1;
	while (gpio_get_all() & (MEMR_PIN_MASK | MREQ_PIN_MASK))
		if (c1_cmd != while_cmd) return -1;
	return gpio_get_all() & BUS_PIN_MASK;
}
static inline void drive(uint32_t v) {
	gpio_put_masked(DATA_PIN_MASK, v << 16);
	SET_DATA_MODE_OUT;
	while (!(gpio_get_all() & (MEMR_PIN_MASK | MREQ_PIN_MASK)));
	SET_DATA_MODE_IN;
}

// Fed once the Z80 is seen executing the DIs: reads from consecutive addresses.
static uint8_t __not_in_flash("cart") park_seq[] = {
	0x3E, 0x9F, 0xD3, 0x7F,     // sound: all four channels off
	0x3E, 0xBF, 0xD3, 0x7F,
	0x3E, 0xDF, 0xD3, 0x7F,
	0x3E, 0xFF, 0xD3, 0x7F,
	0xDB, 0xBF,                 // IN A,($BF): VDP status, resets its control latch
	0x3E, 0xC0, 0xD3, 0xBF,     // R50 = $C0: if the menu or a game left an F18A unlocked, reset its registers...
	0x3E, 0xB2, 0xD3, 0xBF,
	0xAF, 0xD3, 0xBF,           // R57 = 0: ...and lock it. A TMS9918A takes these as R2 and R1
	0x3E, 0xB9, 0xD3, 0xBF,
	0x3E, 0x80, 0xD3, 0xBF,     // R1 = $80: 16k, blank, no interrupt
	0x3E, 0x81, 0xD3, 0xBF,
	0x3E, 0x92, 0xD3, 0xDF,     // the SC-3000's 8255 reads the joysticks, not the keyboard
	0x3E, 0x07, 0xD3, 0xDE,
};

// Park: every read gets DI. A Z80 in HALT re-reads one address and ignores
// what it gets until an interrupt, which then lands on a DI too. Only once
// 8 reads in a row come from consecutive addresses is it really executing
// them, with interrupts off; then the setup sequence goes in, every byte
// checked the same way (start over if the stream breaks), then DI for ever.
static void __not_in_flash_func(park_loop)(void) {
	uint32_t prev = ~0u, run = 0, i = 0;
	int32_t a;
	while ((a = next_read(1)) >= 0) {
		uint32_t v;
		if ((uint32_t)a != ((prev + 1) & 0xFFFF)) { run = 0; if (i < sizeof(park_seq)) i = 0; }
		prev = a;
		if (run < 8) { v = 0xF3; run++; }
		else if (i < sizeof(park_seq)) v = park_seq[i++];
		else { v = 0xF3; c1_parked = 1; }
		drive(v);
	}
}

// Leave the park: the next instruction fetched becomes JP 0.
static void __not_in_flash_func(go_loop)(void) {
	uint32_t prev = ~0u, k = 0;
	int32_t a;
	while (k < 3 && (a = next_read(2)) >= 0) {
		if (k && (uint32_t)a != ((prev + 1) & 0xFFFF)) k = 0;
		prev = a;
		drive(k ? 0x00 : 0xC3);
		k++;
	}
}

// Flat: ROM[] is the whole 64k, ROM and RAM.
static void __not_in_flash_func(serve_flat)(void) {
	uint32_t pins, addr;
	while (1) {
		while ((pins = gpio_get_all()) & MREQ_PIN_MASK);
		addr = pins & BUS_PIN_MASK;
		if (!(pins & MEMR_PIN_MASK)) {
			gpio_put_masked(DATA_PIN_MASK, ROM[addr] << 16);
			SET_DATA_MODE_OUT;
			while (!(gpio_get_all() & (MEMR_PIN_MASK | MREQ_PIN_MASK)));
			SET_DATA_MODE_IN;
		} else if (!(pins & MEMW_PIN_MASK)) {
			ROM[addr] = (gpio_get_all() & DATA_PIN_MASK) >> 16;
			while (!(gpio_get_all() & MEMW_PIN_MASK));
		}
	}
}

// The SMS V counter, port $7E, which the SC-3000 has no chip to answer. Lines are
// timed from vc_base, the last frame interrupt: core 0 keeps that in
// step (vcount_task) with the reads of the VDP status which core 1 sees go by.
#define VC_LINES    262             // NTSC
#define VC_HALVES   525             // half lines in the PICO9918's frame, which is VGA's
#define VC_INT      193             // the frame interrupt comes as this line starts
#define VC_SAMPLE   (1 << 4)        // which sample of the status to believe, counted from the end
#define VC_LATENCY  11              // us from the interrupt to its handler reading the flag, at the least
#define VC_JUMP     0xDA            // the counter goes from here back to $D5
static volatile uint32_t __not_in_flash("cart") vc_base, vc_scale;     // us; lines per us, 16.16
static volatile uint32_t __not_in_flash("cart") vc_flag_at, vc_flags;  // the last status read with the frame flag set
static volatile uint32_t __not_in_flash("cart") vc_reads, vc_answer, map_sms;
static uint8_t __attribute__((section(".data.vcount"))) vc_table[VC_LINES * 2];      // by lines since the interrupt. Two frames, in case core 0 is late

// A port is being read: answer if it is the V counter, and watch the VDP's status
static inline __attribute__((always_inline)) void sms_port(uint32_t pins) {
	if ((pins & 0xFF) == 0x7E) {
		uint32_t line = ((timer_hw->timerawl - vc_base) * vc_scale) >> 16;
		if (vc_answer && line < sizeof(vc_table)) {
			gpio_put_masked(DATA_PIN_MASK, vc_table[line] << 16);
			SET_DATA_MODE_OUT;
			while (!(gpio_get_all() & IOR_PIN_MASK));
			SET_DATA_MODE_IN;
		} else while (!(gpio_get_all() & IOR_PIN_MASK));
		vc_reads++;
	} else if ((pins & 0xFF) == 0xBF) {
		// bit 7 all through the read: the bus floats at first, and the VDP lets go
		// of it up to 100 ns before we see the end, so take it from before that
		uint32_t now = timer_hw->timerawl, seen = 0;
		do { seen = (seen << 1) | ((pins >> 23) & 1); pins = gpio_get_all(); } while (!(pins & IOR_PIN_MASK));
		if (seen & VC_SAMPLE) { vc_flag_at = now - VC_LATENCY; vc_flags++; }
	} else while (!(gpio_get_all() & IOR_PIN_MASK));
}
void __attribute__((noinline)) sms_port_asm(uint32_t pins) { sms_port(pins); }   // for serve_flash.S

// The next use of the bus: its pins, with the ports seen to on the way
static inline __attribute__((always_inline)) uint32_t sms_next(void) {
	uint32_t pins;
	while (1) {
		while (((pins = gpio_get_all()) & (MREQ_PIN_MASK | IOR_PIN_MASK)) == (MREQ_PIN_MASK | IOR_PIN_MASK));
		if (!(pins & MREQ_PIN_MASK)) return pins;
		sms_port(pins);
	}
}

// Sega mapper, every page in RAM: slot = address of the 16k page it shows,
// minus the slot's own base, so that a read is slot[addr >> 14][addr].
static void __not_in_flash_func(serve_mapper)(void) {
	const uint8_t *slot[3];
	uint32_t pins, addr, mask = map_mask;
	for (int i = 0; i < 3; i++) slot[i] = (const uint8_t *)map_page[i] - i * PAGE;
	while (1) {
		while ((pins = gpio_get_all()) & MREQ_PIN_MASK);
		addr = pins & BUS_PIN_MASK;
		if (!(pins & MEMR_PIN_MASK)) {
			uint32_t d = addr < RAM_AT ? slot[addr >> 14][addr] : MAP_RAM[addr & MAP_RAM_MASK];
			gpio_put_masked(DATA_PIN_MASK, d << 16);
			SET_DATA_MODE_OUT;
			while (!(gpio_get_all() & (MEMR_PIN_MASK | MREQ_PIN_MASK)));
			SET_DATA_MODE_IN;
		} else if (!(pins & MEMW_PIN_MASK)) {
			uint32_t v = (gpio_get_all() & DATA_PIN_MASK) >> 16;
			if (addr >= RAM_AT) {
				MAP_RAM[addr & MAP_RAM_MASK] = v;
				if (addr >= 0xFFFD) {
					uint32_t n = addr - 0xFFFD;
					slot[n] = (const uint8_t *)map_page[v & mask] - n * PAGE;
				}
			}
			while (!(gpio_get_all() & MEMW_PIN_MASK));
		}
	}
}

// The same, as an SMS
static void __attribute__((noinline)) serve_mapper_sms(void) {
	const uint8_t *slot[3];
	uint32_t pins, addr, mask = map_mask;
	for (int i = 0; i < 3; i++) slot[i] = (const uint8_t *)map_page[i] - i * PAGE;
	while (1) {
		pins = sms_next();
		addr = pins & BUS_PIN_MASK;
		if (!(pins & MEMR_PIN_MASK)) {
			uint32_t d = addr < RAM_AT ? slot[addr >> 14][addr] : SMS_RAM[addr & SMS_RAM_MASK];
			gpio_put_masked(DATA_PIN_MASK, d << 16);
			SET_DATA_MODE_OUT;
			while (!(gpio_get_all() & (MEMR_PIN_MASK | MREQ_PIN_MASK)));
			SET_DATA_MODE_IN;
		} else if (!(pins & MEMW_PIN_MASK)) {
			uint32_t v = (gpio_get_all() & DATA_PIN_MASK) >> 16;
			if (addr >= RAM_AT) {
				SMS_RAM[addr & SMS_RAM_MASK] = v;
				if (addr >= 0xFFFD) {
					uint32_t n = addr - 0xFFFD;
					slot[n] = (const uint8_t *)map_page[v & mask] - n * PAGE;
				}
			}
			while (!(gpio_get_all() & MEMW_PIN_MASK));
		}
	}
}

// Sega mapper with pages in the flash: serve_flash.S, which has the details.
// What it shares with us: the slots, and what a write to $FFFD-$FFFF needs.
struct { uintptr_t slot[4]; uint32_t mask; const uintptr_t *pages; } sf_ctx;
extern void serve_flash_asm(void) __attribute__((noreturn));
extern void serve_flash_sms_asm(void) __attribute__((noreturn));

static void __not_in_flash_func(serve_mapper_flash)(void) {
	for (int i = 0; i < 3; i++) sf_ctx.slot[i] = map_page[i];
	sf_ctx.slot[3] = (uintptr_t)(map_sms ? SMS_RAM : MAP_RAM) | 2;
	sf_ctx.mask = map_mask;
	sf_ctx.pages = map_page;
	// core 1's own interpolators: lane 1 reads lane 0's accumulator
	interp0_hw->ctrl[0] = (12 << SIO_INTERP0_CTRL_LANE0_SHIFT_LSB) | (2 << SIO_INTERP0_CTRL_LANE0_MASK_LSB_LSB)
	                    | (3 << SIO_INTERP0_CTRL_LANE0_MASK_MSB_LSB);
	interp0_hw->ctrl[1] = (0 << SIO_INTERP0_CTRL_LANE1_MASK_LSB_LSB) | (13 << SIO_INTERP0_CTRL_LANE1_MASK_MSB_LSB)
	                    | SIO_INTERP0_CTRL_LANE1_CROSS_INPUT_BITS;
	interp0_hw->base[0] = (uintptr_t)sf_ctx.slot;
	interp0_hw->base[1] = 0;
	interp1_hw->ctrl[0] = (7 << SIO_INTERP1_CTRL_LANE0_SHIFT_LSB) | (2 << SIO_INTERP1_CTRL_LANE0_MASK_LSB_LSB)
	                    | (6 << SIO_INTERP1_CTRL_LANE0_MASK_MSB_LSB);
	interp1_hw->ctrl[1] = (2 << SIO_INTERP1_CTRL_LANE1_MASK_LSB_LSB) | (8 << SIO_INTERP1_CTRL_LANE1_MASK_MSB_LSB)
	                    | SIO_INTERP1_CTRL_LANE1_CROSS_INPUT_BITS;
	interp1_hw->base[0] = 0xFFFFFFFFu;
	interp1_hw->base[1] = 0;
	busctrl_hw->priority = BUSCTRL_BUS_PRIORITY_PROC1_BITS;   // core 1 first at the flash
	if (map_sms) serve_flash_sms_asm();
	serve_flash_asm();
}

// core 1's entry: park the console, and on c1_cmd = 2 restart it into ROM[].
static void __not_in_flash_func(core1_park)(void) {
	gpio_set_dir_in_masked(BUS_PIN_MASK | MEMR_PIN_MASK | MEMW_PIN_MASK | MREQ_PIN_MASK | IOR_PIN_MASK);
	SET_DATA_MODE_IN;
	park_loop();
	go_loop();
	c1_parked = 0;
	c1_cmd = 0;
	if (map_sms) busctrl_hw->priority = BUSCTRL_BUS_PRIORITY_PROC1_BITS;
	if (!map_mask) serve_flat();
	else if (map_flash) serve_mapper_flash();
	else if (map_sms) serve_mapper_sms();
	else serve_mapper();
}
#pragma GCC pop_options

#define VC_PERIOD   16683           // us in a frame, to start with
#define VC_MEASURE  256             // frames over which it is measured
#define VC_NEAR     500             // us from where it should be, for a frame flag to count
#define VC_EARLY    16              // us that one early flag can move it
#define VC_STRAYS   3               // this many in a row which are not, but agree with each other
static uint32_t __attribute__((section(".data.vcount"))) vc_period, vc_seen, vc_first;
static int32_t __attribute__((section(".data.vcount"))) vc_late;

static void vcount_start(void) {
	for (uint32_t i = 0; i < sizeof(vc_table); i++) {
		uint32_t line = (VC_INT + i) % VC_LINES;
		vc_table[i] = line > VC_JUMP ? line - 6 : line;
	}
	vc_period = VC_PERIOD;
	vc_scale = (VC_HALVES << 15) / VC_PERIOD;
	vc_first = vc_late = vc_reads = 0;
	vc_base = timer_hw->timerawl;
	vc_seen = vc_flags;
	vc_answer = 1;
}

// A program sees the frame flag some time after the interrupt, never before: so an early
// one moves vc_base most of the way there, a late one only nudges it. One a long way off
// was read late, by a program which had interrupts off, unless the next ones agree: then
// it's vc_base which is wrong.
static void vcount_task(void) {
	static uint32_t frames, strays;
	if (timer_hw->timerawl - vc_base >= vc_period) { vc_base += vc_period; frames++; }
	if (vc_flags == vc_seen) return;
	vc_seen = vc_flags;
	uint32_t at = vc_flag_at;
	int32_t late = at - vc_base;
	if (late > (int32_t)vc_period / 2) late -= vc_period;
	int32_t moved = late - vc_late;
	vc_late = late;
	if (late < -VC_NEAR || late > VC_NEAR) {
		if (moved < -VC_NEAR || moved > VC_NEAR) strays = 0;
		if (++strays >= VC_STRAYS) { vc_base = at; vc_first = strays = 0; }
		return;
	}
	strays = 0;
	if (late < 0) vc_base += late > -VC_EARLY ? late : -VC_EARLY;
	else if (late) vc_base += 1 + late / 32;
	if (!vc_first) { vc_first = at; frames = 0; }
	else if (frames >= VC_MEASURE) {
		uint32_t n = (at - vc_first + VC_PERIOD / 2) / VC_PERIOD;
		vc_period = (at - vc_first + n / 2) / n;
		vc_scale = (VC_HALVES << 15) / vc_period;
		vc_first = at;
		frames = 0;
	}
}

// (diagnostics) answer: does the cart drive $7E. pull: 1 = the data pins' pull-downs on, 2 = pull-ups
void cart_vcount(int answer, int pull, uint32_t out[5]) {
	if (answer >= 0) vc_answer = answer;
	if (pull >= 0) for (int i = 16; i < 24; i++) gpio_set_pulls(i, pull == 2, pull == 1);
	out[0] = vc_answer; out[1] = vc_reads; out[2] = vc_flags; out[3] = vc_period; out[4] = vc_late;
}

static void core1_stop(void) {
	multicore_reset_core1();
	SET_DATA_MODE_IN;
}

static void core1_start(void) {
	for (unsigned i=0; i<sizeof(core1_stack)/4; i++) core1_stack[i] = 0xA5A5A5A5;
	multicore_launch_core1_with_stack(core1_park, core1_stack, sizeof(core1_stack));
}

unsigned cart_core1_stack_free(void) {
	unsigned i=0;
	while (i<sizeof(core1_stack)/4 && core1_stack[i]==0xA5A5A5A5) i++;
	return i*4;
}

// CEROM2 is high most of the time on a powered console, and low with the
// console off (as is everything else).
static bool console_seen(void) {
	for (int i = 0; i < 200; i++)
		if (gpio_get_all() & CEROM2_PIN_MASK) return true;
	return false;
}

// Stop the console in core 1's own program. False if it was not seen to get there.
static bool cart_park(void) {
	core1_stop();
	c1_parked = 0;
	c1_cmd = 1;
	core1_start();
	absolute_time_t t = make_timeout_time_ms(100);
	while (!c1_parked && !time_reached(t));
	last_park = c1_parked;
	return c1_parked;
}

// Start what is in ROM[] from address 0.
static bool cart_unpark(void) {
	c1_cmd = 2;
	absolute_time_t t = make_timeout_time_ms(100);
	while (c1_cmd && !time_reached(t));
	last_boot = !c1_cmd;
	return !c1_cmd;
}

////////////////////////////////////////////////////////////////////////////////////
//                     Flash clock
////////////////////////////////////////////////////////////////////////////////////
// Pages served from the flash need it fast: 240 MHz system clock, flash at half of it.
static void __no_inline_not_in_flash_func(flash_clkdiv)(uint32_t div) {
	uint32_t ints = save_and_disable_interrupts();
	ssi_hw->ssienr = 0; ssi_hw->baudr = div; ssi_hw->rx_sample_dly = 1; ssi_hw->ssienr = 1;
	xip_ctrl_hw->flush = 1;
	while (!(xip_ctrl_hw->stat & XIP_STAT_FLUSH_READY_BITS));
	restore_interrupts(ints);
}

// (the console is parked whenever this is called)
static void flash_fast(bool on) {
	if (on == flash_is_fast) return;
	if (on) {
		set_sys_clock_khz(240000, false);
		flash_clkdiv(2);
	} else {
		flash_clkdiv(PICO_FLASH_SPI_CLKDIV);
		set_sys_clock_khz(250000, false);
	}
	flash_is_fast = on;
}

////////////////////////////////////////////////////////////////////////////////////
//                     Service zone
////////////////////////////////////////////////////////////////////////////////////

// Sleep while keeping USB alive (but without running PC commands).
void usb_sleep_ms(uint32_t ms) {
	absolute_time_t t = make_timeout_time_ms(ms);
	do {
		usb_pump();
		msc_task();
	} while (!time_reached(t));
}

// Bring the service zone (top of ROM[]) to life: only legal while nothing
// above FLAT_SIZE is being served.
static void svc_enter(void) {
	if (svc_active) return;
	// the flash erase/program routines run from the zone (see memmap_sd1000.ld)
	memcpy(__svc_code_start__, __svc_code_source__, __svc_code_end__ - __svc_code_start__);
	memset(__svc_start__, 0, __svc_end__ - __svc_start__);
	svc_active = true;
	mount_fatfs_disk();
	msc_set_media(true);
}

// The zone is about to be overwritten by a ROM.
static void svc_leave(void) {
	if (!svc_active) return;
	msc_set_media(false);
	detach_fatfs_disk();
	svc_active = false;
}

bool cart_svc_active(void) { return svc_active; }
int cart_get_state(void) { return cart_state; }

////////////////////////////////////////////////////////////////////////////////////
//                     Directory
////////////////////////////////////////////////////////////////////////////////////

static int entry_compare(const void* p1, const void* p2)
{
	const DIR_ENTRY* e1 = (const DIR_ENTRY*)p1;
	const DIR_ENTRY* e2 = (const DIR_ENTRY*)p2;
	if (!strcmp(e1->filename, "..")) return -1;
	if (!strcmp(e2->filename, "..")) return 1;
	if (e1->isDir && !e2->isDir) return -1;
	else if (!e1->isDir && e2->isDir) return 1;
	else return strcasecmp(e1->long_filename, e2->long_filename);
}

static int is_valid_file(char *filename) {
	char *ext = strrchr(filename, '.');
	if (!ext || ext == filename) return 0;
	ext++;
	return strcasecmp(ext, "BIN") == 0 || strcasecmp(ext, "ROM") == 0 || strcasecmp(ext, "SMS") == 0
		|| strcasecmp(ext, "SG") == 0 || strcasecmp(ext, "SC") == 0;
}

static bool is_sms(const char *name) {
	const char *ext = strrchr(name, '.');
	return ext && !strcasecmp(ext, ".sms");
}

SVC_BSS static char errorBuf[40];

// Adds up the files in folder p and the folders in it: bytes of every
// file, and how many are ROMs. p is the global path, put back as it was.
static void dir_scan(char *p, int depth, uint32_t *bytes, unsigned *roms) {
	DIR d;
	size_t len = strlen(p);
	if (f_opendir(&d, p) != FR_OK) return;
	while (f_readdir(&d, &fno) == FR_OK && fno.fname[0]) {
		if (fno.fattrib & (AM_HID | AM_SYS)) continue;
		if (fno.fattrib & AM_DIR) {
			if (depth < 4 && len + 2 + strlen(fno.fname) < sizeof(path)) {
				p[len] = '/'; strcpy(p + len + 1, fno.fname);
				dir_scan(p, depth + 1, bytes, roms);
				p[len] = 0;
			}
		} else {
			*bytes += fno.fsize;
			if (is_valid_file(fno.fname)) (*roms)++;
		}
	}
	f_closedir(&d);
}

static int read_directory(char *dirpath) {
	int ret = 0;
	num_dir_entries = 0;
	DIR_ENTRY *dst = files;

	if (!fatfs_is_mounted())
		mount_fatfs_disk();
	if (f_mount(&menu_fs, "", 1) == FR_OK) {
		if (f_opendir(&menu_dir, dirpath) == FR_OK) {
			if (dirpath[0]) {      // not the root: the way back up comes first
				dst->isDir = 1;
				strcpy(dst->filename, "..");
				strcpy(dst->long_filename, "..");
				dst->size = 0;
				dst++;
				num_dir_entries++;
			}
			while (num_dir_entries < MAX_ENTRIES) {
				if (f_readdir(&menu_dir, &fno) != FR_OK || fno.fname[0] == 0) break;
				if (fno.fattrib & (AM_HID | AM_SYS)) continue;
				dst->isDir = fno.fattrib & AM_DIR ? 1 : 0;
				if (!dst->isDir && !is_valid_file(fno.fname)) continue;
				strncpy(dst->long_filename, fno.fname, 63);
				dst->long_filename[63] = 0;
				dst->size = fno.fsize;
				if (fno.altname[0])
					strcpy(dst->filename, fno.altname);
				else {	// no altname when lfn is 8.3
					strncpy(dst->filename, fno.fname, 12);
					dst->filename[12] = 0;
				}
				dst++;
				num_dir_entries++;
			}
			f_closedir(&menu_dir);
		}
		else
			strcpy(errorBuf, "Can't read directory");
		f_mount(0, "", 1);
		qsort(files, num_dir_entries, sizeof(DIR_ENTRY), entry_compare);
		ret = 1;
	}
	else
		strcpy(errorBuf, "Can't read flash memory");
	return ret;
}

////////////////////////////////////////////////////////////////////////////////////
//                     Menu
////////////////////////////////////////////////////////////////////////////////////

/*
 MENU PROTOCOL (version 2, as on PiCOLECO-VR)
 --------------------------------------------
 The menu program (Source/CVBasic/menu.bas) writes a command to $B000
 (MENU_CMD_*), having first written the entry it is about (1 = first on the
 page) to $B001. Command $20+n asks for pages of n entries. We answer through
 the info block at $A000 and then increment its sequence number, which is what
 the menu waits for.

   +0  'P','C'   present once the cart is ready
   +2  2         protocol version
   +3  sequence number
   +4  status    0 ok, 1 = message at +96 is an error
   +5  1 while a PC is connected over USB (kept up to date, no sequence change)
   +6  page, pages (page counts from 0)
   +8  entries on this page, entries in the directory (255 max)
   +10 page as text, "1/3", 6 characters
   +16 firmware version, 16 characters, zero padded
   +32 build date, 16
   +48 current directory, 48
   +96 message, 31
   +127 entry the menu should start on
   +$A80 directory summary as text ("12 items, 14.9M free"), 32
   +$AA0 settings from SD1000.CFG, +$AA4 12 bytes: keys 0-9, *, # that start a ROM (+4: a .sms)
   +$AB0 what this VDP lacks for .sms files, 39 characters (empty: nothing)
   +128 up to 40 entries of 64 bytes:
        +0  flags: 1 directory, 2 cannot be run (too big), 4 a .sms
        +1  size as text, 6 characters, right aligned
        +7  type as text, 8 characters
        +16 name, 48 characters, zero padded
*/
#define INFO        0xA000
#define INFO_ENT(n) (INFO + 128 + (n) * 64)
#define MENU_CMD    0xB000
#define MENU_SEL    0xB001
#define PAGE_MAX    40
#define MENU_CMD_HELLO  6           // menu -> cart: "I have just been started"
static int page_len = 20;       // entries per page: the menu says how many it shows

// settings from SD1000.CFG (see menu_config)
#define OPT_COL40 1
#define OPT_ROW24 2
#define OPT_NOTITLE 4
#define OPT_NOEXT 16
#define OPT_NOBIG 32      // no ROMs over 192k (those are partly served from flash)
static uint8_t menu_opts;
static uint8_t vdp_kind, vdp_ver;     // as the menu reports them: 1 TMS9928A, 2 F18A, 3 PICO9918; its firmware version
// Can the VDP show SMS games? As the menu reports it: 0 yes, or what would it take
static uint8_t vdp_sms;
static const char *const sms_needs[] = {
	"",
	"Set the PICO9918's base VDP to SMS",
	"Needs PICO9918 v2.0+ firmware with SMS",
	"Needs a PICO9918 with SMS as base VDP",
};
static int lastpos;

static const char *menu_msg;        // error to show with the next answer
static uint32_t free_kb;            // free space on the cart, from the last listing
SVC_BSS static FATFS probe_fs;
SVC_BSS static FIL probe_fil;

static void utoa_dec(char *dst, unsigned v) {    // sprintf("%d") without dragging printf in
	char tmp[10];
	int n=0;
	do { tmp[n++] = '0' + (v % 10); v /= 10; } while (v);
	while (n) *dst++ = tmp[--n];
	*dst = 0;
}

// A ROM over 192k that can be run partly from flash (unless big_roms=off)
static bool big_ok(uint32_t size) {
	return !(menu_opts & OPT_NOBIG) && size <= ROM_MAX;
}
static void put_field(unsigned char *d, const char *s, int n) {
	int i = 0;
	for (; i < n && s[i]; i++) d[i] = s[i];
	for (; i < n; i++) d[i] = 0;
}

static void put_right(unsigned char *d, const char *s, int n) {
	int len = strlen(s);
	memset(d, ' ', n);
	if (len > n) len = n;
	memcpy(d + n - len, s, len);
}

// entries da..a-1 of the directory become the page the menu shows
static void filelist(DIR_ENTRY* en, int da, int a)
{
	char txt[12];
	if (a > num_dir_entries) a = num_dir_entries;
	int n = a - da;
	if (n > page_len) n = page_len;
	memset(&ROM[INFO_ENT(0)], 0, PAGE_MAX * 64);
	if (f_mount(&probe_fs, "", 1) == FR_OK) {
		DWORD ncl; FATFS *fs;
		if (f_getfree("", &ncl, &fs) == FR_OK) free_kb = ncl * fs->csize / 2;
		// a folder's size is what is in it
		for (int i = 0; i < n; i++) {
			DIR_ENTRY *e = &en[da + i];
			if (!e->isDir || !strcmp(e->filename, "..")) continue;
			uint32_t bytes = 0; unsigned roms = 0;
			strcpy(path, curPath); strcat(path, "/"); strcat(path, e->filename);
			dir_scan(path, 0, &bytes, &roms);
			e->size = bytes;
		}
		f_mount(0, "", 1);
	}
	for (int i = 0; i < n; i++) {
		DIR_ENTRY *e = &en[da + i];
		unsigned char *d = &ROM[INFO_ENT(i)];
		const char *type = "";
		if (e->isDir) {
			d[0] = 1;
			if (strcmp(e->filename, "..")) {
				utoa_dec(txt, (e->size + 1023) / 1024);
				strcat(txt, "K ");
				put_right(d + 1, txt, 6);
				type = "<DIR>";
			} else type = "<UP>";
		} else {
			utoa_dec(txt, (e->size + 1023) / 1024);
			strcat(txt, e->size > ROM_SIZE && big_ok(e->size) ? "K*" : "K ");   // *: runs partly from flash
			put_right(d + 1, txt, 6);
			if (e->size > ROM_SIZE) {
				if (big_ok(e->size)) type = "Mapper"; else { d[0] = 2; type = "TOO BIG"; }
			}
			else if (e->size <= 48 * 1024) type = "ROM";
			else type = "Mapper";
			if (is_sms(e->filename)) {
				if (!d[0]) type = "SMS";
				d[0] |= 4;
			}
		}
		put_field(d + 7, type, 8);
		if (!e->isDir && (menu_opts & OPT_NOEXT)) {     // the name without .sg / .sc / .rom / .bin
			char nm[64];
			strcpy(nm, e->long_filename);
			char *dot = strrchr(nm, '.');
			if (dot && dot != nm) *dot = 0;
			put_field(d + 16, nm, 48);
		} else
		put_field(d + 16, e->long_filename, 48);
	}
}

// The list area of the 80-column menu, ready drawn: page_len rows of 80
// characters at $8000 and their colours at $9000, which the menu copies to the
// VDP in one go (building them a character at a time in BASIC takes seconds).
// Layout, character codes and colours must match menu.bas.
#define LIST_CHARS  0x8000
#define LIST_ATTRS  0x9000
static void render_list(int n) {
	int total = num_dir_entries;
	int thumb0 = 0, thumb1 = page_len - 1;
	if (total > page_len) {
		thumb0 = fileda * page_len / total;
		thumb1 = thumb0 + page_len * page_len / total;
	}
	for (int i = 0; i < page_len; i++) {
		unsigned char *ch = &ROM[LIST_CHARS + i * 80];
		unsigned char *at = &ROM[LIST_ATTRS + i * 80];
		unsigned char *e = &ROM[INFO_ENT(i)];
		unsigned char colour = 0xE4;                    // grey on dark blue
		memset(ch, ' ', 80);
		if (i < n) {
			for (int k = 0; k < 48; k++) ch[3 + k] = (e[16 + k] >= 32 && e[16 + k] < 127) ? e[16 + k] : ' ';
			memcpy(ch + 55, e + 1, 6);
			for (int k = 0; k < 8; k++) ch[65 + k] = e[7 + k] ? e[7 + k] : ' ';
			if (e[0] & 1) { colour = 0xB4; ch[1] = 13; ch[2] = 14; }  // directory: light yellow, with a folder beside it
			if ((e[0] & 2) || ((e[0] & 4) && vdp_sms)) colour = 0x54;     // cannot run: light blue
			e[0] &= 7; e[15] = 0;
		} else if (n == 0 && i == 1)
			memcpy(ch + 3, "(no ROMs here)", 14);
		ch[0] = 2;                                      // window border
		ch[79] = total <= page_len ? 2 : (i >= thumb0 && i <= thumb1) ? 8 : 7;   // border / scroll bar
		memset(at, colour, 80);
		at[0] = at[79] = 0xE4;
	}
}

// Where the menu was, kept in RAM that a reset of the cart does not clear but
// that does not survive power off.
static struct {
	uint32_t magic;
	uint16_t fileda;
	uint8_t sel, sum;
	char path[80];
} keep __attribute__((section(".uninitialized_data")));
#define KEEP_MAGIC 0x53444B31
static uint8_t keep_sel;

static uint8_t keep_sum(void) {
	uint8_t s = 0x5A + keep.fileda + (keep.fileda >> 8) + keep.sel;
	for (unsigned i = 0; i < sizeof(keep.path); i++) s += keep.path[i];
	return s;
}
static void keep_save(void) {
	keep.magic = 0;
	if (strlen(curPath) >= sizeof(keep.path)) return;
	memset(keep.path, 0, sizeof(keep.path));
	strcpy(keep.path, curPath);
	keep.fileda = fileda;
	keep.sel = keep_sel;
	keep.sum = keep_sum();
	keep.magic = KEEP_MAGIC;
}
// (call with the service zone alive and empty)
static void keep_restore(void) {
	keep_sel = 0;
	if (keep.magic != KEEP_MAGIC || keep.sum != keep_sum() || keep.path[sizeof(keep.path) - 1]) return;
	strcpy(curPath, keep.path);
	fileda = keep.fileda;
	keep_sel = keep.sel;
}

static void text_add(char *d, const char *s) { strcat(d, s); }
static void text_num(char *d, unsigned v) { utoa_dec(d + strlen(d), v); }

// Details of the selected entry for the menu's panel: three rows of 80
// characters at $9D00 (only shown with 48 rows).
#define DETAIL_CHARS 0x9D00
SVC_BSS static unsigned char crc_buf[512];
static uint32_t crc32_update(uint32_t c, const unsigned char *p, int n) {
	static const uint32_t t[16] = {
		0x00000000,0x1DB71064,0x3B6E20C8,0x26D930AC,0x76DC4190,0x6B6B51F4,0x4DB26158,0x5005713C,
		0xEDB88320,0xF00F9344,0xD6D6A3E8,0xCB61B38C,0x9B64C2B0,0x86D3D2D4,0xA00AE278,0xBDBDF21C };
	while (n--) { c ^= *p++; c = t[c & 15] ^ (c >> 4); c = t[c & 15] ^ (c >> 4); }
	return c;
}
static void detail_row(int row, const char *s) {
	unsigned char *d = &ROM[DETAIL_CHARS + row * 80];
	int i = 0;
	memset(d, ' ', 80);
	for (; s[i] && i < 76; i++) d[2 + i] = (s[i] >= 32 && s[i] < 127) ? s[i] : ' ';
	d[0] = d[79] = 2;
}

// SD1000.CFG in the root of the cart, one setting to a line:
//   columns=40        the 40 column menu on an F18A / PICO9918 too
//   rows=24           80x24 on a PICO9918 that could do 80x48
//   title=off         no title screen
//   extensions=off    list names without .sg / .sc / .rom / .bin
//   big_roms=off      no ROMs over 192k (they are partly served from flash)
//   key1=Games/x.sg   key 1 (also 0-9, * and #) starts that ROM, from the title or the menu
// Anything else is ignored (so # starts a comment).
static bool cfg_stale = true;
static uint16_t key_mask;
SVC_BSS static char key_path[12][80];
SVC_BSS static char cfg_buf[1536];
static bool cfg_is(const char *v, const char *want) {
	for (; *want; v++, want++) if ((*v | 0x20) != *want) return false;
	return *v == 0;
}
static void menu_config(void) {
	UINT br = 0;
	cfg_stale = false;
	menu_opts = 0;
	key_mask = 0;
	if (f_mount(&probe_fs, "", 1) != FR_OK) return;
	if (f_open(&probe_fil, "SD1000.CFG", FA_READ) == FR_OK) {
		f_read(&probe_fil, cfg_buf, sizeof(cfg_buf) - 1, &br);
		f_close(&probe_fil);
		cfg_buf[br] = 0;
		for (char *line = cfg_buf, *next; line && *line; line = next) {
			next = strchr(line, '\n');
			if (next) *next++ = 0;
			char *eq = strchr(line, '=');
			if (!eq) continue;
			// key: lower case, no blanks. value: blanks trimmed from both ends
			char *k = line, *ke = eq, *v = eq + 1, *ve = v + strlen(v);
			while (*k == ' ' || *k == '\t') k++;
			while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
			*ke = 0;
			for (char *q = k; *q; q++) if (*q >= 'A' && *q <= 'Z') *q += 32;
			while (*v == ' ' || *v == '\t') v++;
			while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t' || ve[-1] == '\r')) ve--;
			*ve = 0;
			if (!strcmp(k, "columns") && cfg_is(v, "40")) menu_opts |= OPT_COL40;
			else if (!strcmp(k, "rows") && cfg_is(v, "24")) menu_opts |= OPT_ROW24;
			else if (!strcmp(k, "title") && cfg_is(v, "off")) menu_opts |= OPT_NOTITLE;
			else if (!strcmp(k, "extensions") && cfg_is(v, "off")) menu_opts |= OPT_NOEXT;
			else if (!strcmp(k, "big_roms") && cfg_is(v, "off")) menu_opts |= OPT_NOBIG;
			else if (!strncmp(k, "key", 3) && k[3] && !k[4] && *v) {
				int n = k[3] >= '0' && k[3] <= '9' ? k[3] - '0' : -1;     // the keyboard's number keys
				if (*v == '/') v++;
				if (n >= 0 && strlen(v) < sizeof(key_path[0])) { strcpy(key_path[n], v); key_mask |= 1 << n; }
			}
		}
	}
	f_mount(0, "", 1);
}
int cart_menu_opts(void) { return menu_opts; }

static void render_detail(int numfile) {
	static const char hex[] = "0123456789ABCDEF";
	char txt[100];
	DIR_ENTRY *e = files + numfile;
	detail_row(0, ""); detail_row(1, ""); detail_row(2, "");
	if (numfile < 0 || numfile >= num_dir_entries) return;
	strcpy(txt, "Name:   "); text_add(txt, e->long_filename);
	detail_row(0, txt);
	if (!e->isDir && is_sms(e->filename) && vdp_sms) {
		strcpy(txt, "Note:   "); text_add(txt, sms_needs[vdp_sms]);
		detail_row(2, txt);
	}
	if (e->isDir) {
		if (!strcmp(e->filename, "..")) { detail_row(1, "Back to the folder above"); return; }
		uint32_t bytes = 0; unsigned roms = 0;
		strcpy(path, curPath); strcat(path, "/"); strcat(path, e->filename);
		if (f_mount(&probe_fs, "", 1) == FR_OK) { dir_scan(path, 0, &bytes, &roms); f_mount(0, "", 1); }
		strcpy(txt, "Size:   "); text_num(txt, bytes); text_add(txt, " bytes     Type: Folder, ");
		text_num(txt, roms); text_add(txt, roms == 1 ? " ROM" : " ROMs");
		detail_row(1, txt);
		return;
	}
	uint32_t crc = 0xFFFFFFFF, done = 0;
	UINT br = 0;
	bool ok = false;
	strcpy(path, curPath); strcat(path, "/"); strcat(path, e->filename);
	if (f_mount(&probe_fs, "", 1) == FR_OK) {
		if (f_open(&probe_fil, path, FA_READ) == FR_OK) {
			ok = true;
			while (done < e->size) {
				if (f_read(&probe_fil, crc_buf, sizeof(crc_buf), &br) != FR_OK || !br) { ok = false; break; }
				crc = crc32_update(crc, crc_buf, br);
				done += br;
			}
			f_close(&probe_fil);
			strcpy(txt, "Size:   "); text_num(txt, e->size); text_add(txt, " bytes     Type: ");
			text_add(txt, e->size > ROM_SIZE ? (big_ok(e->size) ? "Mapper, partly from flash" : "too big (192K max)") :
			              is_sms(e->filename) ? "Master System" : e->size <= 48 * 1024 ? "ROM" : "Sega mapper");
			if (ok) {
				char *p = txt + strlen(txt);
				crc = ~crc;
				int gap = 76 - 15 - (int)strlen(txt);  // the panel is 76 wide: closer up for a long line
				if (gap > 5) gap = 5;
				if (gap < 1) gap = 1;
				memset(p, ' ', gap); p += gap;
				strcpy(p, "CRC32: "); p += 7;
				for (int i = 28; i >= 0; i -= 4) *p++ = hex[(crc >> i) & 15];
				*p = 0;
			}
			detail_row(1, txt);
		}
		f_mount(0, "", 1);
	}
}

// Everything else in the info block, then tell the menu its answer is ready.
static void menu_done(void) {
	unsigned char *b = &ROM[INFO];
	char txt[16];
	int n = (filea > num_dir_entries ? num_dir_entries : filea) - fileda;
	int pages = (num_dir_entries + page_len - 1) / page_len;
	if (n < 0) n = 0;
	if (pages < 1) pages = 1;
	if (cfg_stale) menu_config();
	ROM[INFO + 0xAA0] = menu_opts;
	for (int k = 0; k < 12; k++) ROM[INFO + 0xAA4 + k] = (key_mask >> k) & 1 ? (is_sms(key_path[k]) ? 5 : 1) : 0;     // keys that start a ROM
	b[2] = 2;
	b[4] = menu_msg ? 1 : 0;
	b[6] =  fileda / page_len;
	b[7] = pages;
	b[8] = n;
	b[9] = num_dir_entries > 255 ? 255 : num_dir_entries;
	utoa_dec(txt,  fileda / page_len + 1);
	strcat(txt, "/");
	utoa_dec(txt + strlen(txt), pages);
	put_right(b + 10, txt, 6);
	put_field(b + 16, PICOLECO_VERSION, 16);
	put_field(b + 32, __DATE__, 16);
	put_field(b + 48, curPath[0] ? curPath : "/", 48);
	put_field(b + 96, menu_msg ? menu_msg : "", 31);
	menu_msg = 0;
	b[127] = keep_sel;                  // entry to start on
	{	// "12 items, 14.9M free" for the window's bottom border
		char t[40];
		t[0] = 0;
		text_num(t, num_dir_entries - (curPath[0] ? 1 : 0));
		text_add(t, " items, ");
		text_num(t, free_kb / 1024); text_add(t, ".");
		text_num(t, (free_kb % 1024) * 10 / 1024);
		text_add(t, "M free");
		put_field(&ROM[INFO + 0xA80], t, 32);
	}
	keep_save();
	render_list(n);
	b[0] = 'P'; b[1] = 'C';
	b[3]++;
}

static void menu_list(int tipo) { // 1=start,2=next page, 3=prev page
	int maxfile=0;
	if (cfg_stale) menu_config();   // the settings decide how names are listed
	switch (tipo) {
	case 1:
		if (!read_directory(curPath)) menu_msg = errorBuf;
		if (fileda>=num_dir_entries) fileda=0;
		filea=fileda+page_len;
		if (filea>num_dir_entries) filea=num_dir_entries;
		filelist(files,fileda,filea);
		break;
	case 2:
		if (filea<num_dir_entries) {
			maxfile=page_len;
			if ((filea+maxfile)>num_dir_entries) maxfile=num_dir_entries-filea;
			fileda=filea;
			filea=fileda+maxfile;
			filelist(files,fileda,filea);
		}
		break;
	case 3:
		if (fileda>=page_len) {
			fileda=fileda-page_len;
			filea=fileda+page_len;
			filelist(files,fileda,filea);
		}
		break;
	}
}

static void dir_up(void) {
	int len = strlen(curPath);
	if (len > 0) {
		while (len && curPath[--len] != '/');
		curPath[len] = 0;
	}
}

// returns 1 when a game was started, 0 when we are still in the menu
static int load_game(void) {
	int numfile = ROM[MENU_SEL] + fileda - 1;
	DIR_ENTRY *entry = files;

	if (numfile<0 || numfile>=num_dir_entries) return 0;
	entry += numfile;
	keep_sel = entry->isDir ? 0 : numfile - fileda;
	if (!entry->isDir) keep_save();
	if (entry->isDir && !strcmp(entry->filename, "..")) {
		// up a directory, back to the page we came from
		dir_up();
		fileda=lastpos;
		lastpos=0;
		menu_list(1);
		return 0;
	}
	if (entry->isDir) {
		if (strlen(curPath) + 14 >= sizeof(curPath)) return 0;
		lastpos=fileda;
		strcat(curPath, "/");
		strcat(curPath, entry->filename);
		fileda=0;
		menu_list(1);
		return 0;
	}
	if (entry->size > ROM_SIZE && !big_ok(entry->size)) {
		menu_msg = (menu_opts & OPT_NOBIG) ? "TOO BIG (192K MAX)" : "TOO BIG (1M MAX)";
		return 0;
	}
	// open by the 8.3 name: it always fits
	strcpy(path, curPath);
	strcat(path, "/");
	strcat(path, entry->filename);
	cart_launch(path);              // (back in the menu if that fails)
	return 1;
}

static void menu_image(void) {
	memset(ROM, 0, FLAT_SIZE);
	memcpy(ROM, menu_rom, sizeof(menu_rom));
	map_mask = 0;
	rom_mapper = 0;
	romsize = 0;
}

void cart_hw(int out[5]) { out[0] = vdp_kind; out[1] = vdp_ver; out[2] = page_len; out[3] = free_kb; out[4] = vdp_sms; }

// (console parked) put the menu in, fill in the first directory page and start it
static void cart_start_menu(void) {
	big_pending = false;
	map_mask = 0;
	map_sms = 0;
	flash_fast(false);
	if (svc_active) svc_leave();        // forget whatever the menu was looking at
	svc_enter();
	menu_image();
	fileda=0;
	lastpos=0;
	curPath[0]=0;
	keep_restore();
	cart_state = CART_MENU;
	menu_list(1);
	if (curPath[0] && num_dir_entries == 0) {   // that folder is gone
		curPath[0]=0; fileda=0; keep_sel=0;
		menu_list(1);
	}
	menu_done();        // the menu waits for this before it reads the list
	cart_unpark();
}

// The PC changed something on the cart (USB drive write, "put", "rm"): once
// it has been quiet for a moment, list the directory again. The menu notices
// the new sequence number and redraws.
static bool fs_dirty;
static absolute_time_t fs_dirty_at;
void cart_fs_changed(void) {
	fs_dirty = true;
	fs_dirty_at = get_absolute_time();
}

static void menu_task(void) {
	ROM[INFO + 5] = usb_connected();    // the menu shows a USB plug while a PC is connected
	if (fs_dirty && absolute_time_diff_us(fs_dirty_at, get_absolute_time()) > 1500000) {
		fs_dirty = false;
		menu_list(1);      // same page if it still exists
		menu_done();
	}

	// (core1 writes this behind the compiler's back)
	int cmd = *(volatile unsigned char *)&ROM[MENU_CMD];
	if (!cmd) return;
	ROM[MENU_CMD] = 0;
	switch (cmd) {
	case MENU_CMD_HELLO:  // the menu was restarted (console reset button): same place
		vdp_kind = 0; vdp_ver = 0; vdp_sms = 0;
		cfg_stale = true;
		menu_list(1);
		break;
	case 1:               // read file list
		fileda=0;
		keep_sel=0;
		menu_list(1);
		break;
	default:
		if (cmd >= 0x60 && cmd < 0x6C) {            // a key that SD1000.CFG gives a ROM
			if (!(key_mask & (1 << (cmd - 0x60)))) { ROM[INFO + 3]++; return; }
			cart_launch(key_path[cmd - 0x60]);      // (the console comes back to the menu if that fails)
			return;
		}
		if (cmd >= 0x50 && cmd <= 0x52) { vdp_kind = cmd - 0x4F; ROM[INFO + 3]++; return; }   // which VDP
		if (cmd >= 0x70 && cmd < 0x74) {            // what it makes of SMS games
			vdp_sms = cmd - 0x70;
			put_field(&ROM[INFO + 0xAB0], sms_needs[vdp_sms], 40);
			ROM[INFO + 3]++;
			return;
		}
		if (cmd >= 0x80) { vdp_ver = cmd & 0x7F; ROM[INFO + 3]++; return; }                   // PICO9918 firmware
		if (cmd <= 0x20 || cmd > 0x20 + PAGE_MAX) return;
		page_len = cmd - 0x20;      // the menu's page size
		fileda -= fileda % page_len;
		menu_list(1);
		break;
	case 7:               // details of the selection, for the panel
		keep_sel=ROM[MENU_SEL]-1;
		render_detail(keep_sel+fileda);
		keep_save();
		ROM[INFO + 3]++;
		return;
	case 2:               // run / open the selection
		if (load_game()) return;     // the console is no longer in this menu
		break;
	case 3:               // next page
		keep_sel=0;
		menu_list(2);
		break;
	case 4:               // previous page
		keep_sel=0;
		menu_list(3);
		break;
	case 5:               // up a directory, back to the page we came from
		dir_up();
		fileda=lastpos;
		lastpos=0;
		menu_list(1);
		break;
	}
	menu_done();
}

////////////////////////////////////////////////////////////////////////////////////
//                     Starting ROMs
////////////////////////////////////////////////////////////////////////////////////

static void map_ram_clear(void) {
	if (map_sms) memset(SMS_RAM, 0, SMS_RAM_MASK + 1);
	else memset(MAP_RAM, 0, MAP_RAM_MASK + 1);
}

// Set up the pages of a mapper ROM. place: where each one is, n_ram of them in ROM[] and the
// rest described by flash_tbl (see cart_launch). 0: they are in file order.
static void mapper_setup(uint32_t size, uint32_t n_ram, uintptr_t *flash_tbl, const uint8_t *place) {
	uint32_t pages = map_sms ? 2 : 4, have = (size + PAGE - 1) / PAGE;
	while (pages < have) pages <<= 1;
	for (uint32_t i = 0; i < MAX_PAGES; i++) {
		uint32_t p = i < have ? i : i % have;
		if (place) p = place[p];
		if (p < n_ram) map_page[i] = (uintptr_t)(ROM + p * PAGE);
		else map_page[i] = (uintptr_t)(flash_tbl + (p - n_ram) * 32) | 1;
	}
	map_ram_clear();
	map_flash = n_ram < have;
	map_mask = pages - 1;
	rom_mapper = 1;
}

// how many pages of a mapper ROM of this size are kept in RAM
static uint32_t ram_pages(uint32_t size) {
	uint32_t have = (size + PAGE - 1) / PAGE;
	if (map_sms) return have < SMS_PAGES ? have : SMS_PAGES;
	return have <= ROM_SIZE / PAGE ? have : ROM_SIZE / PAGE - 1;   // all fill ROM[]; with pages in flash, their tables need room
}

int cart_usb_begin(void) {
	if (cart_state == CART_NOCONSOLE || cart_state == CART_ERROR) return -1;
	cart_park();
	flash_fast(false);
	svc_leave();
	map_mask = 0;
	map_sms = 0;
	memset(ROM, 0, ROM_SIZE);
	return 0;
}

// ROM[] now holds size bytes: start it.
// 0 = ok, 1 = started but the console was not seen restarting
int cart_usb_start(int size, int mapper) {
	if (size > ROM_SIZE) return -3;
	if (mapper == 1 && size > SMS_PAGES * PAGE) { cart_goto_menu(); return -4; }
	map_sms = mapper == 1;
	if (map_sms) { vcount_start(); sms_patch(ROM, size); }
	romsize = size;
	if (size > FLAT_SIZE || map_sms) mapper_setup(size, ROM_SIZE / PAGE, 0, 0);
	else { map_mask = 0; rom_mapper = 0; }
	cart_state = CART_GAME;
	return cart_unpark() ? 0 : 1;
}

// "reset": restart whatever is running
int cart_restart(void) {
	if (cart_state == CART_GAME) {
		cart_park();
		if (rom_mapper) map_ram_clear();
		if (map_flash) {            // from flash: wait for the cache to settle again
			big_hold();
			return 0;
		}
		return cart_unpark() ? 0 : 1;
	}
	return cart_goto_menu();
}

int cart_goto_menu(void) {
	if (cart_state == CART_NOCONSOLE || cart_state == CART_ERROR) return -1;
	cart_park();
	cart_start_menu();
	return last_boot ? 0 : 1;
}

// Running pages from flash, the way PiCOLECO-VR does (after mvancopp1's fork of
// PiCOLECO, https://github.com/mvancopp1/PiCOLECO): a table of where each 512
// bytes of the file are, read through the uncached alias of the flash with the
// flash clock doubled. A cache miss on core 0 holds up core 1's read and makes it
// late, so the console is only let go once the cache has settled: big_wait().
static uint32_t big_miss;
static absolute_time_t big_since, big_from;

static inline uint32_t xip_misses(void) { return xip_ctrl_hw->ctr_acc - xip_ctrl_hw->ctr_hit; }

// the console stays parked until big_wait() lets it go
static void big_hold(void) {
	big_miss = xip_misses();
	big_since = big_from = get_absolute_time();
	big_pending = true;
}

// (from cart_task) start the parked console once nothing has missed the cache
// for a while: long enough to have seen the PC's regular traffic, if there is a PC
static void big_wait(void) {
	absolute_time_t now = get_absolute_time();
	uint32_t m = xip_misses();
	if (m != big_miss) { big_miss = m; big_since = now; }
	if (absolute_time_diff_us(big_since, now) > (tud_mounted() ? 1500000 : 250000)
	 || absolute_time_diff_us(big_from, now) > 6000000) {
		big_pending = false;
		cart_unpark();
	}
}
// The page of the file at 'off', or what there is of it
static bool read_page(FIL *fil, uint32_t off, uint8_t *to, UINT *got) {
	uint32_t n = f_size(fil) - off < PAGE ? f_size(fil) - off : PAGE;
	return f_lseek(fil, off) == FR_OK && f_read(fil, to, n, got) == FR_OK && *got == n;
}

// Only pages in RAM can run code. The first n_ram are there to start with: swap in later ones
// that look like code for those which look the least like it, but never the first two, which
// are where a game starts. Uses ROM[] to read them.
#define KEEP_PAGES  2
static bool code_pages(FIL *fil, uint32_t have, uint32_t n_ram, uint8_t *place) {
	uint8_t code[MAX_PAGES];
	UINT got;
	for (uint32_t p = 0; p < have; p++) {
		if (!read_page(fil, p * PAGE, ROM, &got)) return false;
		int c = sms_code(ROM, got);
		code[p] = c < 255 ? c : 255;
	}
	while (1) {
		uint32_t in = have, out = have;
		for (uint32_t p = KEEP_PAGES; p < have; p++) {
			if (place[p] < n_ram) { if (out == have || code[p] <= code[out]) out = p; }
			else if (p >= n_ram && (in == have || code[p] > code[in])) in = p;
		}
		if (in == have || code[in] < SMS_CODE || code[in] <= code[out]) return true;
		uint8_t t = place[in]; place[in] = place[out]; place[out] = t;
	}
}

// Start a ROM stored on the cart.
// <0: error (the console is left in the menu), 0 ok, 1 started but not seen restarting
int cart_launch(const char *name) {
	FATFS fs;
	FIL fil;
	UINT br;
	int rc = -2;
	uint32_t size;

	if (cart_state == CART_NOCONSOLE || cart_state == CART_ERROR) return -1;
	cart_park();
	flash_fast(false);
	big_pending = false;
	map_mask = 0;
	map_sms = 0;
	// only read access is needed, and that works from the flash copy of the FS map
	svc_leave();
	if (f_mount(&fs, "", 1) != FR_OK) goto fail;
	rc = -3;
	if (f_open(&fil, name, FA_READ) != FR_OK) goto unmount;
	size = f_size(&fil);
	rc = -4;
	if (size < 2 || size > ROM_MAX) goto closefile;
	rc = -5;
	map_sms = is_sms(name);
	if (map_sms) vcount_start();
	if (size <= FLAT_SIZE && !map_sms) {
		memset(ROM, 0, FLAT_SIZE);
		if (f_read(&fil, ROM, size, &br) != FR_OK || br != size) goto closefile;
		rom_mapper = 0;
	} else {
		uint32_t n_ram = ram_pages(size), have = (size + PAGE - 1) / PAGE;
		uint8_t place[MAX_PAGES];
		uintptr_t *tbl = (uintptr_t *)(ROM + ROM_SIZE - (have - n_ram) * 32 * sizeof(uintptr_t));
		for (uint32_t p = 0; p < have; p++) place[p] = p;
		if (map_sms && have > n_ram && !code_pages(&fil, have, n_ram, place)) goto closefile;
		memset(ROM, 0, ROM_SIZE);
		for (uint32_t p = 0; p < have; p++)
			if (place[p] < n_ram && !read_page(&fil, p * PAGE, ROM + place[p] * PAGE, &br)) goto closefile;
		uint8_t *spare = SMS_RAM + SMS_RAM_MASK + 1;            // up to tbl: for patched copies of sectors
		if (map_sms) sms_patch(ROM, n_ram * PAGE);
		for (uint32_t off = 0; off < have * PAGE; off += 512) {
			if (place[off / PAGE] < n_ram) continue;
			const uint8_t *at = ROM;                            // past the end of the file
			unsigned char b;
			if (off < size) {
				if (f_lseek(&fil, off) != FR_OK || f_read(&fil, &b, 1, &br) != FR_OK || br != 1) goto closefile;
				at = flash_fs_sector_xip(fil.sect);
				if (!at) goto closefile;
				bool patched = false;
				if (map_sms && spare + 512 <= (uint8_t *)tbl) {
					memcpy(spare, at, 512);
					patched = sms_patch(spare, 512);
				}
				if (patched) { at = spare; spare += 512; }
				else at += XIP_NOCACHE_NOALLOC_BASE - XIP_BASE; // read past the XIP cache
			}
			tbl[(place[off / PAGE] - n_ram) * 32 + off % PAGE / 512] = (uintptr_t)at;
		}
		mapper_setup(size, n_ram, tbl, place);
	}
	f_close(&fil);
	f_mount(0, "", 1);
	romsize = size;
	cart_state = CART_GAME;
	if (map_flash) {
		flash_fast(true);
		big_hold();
		return 0;
	}
	return cart_unpark() ? 0 : 1;

closefile:
	f_close(&fil);
unmount:
	f_mount(0, "", 1);
fail:
	cart_goto_menu();
	return rc;
}

////////////////////////////////////////////////////////////////////////////////////
//                     Info for the USB port
////////////////////////////////////////////////////////////////////////////////////

void cart_fake_console(bool on) { gpio_set_pulls(CEROM2_PIN, on, !on); }
// (diagnostics) how long one uncached flash read takes with the clocks big ROMs run at:
// tenths of a nanosecond per read, timed over n reads scattered over 1M
static uint32_t __no_inline_not_in_flash_func(flash_read_time)(uint32_t n, uint32_t *ref) {
	const volatile uint32_t *f = (const volatile uint32_t *)XIP_NOCACHE_NOALLOC_BASE;
	uint32_t x = 0, o = 0;
	uint32_t ints = save_and_disable_interrupts();
	uint32_t t0 = timer_hw->timerawl;
	for (uint32_t i = 0; i < n; i++) { x += f[o]; o = (o + 4099) & 0x3FFFF; }
	uint32_t t1 = timer_hw->timerawl;
	restore_interrupts(ints);
	*ref = x;
	return (uint32_t)((uint64_t)(t1 - t0) * 10000 / n);
}
int cart_flashtest(uint32_t khz, uint32_t div, uint32_t dly, uint32_t passes, uint32_t *ref_out) {
	(void)khz; (void)div; (void)dly;
	if (cart_state == CART_NOCONSOLE || cart_state == CART_ERROR) return -1;
	cart_park();
	bool was = flash_is_fast;
	flash_fast(true);
	uint32_t t = flash_read_time(passes ? passes : 20000, ref_out);
	flash_fast(was);
	cart_goto_menu();
	return t;
}
void cart_parktest(uint32_t n1, uint32_t n2, uint32_t *got1, uint32_t *got2) { (void)n1; (void)n2; *got1 = *got2 = 0; }
void cart_boot_stats(uint32_t out[4]) { out[0] = out[1] = out[2] = out[3] = 0; }
int cart_sgm(void) { return 0; }
uint32_t cart_boot_trace(const uint32_t **buf) { *buf = 0; return 0; }

void cart_get_info(cart_info_t *info) {
	info->state = cart_state;
	info->console = console_seen();
	info->mapper = rom_mapper;
	info->romsize = (cart_state == CART_GAME) ? romsize : 0;
	info->svc = svc_active;
	info->parked = last_park;
	info->booted = last_boot;
	info->error = cart_error;
}

////////////////////////////////////////////////////////////////////////////////////
//                     Main
////////////////////////////////////////////////////////////////////////////////////

void cart_init(void)
{
	vreg_set_voltage(VREG_VOLTAGE_1_25);
	set_sys_clock_khz(250000, true);

	gpio_init_mask(ALL_GPIO_MASK);
	gpio_set_dir(DSRAM_PIN, GPIO_OUT);
	gpio_put(DSRAM_PIN, true);
	gpio_set_outover(DSRAM_PIN, GPIO_OVERRIDE_HIGH);   // so core 1 may write GPIO_OUT whole

	// the console is fed the parking program until the menu is ready for it
	core1_stop();               // (left over from before a soft reset)
	c1_parked = 0;
	c1_cmd = 1;
	core1_start();
	svc_enter();
}

// called continuously from the main loop
void cart_task(void)
{
	static absolute_time_t seen;       // last time the console was seen

	if (cart_state == CART_NOCONSOLE) {
		if (console_seen()) {
			seen = get_absolute_time();
			cart_park();
			cart_start_menu();
		}
		return;
	}

	// console switched off while USB keeps us alive
	if (console_seen()) seen = get_absolute_time();
	else if (absolute_time_diff_us(seen, get_absolute_time()) > 200000) {
		cart_park();
		big_pending = false;
		cart_state = CART_NOCONSOLE;
		flash_fast(false);
		svc_leave();
		svc_enter();
		return;
	}

	if (big_pending) big_wait();
	if (map_sms) vcount_task();
	if (cart_state == CART_MENU) menu_task();
}
