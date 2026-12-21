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
//  ROM[]  is the whole 256k of main RAM.
//         Flat (the menu, ROMs up to 64k): ROM[0..0xFFFF] is the console's
//         address space, ROM and RAM alike, as in the original firmware.
//         Sega mapper (ROMs over 64k): pages 0-2 at ROM[0], the console's RAM at
//         ROM[0xC000], pages 3.. from ROM[0x10000] up. What does not fit (ROMs
//         over 240k) is read from where it lies in the flash, 16k page by page,
//         through tables of flash addresses kept at the very top of ROM[]
//         (the method of mvancopp1's PiCOLECO fork).
//  SVC    variables ("service zone") overlay the top 104k of ROM[]: the flash
//         FS map, the directory listing. svc_enter() brings the zone to life,
//         svc_leave() must be called before a ROM is loaded over it.
//  Everything else (USB, stacks, the serving loop) lives in the 8k of scratch RAM.
*/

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
#include "rom.h"
#include "tusb.h"
#include "ff.h"
#include "fatfs_disk.h"
#include "flash_fs.h"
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
#define MAX_PAGES   64              // 1M
#define ROM_MAX     (MAX_PAGES * PAGE)

typedef struct {
	char isDir;
	char long_filename[32];
} DIR_ENTRY;
#define MAX_ENTRIES 255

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
	0x3E, 0x80, 0xD3, 0xBF,     // R1 = $80: 16k, blank, no interrupt
	0x3E, 0x81, 0xD3, 0xBF,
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

// Sega mapper with pages in the flash: slow to read, so the byte is fetched as
// soon as the address has settled, before MREQ falls.
// a word of a flash page: one uncached read fetches 4 bytes anyway
static inline uint32_t flash_word(uintptr_t e, uint32_t w) {
	uint32_t o = w & (PAGE - 1);
	return ((const uint32_t *)((const uint8_t **)(e - 1))[o >> 9])[(o & 511) >> 2];
}

// Pages in flash are kept a word at a time: the word being run, the next one
// (fetched as soon as the word before it is in use), and the word at whatever
// address the Z80 puts out before it asks (a jump's target).
static void __not_in_flash_func(serve_mapper_flash)(void) {
	uintptr_t slot[4];
	uint32_t pins, addr, mask = map_mask;
	uint32_t cur_w = ~0u, cur = 0, nxt_w = ~0u, nxt = 0, pre_w = ~0u, pre = 0;
	for (int i = 0; i < 3; i++) slot[i] = map_page[i];
	while (1) {
		while ((pins = gpio_get_all()) & MREQ_PIN_MASK) {
			uint32_t w = pins & BUS_PIN_MASK & ~3u;
			if (w != cur_w && w != nxt_w && w != pre_w && w < RAM_AT && (slot[w >> 14] & 1)
			    && (gpio_get_all() & ((BUS_PIN_MASK & ~3u) | MREQ_PIN_MASK)) == (w | MREQ_PIN_MASK)) {
				pre = flash_word(slot[w >> 14], w);
				pre_w = w;
			}
		}
		addr = pins & BUS_PIN_MASK;
		if (!(pins & MEMR_PIN_MASK)) {
			uintptr_t e = slot[(addr >> 14) & 3];
			uint32_t d, w = addr & ~3u;
			if (addr >= RAM_AT) d = MAP_RAM[addr & MAP_RAM_MASK];
			else if (!(e & 1)) d = ((const uint8_t *)e)[addr & (PAGE - 1)];
			else {
				if (w != cur_w) {
					if (w == nxt_w) cur = nxt;
					else if (w == pre_w) cur = pre;
					else cur = flash_word(e, w);
					cur_w = w;
				}
				d = cur >> ((addr & 3) * 8);
			}
			gpio_put_masked(DATA_PIN_MASK, (d & 0xFF) << 16);
			SET_DATA_MODE_OUT;
			while (!(gpio_get_all() & (MEMR_PIN_MASK | MREQ_PIN_MASK)));
			SET_DATA_MODE_IN;
			uint32_t n = cur_w + 4;
			if (n != nxt_w && n < RAM_AT && (slot[n >> 14] & 1)) {
				nxt = flash_word(slot[n >> 14], n);
				nxt_w = n;
			}
		} else if (!(pins & MEMW_PIN_MASK)) {
			uint32_t v = (gpio_get_all() & DATA_PIN_MASK) >> 16;
			if (addr >= RAM_AT) {
				MAP_RAM[addr & MAP_RAM_MASK] = v;
				if (addr >= 0xFFFD) { slot[addr - 0xFFFD] = map_page[v & mask]; cur_w = nxt_w = pre_w = ~0u; }
			}
			while (!(gpio_get_all() & MEMW_PIN_MASK));
		}
	}
}

