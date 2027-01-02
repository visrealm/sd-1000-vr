/*
//                       PiCOLECO MultiCART by Andrea Ottaviani 2024
//
//  COLECOVISION  multicart based on Raspberry Pico board -
//
//  More info on https://github.com/aotta/ 
//
//   parts of code are directly from the A8PicoCart project by Robin Edwards 2023
//
*/

#ifndef __CART_H__
#define __CART_H__

#include <stdbool.h>
#include <stdint.h>

#define PICOLECO_VERSION "2.1.1-vr"

#define FLAG_MASK       0x0F000000L
#define ROM_SIZE        (192*1024)

extern unsigned char ROM[];     // all of main RAM (memmap_picoleco.ld)

enum { CART_NOCONSOLE = 0, CART_MENU, CART_GAME, CART_ERROR };

typedef struct {
    int state, mapper, romsize, error;
    bool console, svc, parked, booted;
} cart_info_t;

void cart_init(void);
void cart_task(void);
void cart_get_info(cart_info_t *info);
int  cart_get_state(void);
bool cart_svc_active(void);

// USB side (see usb_cmd.c). 0 = ok, 1 = done but the console was not seen
// restarting, <0 = error
int  cart_usb_begin(void);
int  cart_usb_start(int size, int mapper);
int  cart_restart(void);
int  cart_goto_menu(void);
int  cart_launch(const char *name);
void cart_fake_console(bool on);
int cart_flashtest(uint32_t khz, uint32_t div, uint32_t dly, uint32_t passes, uint32_t *ref_out);
void cart_vcount(int answer, int pull, uint32_t out[5]);
void cart_parktest(uint32_t n1, uint32_t n2, uint32_t *got1, uint32_t *got2);
unsigned cart_core1_stack_free(void);
void cart_boot_stats(uint32_t out[4]);
void cart_hw(int out[5]);            // VDP kind (0 unknown, 1 TMS9928A, 2 F18A, 3 PICO9918), its version, menu rows, free KB, what SMS games lack (0 nothing)
int cart_menu_opts(void);             // PICOLECO.CFG: 1 = no 80 columns, 2 = no 48 rows
int cart_sgm(void);                  // 1 once the menu has reported a Super Game Module
bool usb_connected(void);
void cart_fs_changed(void);       // the PC wrote to the filesystem
uint32_t cart_boot_trace(const uint32_t **buf);

void usb_sleep_ms(uint32_t ms);
// guarded calls into the USB stack (main.c): a TinyUSB panic restarts USB
void usb_pump(void);                                // tud_task()
void usb_flush(void);                               // tud_cdc_write_flush()
unsigned usb_write(const void *buf, unsigned n);    // tud_cdc_write()
unsigned usb_read(void *buf, unsigned n);           // tud_cdc_read()
unsigned usb_restarts(void);
void usb_cmd_task(void);

// msc_disk.c
void msc_set_media(bool present);
void msc_media_bounce(void);
bool msc_busy(void);
void msc_task(void);

#endif
