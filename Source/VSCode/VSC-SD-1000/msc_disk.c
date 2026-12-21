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
//   usb-256k          : drive stays available while plugged into a running
//                       console; medium is "removed" while a game is loaded
//
*/

#include "tusb.h"
#include "pico/time.h"
#include "fatfs_disk.h"
#include "cart.h"

// whether host does safe-eject
static bool ejected = false;

// The drive only has a "disk in it" while the service zone is alive (menu, or
// no console). While a game runs the medium is reported as removed, and when
// it comes back (or the firmware changed files itself) the host is told the
// medium changed so that it re-reads the directory.
static bool media_present = false;
static bool media_changed = false;      // unit attention pending
static bool bounce = false;             // medium briefly "out" after a firmware-side change
static absolute_time_t bounce_until;
static bool sync_pending = false;
static absolute_time_t sync_at;
static bool written = false;
static absolute_time_t last_write;

void msc_set_media(bool present)
{
  if (present && !media_present) { media_changed = true; ejected = false; }
  media_present = present;
  if (!present) { sync_pending = false; bounce = false; written = false; }
}

// firmware modified the filesystem behind the host's back
void msc_media_bounce(void)
{
  if (!media_present) return;
  bounce = true;
  media_changed = true;
  bounce_until = make_timeout_time_ms(1500);
}

static bool media_ready(void)
{
  return media_present && !ejected && !bounce;
}

// host wrote to the drive within the last second, or the map is not flushed yet
bool msc_busy(void)
{
  if (sync_pending) return true;
  if (written && absolute_time_diff_us(last_write, get_absolute_time()) < 1000000) return true;
  written = false;
  return false;
}

// called from the main loop
void msc_task(void)
{
  if (sync_pending && time_reached(sync_at)) {
    sync_pending = false;
    fatfs_disk_sync();
  }
  if (bounce && time_reached(bounce_until))
    bounce = false;
}

static bool not_ready(uint8_t lun)
{
  if (media_ready()) return false;
  // Additional Sense 3A-00 is NOT_FOUND
  tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3a, 0x00);
  return true;
}

// Invoked when received SCSI_CMD_INQUIRY
// Application fill vendor id, product id and revision with string up to 8, 16, 4 characters respectively
void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16], uint8_t product_rev[4])
{
  (void) lun;

  const char vid[] = "PicoCart";
  const char pid[] = "Mass Storage";
  const char rev[] = "1.0";

  memcpy(vendor_id  , vid, strlen(vid));
  memcpy(product_id , pid, strlen(pid));
  memcpy(product_rev, rev, strlen(rev));
}

// Invoked when received Test Unit Ready command.
// return true allowing host to read/write this LUN e.g SD card inserted
bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
  if (not_ready(lun)) return false;

  if (media_changed) {
    // 28-00: not ready to ready change, medium may have changed
    media_changed = false;
    tud_msc_set_sense(lun, SCSI_SENSE_UNIT_ATTENTION, 0x28, 0x00);
    return false;
  }
  return true;
}

// Invoked when received SCSI_CMD_READ_CAPACITY_10 and SCSI_CMD_READ_FORMAT_CAPACITY to determine the disk size
// Application update block count and block size
void tud_msc_capacity_cb(uint8_t lun, uint32_t* block_count, uint16_t* block_size)
{
  (void) lun;

  *block_count = SECTOR_NUM;
  *block_size  = SECTOR_SIZE;
}

// Invoked when received Start Stop Unit command
// - Start = 0 : stopped power mode, if load_eject = 1 : unload disk storage
// - Start = 1 : active mode, if load_eject = 1 : load disk storage
bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject)
{
  (void) lun;
  (void) power_condition;

  if ( load_eject )
  {
    if (start)
    {
      // load disk storage
    }else
    {
      // unload disk storage
      if (sync_pending) { sync_pending = false; fatfs_disk_sync(); }
      ejected = true;
    }
  }

  return true;
}

// Callback invoked when received READ10 command.
// Copy disk's data to buffer (up to bufsize) and return number of copied bytes.
int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void* buffer, uint32_t bufsize)
{
  if (not_ready(lun)) return -1;
  if(offset != 0) return -1;
  if(bufsize != SECTOR_SIZE) return -1;

  uint32_t status = fatfs_disk_read(buffer, lba, 1);
  if(status != 0) return -1;
  return (int32_t) bufsize;
}

bool tud_msc_is_writable_cb (uint8_t lun)
{
  (void) lun;
  return true;
}

// Callback invoked when received WRITE10 command.
// Process data in buffer to disk's storage and return number of written bytes
int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t* buffer, uint32_t bufsize)
{
  if (not_ready(lun)) return -1;
  if(offset != 0) return -1;
  if(bufsize != SECTOR_SIZE) return -1;

  uint32_t status = fatfs_disk_write(buffer, lba, 1);

  // we need to sync the flash but only do it when activity dies down :-)
  // (done from msc_task() in the main loop, not from an alarm IRQ)
  last_write = get_absolute_time();
  cart_fs_changed();
  written = true;
  sync_at = make_timeout_time_ms(250);
  sync_pending = true;

  if(status != 0) return -1;
  return (int32_t) bufsize;
}

// Callback invoked when received an SCSI command not in built-in list below
// - READ_CAPACITY10, READ_FORMAT_CAPACITY, INQUIRY, MODE_SENSE6, REQUEST_SENSE
// - READ10 and WRITE10 has their own callbacks
int32_t tud_msc_scsi_cb (uint8_t lun, uint8_t const scsi_cmd[16], void* buffer, uint16_t bufsize)
{
  (void) buffer;
  (void) bufsize;

  switch (scsi_cmd[0])
  {
    default:
      // Set Sense = Invalid Command Operation
      tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
      // negative means error -> tinyusb could stall and/or response with failed status
      return -1;
  }
}