// core 1's entry: park the console, and on c1_cmd = 2 restart it into ROM[].
static void __not_in_flash_func(core1_park)(void) {
	gpio_set_dir_in_masked(BUS_PIN_MASK | MEMR_PIN_MASK | MEMW_PIN_MASK | MREQ_PIN_MASK);
	SET_DATA_MODE_IN;
	park_loop();
	go_loop();
	c1_parked = 0;
	c1_cmd = 0;
	if (!map_mask) serve_flat();
	else if (map_flash) serve_mapper_flash();
	else serve_mapper();
}
#pragma GCC pop_options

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

static int read_directory(char *dirpath) {
	num_dir_entries = 0;
	DIR_ENTRY *dst = files;
	if (f_mount(&menu_fs, "", 1) != FR_OK) return 0;
	if (f_opendir(&menu_dir, dirpath) == FR_OK) {
		while (num_dir_entries < MAX_ENTRIES) {
			if (f_readdir(&menu_dir, &fno) != FR_OK || fno.fname[0] == 0) break;
			if (fno.fattrib & (AM_HID | AM_SYS)) continue;
			dst->isDir = fno.fattrib & AM_DIR ? 1 : 0;
			if (!dst->isDir && !is_valid_file(fno.fname)) continue;
			strncpy(dst->long_filename, fno.fname, 31);
			dst->long_filename[31] = 0;
			dst++;
			num_dir_entries++;
		}
		f_closedir(&menu_dir);
	}
	f_mount(0, "", 1);
	qsort(files, num_dir_entries, sizeof(DIR_ENTRY), entry_compare);
	return 1;
}

////////////////////////////////////////////////////////////////////////////////////
//                     Menu (the original SD-1000 menu and its mailbox)
////////////////////////////////////////////////////////////////////////////////////
/*
 The menu program writes a command to 50000 and its parameter to 50001, and
 waits for 49999 to read 1. The list is at 50002 (20 names of 32), a directory
 flag for each at 51000, and from/to/total at 51030.
*/
#define MB_DONE  49999
#define MB_CMD   50000
#define MB_PARAM 50001
#define MB_LIST  50002
#define MB_DIRS  51000

static void filelist(int da, int a)
{
	char name[40];
	memset(&ROM[MB_LIST], 0, 32*20);
	for (int n = 0; n < (a-da); n++) {
		memset(name, 0, sizeof(name));
		if (files[n+da].isDir) { strcpy(name, "DIR->"); ROM[MB_DIRS+n] = 1; }
		else ROM[MB_DIRS+n] = 0;
		strncat(name, files[n+da].long_filename, 31);
		for (int i = 0; i < 31; i++) {
			unsigned char c = name[i];
			ROM[MB_LIST+i+(n*32)] = c <= 20 ? 32 : c;
		}
	}
	ROM[51030]=da; ROM[51031]=a; ROM[51032]=num_dir_entries;
}

