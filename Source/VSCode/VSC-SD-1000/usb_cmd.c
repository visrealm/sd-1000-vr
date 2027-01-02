/*
//  PiCOLECO - command interface on the USB CDC (serial) port
//
//  Plain text, one command per line, so it can be driven by tools/picoleco.py
//  or by hand from a terminal. Every command ends with one line starting
//  "OK" or "ERR"; anything before that is the command's output.
//
//    info                    what the cart is doing
//    run <size> [mapper]     upload a ROM straight into RAM and start it:
//                            answers "READY", then expects <size> raw bytes
//    reset                   restart the running game (or the menu)
//    menu                    back to the menu
//    launch <path>           start a ROM stored on the cart
//    ls [path]               list files on the cart
//    put <size> <path>       store a file on the cart ("READY", then raw bytes)
//    rm <path>               delete a file
//    reboot / bootsel        restart the Pico / into the UF2 bootloader
//
//  ls/put/rm need the service zone, i.e. the menu (or no console at all).
*/

#include <string.h>

#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "hardware/watchdog.h"
#include "tusb.h"
#include "ff.h"

#include "cart.h"
#include "fatfs_disk.h"
#include "flash_fs.h"

#define SVC_BSS __attribute__((section(".svc_bss")))

extern unsigned stack_free(void);
extern char __ram_free[];

static char line[160];
static unsigned line_len;
static bool busy;       // inside a command (error() pumps us from its blink loop)

// only valid while the service zone is alive
SVC_BSS static FATFS up_fs;
SVC_BSS static FIL up_fil;
SVC_BSS static unsigned char up_buf[4096];
SVC_BSS static FILINFO up_fno;

//--------------------------------------------------------------------+

static void out(const char *s)
{
  unsigned n = strlen(s);
  absolute_time_t t = make_timeout_time_ms(500);
  while (n) {
    unsigned w = usb_write(s, n);
    s += w; n -= w;
    if (n) {
      usb_flush();
      usb_pump();
      if (!tud_ready() || time_reached(t)) return;   // nobody listening
    }
  }
}

static void out_u(unsigned v)
{
  char tmp[11]; int n = 10;
  tmp[10] = 0;
  do { tmp[--n] = '0' + (v % 10); v /= 10; } while (v);
  out(&tmp[n]);
}

static void out_hex8(uint32_t v)
{
  char tmp[9];
  for (int i = 7; i >= 0; i--) { tmp[i] = "0123456789abcdef"[v & 15]; v >>= 4; }
  tmp[8] = 0;
  out(tmp);
}

static void kv(const char *k, unsigned v) { out(k); out("="); out_u(v); out("\r\n"); }

static void done(void) { usb_flush(); }

static uint32_t crc32_update(uint32_t crc, const unsigned char *p, unsigned n)
{
  crc = ~crc;
  while (n--) {
    crc ^= *p++;
    for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
  }
  return ~crc;
}

// decimal number (no strtoul: it drags newlib's reent/stdio state into RAM)
static unsigned num(const char *s)
{
  unsigned v = 0;
  if (!s) return 0;
  while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
  return *s ? 0 : v;
}

// next space separated word of the command line
static char *word(char **p)
{
  char *s = *p;
  while (*s == ' ') s++;
  if (!*s) { *p = s; return NULL; }
  char *e = s;
  while (*e && *e != ' ') e++;
  if (*e) *e++ = 0;
  *p = e;
  return s;
}

// rest of the line (paths may contain spaces)
static char *rest(char **p)
{
  char *s = *p;
  while (*s == ' ') s++;
  return *s ? s : NULL;
}

// Receive n raw bytes. Gives up after 3 seconds of silence.
static bool receive(unsigned char *dst, unsigned n)
{
  absolute_time_t t = make_timeout_time_ms(3000);
  while (n) {
    usb_pump();
    unsigned r = usb_read(dst, n);
    if (r) { dst += r; n -= r; t = make_timeout_time_ms(3000); }
    else if (time_reached(t) || !tud_ready()) return false;
  }
  return true;
}

static void result(int rc)
{
  if (rc == 0) out("OK\r\n");
  else if (rc == 1) out("OK but the console was not seen restarting - press its reset button\r\n");
  else if (rc == -1) out("ERR no console (cart not in a powered ColecoVision)\r\n");
  else if (rc == -3) out("ERR file not found\r\n");
  else if (rc == -4) out("ERR file too big (192k max)\r\n");
  else out("ERR could not read the file\r\n");
}

