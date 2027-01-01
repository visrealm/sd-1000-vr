/*
//                       PiCOLECO MultiCART by Andrea Ottaviani 2024
//
//  COLECOVISION  multicart based on Raspberry Pico board -
//
//  More info on https://github.com/aotta/ 
//
//   parts of code are directly from the A8PicoCart project by Robin Edwards 2023
//  
//   Needs to be a release NOT debug build for the cartridge emulation to work
// 
//   Edit myboard.h depending on the type of flash memory on the pico clone//
//
//   v. 1.0 2024-05-15 : Initial version for Pi Pico 
//   usb-256k          : USB and the cartridge now run side by side, so the
//                       cart can be plugged into the PC while in the console
//
*/

#include "hardware/timer.h"
#include <string.h>

#include "pico/stdlib.h"
#include "pico/time.h"
#include "hardware/sync.h"
#include "tusb.h"
#include "hardware/structs/usb.h"

#include "cart.h"
#include "fatfs_disk.h"
#include "flash_fs.h"

extern char __StackBottom[], __StackTop[];

// fill the unused part of the core 0 stack so "info" can report the high water mark
static void __attribute__((noinline)) stack_paint(void)
{
  char *sp = (char *)__builtin_frame_address(0) - 64;
  for (char *p = __StackBottom; p < sp; p++) *p = 0xA5;
}

unsigned stack_free(void)
{
  char *p = __StackBottom;
  while (p < __StackTop && *p == (char)0xA5) p++;
  return (unsigned)(p - __StackBottom);
}

//--------------------------------------------------------------------+
// USB stack guard
//--------------------------------------------------------------------+
// The RP2040 TinyUSB port panic()s on some conditions that a slow or
// re-enumerating host can provoke (seen on hardware: "ep 80 was already
// available", when a stale SETUP is processed after a bus reset). A panic
// would stop core 0 for good, and with it the menu and all of USB. So every
// call into the stack that can start a transfer goes through usb_guard():
// a panic inside it unwinds to here and USB is restarted from scratch, which
// the PC sees as an unplug + replug. The cartridge side is not affected.

static intptr_t *usb_jb;        // innermost active guard (core 0, thread mode)
static unsigned usb_restart_count;

unsigned usb_restarts(void) { return usb_restart_count; }
// A PC is talking to us: it sends a frame number every millisecond while it is.
// (With no way to sense VBUS, an unplugged cable looks like nothing at all, and
// the idle lines float instead of reading as a suspended bus.)
bool usb_connected(void)
{
  static uint32_t last_frame, last_change;
  uint32_t frame = usb_hw->sof_rd, now = timer_hw->timerawl;
  if (frame != last_frame) { last_frame = frame; last_change = now; }
  return tud_mounted() && (now - last_change) < 200000;
}

void __attribute__((noreturn)) picoleco_panic(const char *fmt, ...)
{
  (void)fmt;
  uint32_t ipsr;
  pico_default_asm_volatile("mrs %0, ipsr" : "=r" (ipsr));
  if (usb_jb && get_core_num() == 0 && ipsr == 0) __builtin_longjmp(usb_jb, 1);
  while (1) tight_loop_contents();
}

static void __attribute__((noinline)) usb_guard(void (*fn)(void *), void *arg)
{
  intptr_t jb[5];
  intptr_t *volatile prev = usb_jb;
  if (!__builtin_setjmp(jb)) {
    usb_jb = jb;
    fn(arg);
    usb_jb = prev;
    return;
  }
  // panic inside fn
  usb_jb = prev;
  if (prev) __builtin_longjmp(prev, 1);   // nested: let the outermost guard handle it
  restore_interrupts(0);                  // (thread mode, nothing should have them off)
  usb_restart_count++;
  tud_deinit(0);
  tusb_init();
}

struct usb_io { void *buf; unsigned n; unsigned r; };
static void g_task(void *a)  { (void)a; tud_task(); }
static void g_flush(void *a) { (void)a; tud_cdc_write_flush(); }
static void g_write(void *a) { struct usb_io *io = a; io->r = tud_cdc_write(io->buf, io->n); }
static void g_read(void *a)  { struct usb_io *io = a; io->r = tud_cdc_read(io->buf, io->n); }

void usb_pump(void)  { usb_guard(g_task, 0); }
void usb_flush(void) { usb_guard(g_flush, 0); }
unsigned usb_write(const void *buf, unsigned n) { struct usb_io io = { (void *)buf, n, 0 }; usb_guard(g_write, &io); return io.r; }
unsigned usb_read(void *buf, unsigned n)        { struct usb_io io = { buf, n, 0 }; usb_guard(g_read, &io); return io.r; }

int main(void)
{
  stack_paint();
  cart_init();      // clocks, pins, service zone (flash FS)
  // The console is already being served. After a reset that was not a power
  // cycle the PC must see us gone from the bus for long enough to notice,
  // or it keeps talking to a device that no longer has its address.
  while (timer_hw->timerawl < 500000) tight_loop_contents();
  tusb_init();

  while (1) {
    usb_pump();     // tinyusb device task
    msc_task();
    usb_cmd_task(); // commands from the PC on the CDC port
    cart_task();    // console detection + menu
  }
  return 0;
}

//--------------------------------------------------------------------+
// Device callbacks
//--------------------------------------------------------------------+

// Invoked when device is mounted
void tud_mount_cb(void)
{
  // first time on a PC: make the filesystem (only possible while no game is loaded).
  // Only on a cart that has never held one: storage that has data but no valid
  // signature is left as it is, for the user to decide ("format" over USB).
  if (cart_svc_active() && !fatfs_is_mounted() && flash_fs_blank()) {
    create_fatfs_disk();
    msc_set_media(false);
    msc_set_media(true);
  } else if (cart_svc_active() && fatfs_is_mounted()) {
    // a new PC has not read anything yet: drop dirty flags left by the last one
    fatfs_disk_tidy();
  }
}

// Invoked when device is unmounted
void tud_umount_cb(void)
{
}

// Invoked when usb bus is suspended
void tud_suspend_cb(bool remote_wakeup_en)
{
  (void) remote_wakeup_en;
}

// Invoked when usb bus is resumed
void tud_resume_cb(void)
{
}