static void menu_page(int tipo) {   // 1 = start, 2 = next page, 3 = previous page
	int maxfile = 20;
	if (tipo == 1) {
		read_directory(curPath);
		fileda = 0;
		if (maxfile > num_dir_entries) maxfile = num_dir_entries;
		filea = fileda + maxfile;
		filelist(fileda, filea);
	} else if (tipo == 2 && filea < num_dir_entries) {
		if (filea + maxfile > num_dir_entries) maxfile = num_dir_entries - filea;
		fileda = filea;
		filea = fileda + maxfile;
		filelist(fileda, filea);
	} else if (tipo == 3 && fileda >= 20) {
		fileda -= 20;
		filea = fileda + 20;
		filelist(fileda, filea);
	}
}

static void dir_up(void) {
	int len = strlen(curPath);
	if (len > 0) {
		while (len && curPath[--len] != '/');
		curPath[len] = 0;
	}
}

static void menu_image(void) {
	memset(ROM, 0, FLAT_SIZE);
	memcpy(ROM, _actest, sizeof(_actest));
	map_mask = 0;
	rom_mapper = 0;
	romsize = 0;
}

// (console parked) put the menu in and start it
static void cart_start_menu(void) {
	big_pending = false;
	map_mask = 0;
	flash_fast(false);
	svc_enter();
	curPath[0] = 0;
	menu_image();
	cart_state = CART_MENU;
	cart_unpark();
}

static void menu_select(void) {
	int numfile = ROM[MB_PARAM] + fileda - 1;
	if (numfile < 0 || numfile >= num_dir_entries) { ROM[MB_DONE] = 1; return; }
	if (files[numfile].isDir) {
		if (strlen(curPath) + strlen(files[numfile].long_filename) + 2 < sizeof(curPath)) {
			strcat(curPath, "/");
			strcat(curPath, files[numfile].long_filename);
		}
		menu_page(1);
		ROM[MB_DONE] = 1;
		return;
	}
	strcpy(path, curPath);
	strcat(path, "/");
	strcat(path, files[numfile].long_filename);
	memset(&ROM[MB_LIST], 0, 256);
	strncpy((char *)&ROM[MB_LIST], path, 255);
	usb_sleep_ms(700);              // the menu shows the name and gets out of the way
	cart_launch(path);              // (back in the menu if that fails)
}

static void menu_task(void) {
	int cmd = ROM[MB_CMD];
	if (!cmd) return;
	ROM[MB_CMD] = 0;
	switch (cmd) {
	case 1: menu_page(1); ROM[MB_DONE] = 1; break;      // read file list
	case 2: menu_select(); break;                       // run file / open directory
	case 3: menu_page(2); ROM[MB_DONE] = 1; break;      // next page
	case 4: menu_page(3); ROM[MB_DONE] = 1; break;      // previous page
	case 5: dir_up(); menu_page(1); ROM[MB_DONE] = 1; break;
	}
}

void cart_fs_changed(void) {
	// (the original menu has no way to be told)
}

////////////////////////////////////////////////////////////////////////////////////
//                     Starting ROMs
////////////////////////////////////////////////////////////////////////////////////

// ROM[] holds the first min(size, n_ram pages) of a mapper ROM in file order,
// as on PiCOLECO-VR: set the pages up. Pages from n_ram up are described by
// flash_tbl (see cart_launch).
static void mapper_setup(uint32_t size, uint32_t n_ram, uintptr_t *flash_tbl) {
	uint32_t pages = 4, have = (size + PAGE - 1) / PAGE;
	while (pages < have) pages <<= 1;
	for (uint32_t i = 0; i < MAX_PAGES; i++) {
		uint32_t p = i < have ? i : i % have;
		if (p < n_ram) map_page[i] = (uintptr_t)(ROM + p * PAGE);
		else map_page[i] = (uintptr_t)(flash_tbl + (p - n_ram) * 32) | 1;
	}
	memset(MAP_RAM, 0, MAP_RAM_MASK + 1);
	map_flash = n_ram < have;
	map_mask = pages - 1;
	rom_mapper = 1;
}