static bool need_svc(void)
{
  if (!cart_svc_active()) { out("ERR a game is loaded - go back to the menu first (\"menu\")\r\n"); return false; }
  if (!fatfs_is_mounted()) { out("ERR no filesystem on the cart yet\r\n"); return false; }
  if (msc_busy()) { out("ERR the PC is still writing to the drive - try again\r\n"); return false; }
  return true;
}

//--------------------------------------------------------------------+

static void cmd_info(void)
{
  static const char *const states[] = { "noconsole", "menu", "game", "error" };
  cart_info_t i;
  cart_get_info(&i);
  out("version=" PICOLECO_VERSION "\r\n");
  out("state="); out(states[i.state]); out("\r\n");
  kv("console", i.console);
  kv("mapper", i.mapper);
  kv("romsize", i.romsize);
  kv("drive", i.svc);
  kv("filesystem", fatfs_is_mounted());
  out(fatfs_is_mounted() || flash_fs_present() ? "storage=ok\r\n" : flash_fs_blank() ? "storage=blank\r\n" : "storage=damaged\r\n");
  kv("last_park", i.parked);
  kv("last_boot", i.booted);
  kv("error", i.error);
  kv("sgm", cart_sgm());
  kv("menu_opts", cart_menu_opts());
  { int hw[5]; cart_hw(hw); kv("vdp", hw[0]); kv("vdp_version", hw[1]); kv("menu_rows", hw[2]); kv("free_kb", hw[3]); kv("vdp_sms", hw[4]); }
  kv("stack_free", stack_free());
  kv("core1_stack_free", cart_core1_stack_free());
  kv("usb_restarts", usb_restarts());
  { uint32_t b[4]; cart_boot_stats(b);
    kv("boot_init_us", b[0]); kv("boot_serve_us", b[1]); kv("boot_menu_us", b[2]); kv("boot_forced_resets", b[3]); }
  kv("ram_free", (unsigned)(uintptr_t)__ram_free);
  out("OK\r\n");
}

static void cmd_run(char *args)
{
  char *a = word(&args), *m = word(&args);
  unsigned size = num(a);
  int mapper = (int)num(m);
  if (size < 2 || size > ROM_SIZE) { out("ERR size must be 2..262144\r\n"); return; }
  if (cart_usb_begin() < 0) { result(-1); return; }
  out("READY\r\n"); done();
  if (!receive(ROM, size)) {
    cart_goto_menu();
    out("ERR timeout waiting for data\r\n");
    return;
  }
  uint32_t crc = crc32_update(0, ROM, size);
  int rc = cart_usb_start(size, mapper);
  out("crc="); out_hex8(crc); out("\r\n");
  result(rc);
}

static void cmd_ls(char *args)
{
  DIR dir;
  char *p = rest(&args);
  if (!need_svc()) return;
  if (f_mount(&up_fs, "", 1) != FR_OK) { out("ERR mount\r\n"); return; }
  if (f_opendir(&dir, p ? p : "") != FR_OK) { out("ERR no such directory\r\n"); goto unmount; }
  while (f_readdir(&dir, &up_fno) == FR_OK && up_fno.fname[0]) {
    if (up_fno.fattrib & (AM_HID | AM_SYS)) continue;
    if (up_fno.fattrib & AM_DIR) out("<dir>"); else out_u(up_fno.fsize);
    out(" "); out(up_fno.fname); out("\r\n");
  }
  f_closedir(&dir);
  out("OK\r\n");
unmount:
  f_mount(0, "", 1);
}

// format yes: a new, empty filesystem. Everything on the cart is lost.
static void cmd_format(char *args)
{
  char *a = word(&args);
  if (!a || strcmp(a, "yes")) { out("ERR this erases every file on the cart: send \"format yes\"\r\n"); return; }
  if (!cart_svc_active()) { out("ERR a game is loaded - go back to the menu first (\"menu\")\r\n"); return; }
  if (msc_busy()) { out("ERR the PC is still writing to the drive - try again\r\n"); return; }
  create_fatfs_disk();
  fatfs_disk_sync();
  msc_media_bounce();
  cart_fs_changed();
  out("OK\r\n");
}

