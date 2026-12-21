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
//
*/




#ifndef __FLASH_FS_H__
#define __FLASH_FS_H__

#include <stdbool.h>
#include <stdint.h>

int flash_fs_mount();
void flash_fs_create();
void flash_fs_sync();
void flash_fs_read_FAT_sector(uint16_t fat_sector, void *buffer);
void flash_fs_write_FAT_sector(uint16_t fat_sector, const void *buffer);
bool flash_fs_verify_FAT_sector(uint16_t fat_sector, const void *buffer);
void flash_fs_detach();     // sync, then serve reads from the flash copy of the map (RAM tables no longer needed)
bool flash_fs_attached();   // RAM tables valid, writes allowed
bool flash_fs_present();    // a flash FS exists
const uint8_t *flash_fs_sector_xip(uint16_t fat_sector);    // a FAT sector's place in flash, or 0
bool flash_fs_blank();      // nothing there at all (new cart): safe to format unasked
bool flash_fs_dirty();      // map changes not yet written to flash

#endif