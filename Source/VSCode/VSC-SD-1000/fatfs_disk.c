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



#include "ff.h"
#include "diskio.h"
#include "fatfs_disk.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "pico/stdlib.h"
#include "hardware/flash.h"

bool flashfs_is_mounted = false;

#define VOLUME_LABEL "SD-1000-VR"
#define OLD_LABEL    "SD-1000"     // what drives made before were called

// a drive still named as before gets the new name (its files stay as they are)
static void relabel_old_drive(void)
{
    FATFS fs;
    char label[12];
    if (f_mount(&fs, "", 1) != FR_OK) return;
    if (f_getlabel("", label, 0) == FR_OK && !strcasecmp(label, OLD_LABEL))
        f_setlabel(VOLUME_LABEL);
    f_mount(0, "", 0);
}

bool mount_fatfs_disk()
{
    int err = flash_fs_mount();
    if (err) {
        flashfs_is_mounted = false;
        return false;
    }
    flashfs_is_mounted = true;
    relabel_old_drive();
    return true;
}

// Service zone is going away (a ROM is about to be loaded over it): flush and
// carry on read-only from the flash copy of the sector map.
void detach_fatfs_disk()
{
    flash_fs_detach();
    flashfs_is_mounted = flash_fs_present();
}

bool fatfs_is_mounted() { return flashfs_is_mounted; }

void create_fatfs_disk()
{
    flash_fs_create();
    flashfs_is_mounted = true;

    // now create a fatfs on the flash_fs filesystem :-)

    FATFS fs;           /* Filesystem object */
    FIL fil;            /* File object */
    FRESULT res;        /* API result code */
    BYTE work[FF_MAX_SS]; /* Work area (larger is better for processing time) */

    /* Format the default drive with default parameters */
    res = f_mkfs("", 0, work, sizeof work);
    f_mount(&fs, "", 0);
    f_setlabel(VOLUME_LABEL);
    res = f_open(&fil, "WELCOME.TXT", FA_CREATE_NEW | FA_WRITE);
    f_puts("Colecovision PicoCart\r\n(c)2024 AOtta\r\nDrag ROM files in here!\r\n", &fil);
    f_close(&fil);
    f_mount(0, "", 0);
}

uint32_t fatfs_disk_read(uint8_t* buff, uint32_t sector, uint32_t count)
{	
//	printf("fatfs_disk_read sector=%d, count=%d\n", sector, count);
    if (!flashfs_is_mounted) return RES_ERROR;
    if (sector < 0 || sector >= SECTOR_NUM)
			return RES_PARERR;

    /* copy data to buffer */
    for (int i=0; i<count; i++)
        flash_fs_read_FAT_sector(sector + i, buff + (i*SECTOR_SIZE));
    return RES_OK;
}

uint32_t fatfs_disk_write(const uint8_t* buff, uint32_t sector, uint32_t count)
{
// 	printf("fatfs_disk_write sector=%d, count=%d\n", sector, count);
    if (!flashfs_is_mounted || !flash_fs_attached()) return RES_ERROR;
    if (sector < 0 || sector >= SECTOR_NUM)
        return RES_PARERR;

    /* copy data to buffer */
    for (int i=0; i<count; i++) {
        flash_fs_write_FAT_sector(sector + i, buff + (i*SECTOR_SIZE));
        // verify
        if (!flash_fs_verify_FAT_sector(sector + i, buff + (i*SECTOR_SIZE))) {
            return RES_ERROR;
        }
    }
    return RES_OK;
}

void fatfs_disk_sync()
{
    flash_fs_sync();
}