// get <path>: a small file back to the PC, as lines of hex
static void cmd_get(char *args)
{
  static const char hex[] = "0123456789abcdef";
  char *p = rest(&args), line[66];
  UINT br;
  if (!p) { out("ERR usage: get <path>\r\n"); return; }
  if (!need_svc()) return;
  if (f_mount(&up_fs, "", 1) != FR_OK) { out("ERR mount\r\n"); return; }
  if (f_open(&up_fil, p, FA_READ) != FR_OK) out("ERR no such file\r\n");
  else if (f_size(&up_fil) > 4096) { f_close(&up_fil); out("ERR too big (4K max)\r\n"); }
  else {
    unsigned char b[32];
    while (f_read(&up_fil, b, sizeof(b), &br) == FR_OK && br) {
      for (UINT i = 0; i < br; i++) { line[i * 2] = hex[b[i] >> 4]; line[i * 2 + 1] = hex[b[i] & 15]; }
      line[br * 2] = 0;
      out("hex="); out(line); out("\r\n");
    }
    f_close(&up_fil);
    out("OK\r\n");
  }
  f_mount(0, "", 1);
}

static void cmd_put(char *args)
{
  char *a = word(&args), *p = rest(&args);
  unsigned size = num(a);
  uint32_t crc = 0;
  UINT bw;
  bool ok = true;
  if (!a || !p) { out("ERR usage: put <size> <path>\r\n"); return; }
  if (!need_svc()) return;
  if (f_mount(&up_fs, "", 1) != FR_OK) { out("ERR mount\r\n"); return; }
  if (f_open(&up_fil, p, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
    f_mount(0, "", 1);
    out("ERR cannot create file\r\n");
    return;
  }
  out("READY\r\n"); done();
  while (size && ok) {
    unsigned n = size > sizeof(up_buf) ? sizeof(up_buf) : size;
    if (!receive(up_buf, n)) { ok = false; break; }
    crc = crc32_update(crc, up_buf, n);
    if (f_write(&up_fil, up_buf, n, &bw) != FR_OK || bw != n) ok = false;
    size -= n;
  }
  if (f_close(&up_fil) != FR_OK) ok = false;
  if (!ok) f_unlink(p);
  f_mount(0, "", 1);
  fatfs_disk_sync();
  msc_media_bounce();     // make the PC re-read the drive
  if (!ok) { out(size ? "ERR timeout waiting for data\r\n" : "ERR write failed (cart full?)\r\n"); return; }
  out("crc="); out_hex8(crc); out("\r\n");
  out("OK\r\n");
}

static void cmd_rm(char *args)
{
  char *p = rest(&args);
  if (!p) { out("ERR usage: rm <path>\r\n"); return; }
  if (!need_svc()) return;
  if (f_mount(&up_fs, "", 1) != FR_OK) { out("ERR mount\r\n"); return; }
  FRESULT r = f_unlink(p);
  f_mount(0, "", 1);
  fatfs_disk_sync();
  msc_media_bounce();
  out(r == FR_OK ? "OK\r\n" : "ERR cannot delete\r\n");
}

static void execute(char *l)
{
  char *c = word(&l);
  if (!c) return;
  if (!strcmp(c, "info")) cmd_info();
  else if (!strcmp(c, "reboot")) { out("OK\r\n"); done(); usb_sleep_ms(50); watchdog_reboot(0, 0, 0); while (1); }
  else if (!strcmp(c, "bootsel")) { out("OK\r\n"); done(); usb_sleep_ms(50); reset_usb_boot(0, 0); }
#ifdef PICOLECO_DIAG
  else if (!strcmp(c, "parktest")) {
    uint32_t g1, g2, n1 = 2400, n2 = 400;
    if (cart_get_state() != CART_MENU && cart_get_state() != CART_GAME) { out("ERR no console\r\n"); done(); return; }
    cart_parktest(n1, n2, &g1, &g2);
    const uint32_t *b = (const uint32_t *)ROM;
    kv("n1", g1); kv("n2", g2);
    for (uint32_t i = 0; i < n1 + g2; i++) {
      if (i == g1) { i = n1; out("--\r\n"); if (!g2) break; }
      out_hex8(b[i]); out("\r\n");
      if ((i & 15) == 15) { usb_flush(); usb_pump(); }
    }
    result(cart_goto_menu());
  }
#endif
#ifdef PICOLECO_DIAG
  else if (!strcmp(c, "boottrace")) {
    const uint32_t *b; uint32_t n = cart_boot_trace(&b);
    kv("n", n);
    for (uint32_t i = 0; i < n; i++) {
      out_hex8(b[2*i]); out(" "); out_u(b[2*i+1]); out("\r\n");
      if ((i & 15) == 15) { usb_flush(); usb_pump(); }
    }
    out("OK\r\n");
  }
  else if (!strcmp(c, "peek")) {      // peek <address> <bytes>, decimal: the cart's ROM[], which a flat ROM has as the console's 64k
    char *a1 = word(&l), *a2 = word(&l);
    unsigned at = num(a1), n = num(a2);
    if (!a2 || at + n > ROM_SIZE) { out("ERR usage: peek <address> <bytes>\r\n"); done(); return; }
    while (n) {
      char hex[65]; unsigned k = 0;
      for (; k < 32 && n; k++, n--, at++) {
        hex[k * 2] = "0123456789abcdef"[ROM[at] >> 4]; hex[k * 2 + 1] = "0123456789abcdef"[ROM[at] & 15];
      }
      hex[k * 2] = 0;
      out("hex="); out(hex); out("\r\n");
    }
    out("OK\r\n");
  }
  else if (!strcmp(c, "vcount")) {    // vcount [<answer 0/1> [<pull 0 none, 1 down, 2 up>]]
    char *a1 = word(&l), *a2 = word(&l);
    uint32_t v[5];
    cart_vcount(a1 ? (int)num(a1) : -1, a2 ? (int)num(a2) : -1, v);
    kv("answer", v[0]); kv("reads", v[1]); kv("flags", v[2]); kv("period", v[3]); kv("late", v[4]);
    out("OK\r\n");
  }
  else if (!strcmp(c, "flashtest")) {
    // flashtest <sys clock kHz> <divider> <rx sample delay> <passes>
    char *a1 = word(&l), *a2 = word(&l), *a3 = word(&l), *a4 = word(&l);
    uint32_t ref = 0;
    if (!a4) { out("ERR usage: flashtest <khz> <div> <dly> <passes>\r\n"); done(); return; }
    int bad = cart_flashtest(num(a1), num(a2), num(a3), num(a4), &ref);
    if (bad < 0) { out("ERR flashtest "); out_u((unsigned)-bad); out("\r\n"); }
    else { kv("bad", (unsigned)bad); out("ref="); out_hex8(ref); out("\r\nOK\r\n"); }
  }
#endif
  else if (!strcmp(c, "fakeconsole")) { char *p = word(&l); cart_fake_console(!p || *p != '0'); out("OK\r\n"); }
  else if (cart_get_state() == CART_ERROR) out("ERR cart stopped with an error (see info) - \"reboot\" it\r\n");
  else if (!strcmp(c, "run")) cmd_run(l);
  else if (!strcmp(c, "reset")) result(cart_restart());
  else if (!strcmp(c, "menu")) result(cart_goto_menu());
  else if (!strcmp(c, "launch")) { char *p = rest(&l); if (p) result(cart_launch(p)); else out("ERR usage: launch <path>\r\n"); }
  else if (!strcmp(c, "ls")) cmd_ls(l);
  else if (!strcmp(c, "get")) cmd_get(l);
  else if (!strcmp(c, "format")) cmd_format(l);
  else if (!strcmp(c, "put")) { cmd_put(l); cart_fs_changed(); }
  else if (!strcmp(c, "rm")) { cmd_rm(l); cart_fs_changed(); }
  else out("ERR unknown command (info run reset menu launch ls put rm reboot bootsel)\r\n");
  done();
}

// called from the main loop
void usb_cmd_task(void)
{
  if (busy) return;
  while (tud_cdc_available()) {
    char ch;
    if (usb_read(&ch, 1) != 1) break;
    if (ch == '\r' || ch == '\n') {
      if (!line_len) continue;
      line[line_len] = 0;
      line_len = 0;
      busy = true;
      execute(line);
      busy = false;
      return;
    }
    if (line_len < sizeof(line) - 1) line[line_len++] = ch;
  }
}