// how many pages of a mapper ROM of this size are kept in RAM
static uint32_t ram_pages(uint32_t size) {
	uint32_t have = (size + PAGE - 1) / PAGE;
	return have <= 16 ? have : 15;      // 16 fill ROM[]; with pages in flash, their tables need room
}

int cart_usb_begin(void) {
	if (cart_state == CART_NOCONSOLE || cart_state == CART_ERROR) return -1;
	cart_park();
	flash_fast(false);
	svc_leave();
	map_mask = 0;
	memset(ROM, 0, ROM_SIZE);
	return 0;
}

// ROM[] now holds size bytes: start it.
// 0 = ok, 1 = started but the console was not seen restarting
int cart_usb_start(int size, int mapper) {
	(void)mapper;
	if (size > ROM_SIZE) return -3;
	romsize = size;
	if (size > FLAT_SIZE) mapper_setup(size, 16, 0);
	else { map_mask = 0; rom_mapper = 0; }
	cart_state = CART_GAME;
	return cart_unpark() ? 0 : 1;
}

// "reset": restart whatever is running
int cart_restart(void) {
	if (cart_state == CART_GAME) {
		cart_park();
		if (rom_mapper) memset(MAP_RAM, 0, MAP_RAM_MASK + 1);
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
	// only read access is needed, and that works from the flash copy of the FS map
	svc_leave();
	if (f_mount(&fs, "", 1) != FR_OK) goto fail;
	rc = -3;
	if (f_open(&fil, name, FA_READ) != FR_OK) goto unmount;
	size = f_size(&fil);
	rc = -4;
	if (size < 2 || size > ROM_MAX) goto closefile;
	rc = -5;
	if (size <= FLAT_SIZE) {
		memset(ROM, 0, FLAT_SIZE);
		if (f_read(&fil, ROM, size, &br) != FR_OK || br != size) goto closefile;
		rom_mapper = 0;
	} else {
		uint32_t n_ram = ram_pages(size), have = (size + PAGE - 1) / PAGE;
		uint32_t in_ram = n_ram * PAGE < size ? n_ram * PAGE : size;
		uintptr_t *tbl = (uintptr_t *)(ROM + ROM_SIZE - (have - n_ram) * 32 * sizeof(uintptr_t));
		memset(ROM, 0, ROM_SIZE);
		if (f_read(&fil, ROM, in_ram, &br) != FR_OK || br != in_ram) goto closefile;
		for (uint32_t off = n_ram * PAGE; off < have * PAGE; off += 512) {
			const uint8_t *at = ROM;                            // past the end of the file
			unsigned char b;
			if (off < size) {
				if (f_lseek(&fil, off) != FR_OK || f_read(&fil, &b, 1, &br) != FR_OK || br != 1) goto closefile;
				at = flash_fs_sector_xip(fil.sect);
				if (!at) goto closefile;
				at += XIP_NOCACHE_NOALLOC_BASE - XIP_BASE;      // read past the XIP cache
			}
			tbl[(off - n_ram * PAGE) >> 9] = (uintptr_t)at;
		}
		mapper_setup(size, n_ram, tbl);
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
int cart_flashtest(uint32_t khz, uint32_t div, uint32_t dly, uint32_t passes, uint32_t *ref_out) {
	(void)khz; (void)div; (void)dly; (void)passes; *ref_out = 0; return -1;
}
void cart_parktest(uint32_t n1, uint32_t n2, uint32_t *got1, uint32_t *got2) { (void)n1; (void)n2; *got1 = *got2 = 0; }
void cart_boot_stats(uint32_t out[4]) { out[0] = out[1] = out[2] = out[3] = 0; }
void cart_hw(int out[4]) { out[0] = out[1] = out[2] = out[3] = 0; }
int cart_menu_opts(void) { return 0; }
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
	if (cart_state == CART_MENU) menu_task();
}
