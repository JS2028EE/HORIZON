/*
  PHANTOM V3 | Original Raspberry Pi Pico RP2040 | HORIZON
  Arduino IDE: install Raspberry Pi Pico/RP2040/RP2350 by Earle Philhower
  (tested core 4.5.3). Board: Raspberry Pi Pico. Tools > USB Stack >
  Adafruit TinyUSB Host (native). Use the TinyUSB supplied with the core.
  Library Manager: Adafruit ST7735 and ST7789, Adafruit GFX, Adafruit BusIO,
  SdFat - Adafruit Fork (tested 2.3.103). No other project files needed.

  Hold BOOTSEL while connecting to the PC to upload. After upload the port
  belongs to the host. To update, reconnect with BOOTSEL again.
  For a drive: unplug PC first. Use a powered Micro-USB host arrangement
  with regulated 5 V at Pico VBUS and common ground. Never feed external
  VBUS while a PC is attached. GPIO signals are 3.3 V only.
  Extract PHANTOM-USB.zip at the root of a trusted FAT32 drive. Example:
  /HORIZON/AURORA.PHT. Each show starts with PHANTOM1 followed by lines:
  RRGGBB duration_ms beep_ms LABEL. Max 16 lines, 1024 bytes, 8.3 names.
  Displays, RGB and short beeps only. No file can issue a UART command.

  TFT SPI0 SCK GP18, MOSI GP19, DC GP16, CS GP17, RST GP20.
  Buttons Up / Right / Select GP2 / 3 / 4 to ground. Active buzzer driver GP5.
  RGB R/G/B GP10/11/12, 330 ohms EACH. ADC GP26/27, 0 to 3.3 V ONLY.
  GP0 TX -> C3 GPIO20 RX. GP1 RX <- C3 GPIO21 TX. Share ground.
  Use Up/Right to wrap, Select to open, Select to return from a tool.
*/
#include <Arduino.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#ifndef USE_TINYUSB_HOST
#error Select Tools > USB Stack > Adafruit TinyUSB Host (native) on the Earle Philhower Raspberry Pi Pico core
#endif
#include <SdFat_Adafruit_Fork.h>
#include <Adafruit_TinyUSB.h>
constexpr bool COMMON_ANODE = false;    // true for common leg connected to 3V3
constexpr uint8_t TAB = INITR_BLACKTAB; // try INITR_GREENTAB for shifted panels
constexpr int BUZZ = 5;
enum Screen { SPLASH, ROOT, BROWSE, SHOW, LINK_VIEW, SCOPE, TRACE, ERROR_VIEW };
Screen page = SPLASH;
Adafruit_ST7735 panel(17, 16, 20);
GFXcanvas16 ui(128, 160);
Adafruit_USBH_Host usbHost;
FatVolume volume;
uint8_t drive = 0;
bool changed = false, waiting = false, success = false, stalled = false,
     mounted = false;
uint32_t generation = 0;
char files[12][13] = {}, driveMsg[21] = "Insert drive";
int fileCount = 0;
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef struct {
  uint32_t rgb, ms, beep;
  char label[16];
} Frame;
static bool number(char *s, int base, int digits, uint32_t *value) {
  if (!s || !*s || strlen(s) > digits)
    return false;
  for (char *p = s; *p; p++)
    if (!(base == 16 ? isxdigit((unsigned char)*p)
                     : isdigit((unsigned char)*p)))
      return false;
  *value = strtoul(s, NULL, base);
  return true;
}
// Only bounded RGB, timing and text fields. No control flow or external
// commands.
static int parse_show(char *buf, Frame *out) {
  char *rest, *row = strtok_r(buf, "\r\n", &rest);
  int n = 0;
  if (!row || strcmp(row, "PHANTOM1"))
    return 0;
  while ((row = strtok_r(NULL, "\r\n", &rest))) {
    if (n >= 16)
      return 0;
    char *fields, *hex = strtok_r(row, " ", &fields);
    char *duration = strtok_r(NULL, " ", &fields),
         *buzz = strtok_r(NULL, " ", &fields);
    Frame *v = &out[n++];
    if (!hex || strlen(hex) != 6 || !number(hex, 16, 6, &v->rgb) ||
        !number(duration, 10, 4, &v->ms) || v->ms < 150 || v->ms > 3000 ||
        !number(buzz, 10, 3, &v->beep) || v->beep > 100)
      return 0;
    if (!fields || !*fields || strlen(fields) > 15)
      return 0;
    for (char *s = fields; *s; s++)
      if (!strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789.-", *s))
        return 0;
    strcpy(v->label, fields);
  }
  return n;
}
Frame frames[16];
// Device callbacks are unused in native host mode. Some core versions
// still invoke these weak hooks at startup and yield().
extern "C" {
void TinyUSB_Device_Init(uint8_t) {}
void TinyUSB_Device_Task() {}
void TinyUSB_Device_FlushCDC() {}
void tuh_msc_mount_cb(uint8_t d) {
  if (!drive) {
    drive = d;
    generation++;
    changed = true;
    stalled = false;
  }
}
void tuh_msc_umount_cb(uint8_t d) {
  if (d == drive) {
    drive = 0;
    generation++;
    changed = true;
    waiting = false;
    success = false;
  }
}
}
bool readComplete(uint8_t d, tuh_msc_complete_data_t const *c) {
  success = d == drive && c->csw && c->csw->status == 0;
  waiting = false;
  return true;
}
// A single static sector keeps a delayed transaction away from the caller's
// stack.
class ReadDisk : public FsBlockDeviceInterface {
  alignas(4) uint8_t block[512];

public:
  bool isBusy() override { return waiting; }
  bool syncDevice() override { return true; }
  bool writeSector(uint32_t, const uint8_t *) override { return false; }
  bool writeSectors(uint32_t, const uint8_t *, size_t) override {
    return false;
  }
  uint32_t sectorCount() override {
    return drive ? tuh_msc_get_block_count(drive, 0) : 0;
  }
  bool readSector(uint32_t s, uint8_t *dst) override {
    return readSectors(s, dst, 1);
  }
  bool readSectors(uint32_t s, uint8_t *dst, size_t n) override {
    uint32_t cap = sectorCount(), epoch = generation;
    if (waiting || !drive || stalled || s >= cap || n > cap - s)
      return false;
    for (size_t i = 0; i < n; i++) {
      success = false;
      waiting = true;
      if (!tuh_msc_read10(drive, 0, block, s + i, 1, readComplete, 0)) {
        waiting = false;
        return false;
      }
      uint32_t start = millis();
      while (waiting && millis() - start < 1600)
        usbHost.task(0);
      if (waiting) {
        stalled = true;
        waiting = false;
        return false;
      }
      if (!success || generation != epoch)
        return false;
      memcpy(dst + 512 * i, block, 512);
    }
    return true;
  }
} disk;
void scanDrive() {
  changed = false;
  fileCount = 0;
  if (mounted) {
    volume.end();
    mounted = false;
  }
  strcpy(driveMsg, "Insert drive");
  if (!drive)
    return;
  strcpy(driveMsg, "Need FAT32");
  if (tuh_msc_get_block_size(drive, 0) != 512 || !volume.begin(&disk))
    return;
  mounted = true;
  File32 dir = volume.open("/HORIZON", O_RDONLY);
  strcpy(driveMsg, "No HORIZON folder");
  if (!dir || !dir.isDir()) {
    dir.close();
    return;
  }
  for (int i = 0; i < 128 && fileCount < 12 && drive; i++) {
    File32 f = dir.openNextFile(O_RDONLY);
    if (!f)
      break;
    char name[40] = {};
    f.getName(name, sizeof name);
    size_t n = strlen(name);
    for (size_t j = 0; j < n; j++)
      name[j] = toupper((unsigned char)name[j]);
    if (!f.isDir() && n >= 5 && n <= 12 && !strcmp(name + n - 4, ".PHT") &&
        strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == n - 4)
      strcpy(files[fileCount++], name);
    f.close();
  }
  dir.close();
  strcpy(driveMsg, fileCount ? "USB ready" : "No .PHT files");
}
int loadShow(int i) {
  if (!drive || !mounted || i < 0 || i >= fileCount)
    return 0;
  static char buf[1025];
  char path[32];
  snprintf(path, sizeof path, "/HORIZON/%s", files[i]);
  File32 file = volume.open(path, O_RDONLY);
  if (!file)
    return 0;
  uint32_t n = file.fileSize();
  bool ok = n && n <= 1024 && file.read(buf, n) == int(n);
  file.close();
  if (!ok || changed || memchr(buf, 0, n))
    return 0;
  buf[n] = 0;
  return parse_show(buf, frames);
}
constexpr uint16_t bg = 0x0863, white = 0xEF9F, aqua = 0x2F7C,
                   lavender = 0xB43F, muted = 0x9496, tile = 0x10E6,
                   red = 0xFAEB, green = 0x5FAB;
const char *menu[] = {"USB files", "Alarm status", "Analog inputs",
                      "Beam trace"};
int current = 0, homeIndex = 0, stepNo = 0, steps = 0;
uint32_t opened = 0, stepAt = 0, soundAt = 0, gotAt = 0, drawAt = 0;
char statusText[14] = "NO UART";
unsigned level = 0, alarms = 0;
uint16_t samples[2][56] = {};
int pos = 0;
bool dirty = true, hostOK = false;
void rgb(uint32_t color) {
  static uint32_t previous = 0xffffffff;
  if (color == previous)
    return;
  previous = color;
  for (int i = 0; i < 3; i++) {
    int ch = (color >> (16 - i * 8)) & 255;
    analogWrite(10 + i, COMMON_ANODE ? 255 - ch : ch);
  }
}
void beepMs(unsigned ms) {
  soundAt = millis() + ms;
  digitalWrite(BUZZ, ms ? HIGH : LOW);
}
void openPage(Screen p) {
  page = p;
  opened = millis();
  current = p == ROOT ? homeIndex : 0;
  beepMs(0);
  dirty = true;
}
void playStep() {
  stepAt = millis();
  rgb(frames[stepNo].rgb);
  beepMs(frames[stepNo].beep);
  dirty = true;
}
void button(int key) {
  dirty = true;
  if (page == SPLASH) {
    openPage(ROOT);
    return;
  }
  if (page == ROOT || page == BROWSE) {
    int n = page == ROOT ? 4 : fileCount + 1;
    if (key != 2) {
      current = (current + (key == 0 ? n - 1 : 1)) % n;
      return;
    }
    if (page == ROOT) {
      homeIndex = current;
      const Screen next[] = {BROWSE, LINK_VIEW, SCOPE, TRACE};
      openPage(next[current]);
      return;
    }
    if (current == fileCount) {
      openPage(ROOT);
      return;
    }
    steps = loadShow(current);
    stepNo = 0;
    if (!steps) {
      openPage(ERROR_VIEW);
      return;
    }
    openPage(SHOW);
    playStep();
  } else if (key == 2)
    openPage(page == SHOW || page == ERROR_VIEW ? BROWSE : ROOT);
}
void keysTick() {
  static bool prev[3], stable[3];
  static uint32_t edge[3];
  for (int i = 0; i < 3; i++) {
    bool down = digitalRead(i + 2) == LOW;
    if (down != prev[i]) {
      prev[i] = down;
      edge[i] = millis();
    }
    if (stable[i] != down && millis() - edge[i] >= 28) {
      stable[i] = down;
      if (down)
        button(i);
    }
  }
}
// Read-only diagnostics. Track the most recent 56 reports.
uint16_t history[56] = {};
unsigned nextPoint = 0, points = 0;
int beamY(unsigned a) { return 104 - int(52 * a / 4095); }
void uartTick() {
  static uint32_t sent;
  static int n;
  static char buf[56];
  if (millis() - sent >= 400) {
    Serial1.print("STATUS?\n");
    sent = millis();
  }
  for (int i = 0; i < 56 && Serial1.available(); i++) {
    char c = Serial1.read();
    if (c == '\r')
      continue;
    if (c != '\n') {
      if (n < 55)
        buf[n++] = c;
      continue;
    }
    buf[n] = 0;
    n = 0;
    char *rest, *head = strtok_r(buf, " ", &rest);
    if (!head || strcmp(head, "H1"))
      continue;
    char *name = strtok_r(NULL, " ", &rest);
    char *a = strtok_r(NULL, " ", &rest);
    char *b = strtok_r(NULL, " ", &rest);
    uint32_t raw, hits;
    if (name && strlen(name) < sizeof statusText && number(a, 10, 4, &raw) &&
        number(b, 10, 5, &hits) && raw <= 4095 && hits <= 65535) {
      strcpy(statusText, name);
      if (!gotAt || millis() - gotAt > 2400 || !strcmp(name, "OFFLINE")) {
        points = nextPoint = 0;
      }
      if (strcmp(name, "OFFLINE")) {
        history[nextPoint] = raw;
        nextPoint = (nextPoint + 1) % 56;
        if (points < 56)
          points++;
      }
      level = raw;
      alarms = hits;
      gotAt = millis();
    }
  }
}
void label(int x, int y, const char *s, uint16_t color, int size = 1) {
  ui.setTextSize(size);
  ui.setTextColor(color);
  ui.setCursor(x, y);
  ui.print(s);
}
void center(int y, const char *s, uint16_t color, int size = 1) {
  label((128 - int(strlen(s)) * 6 * size) / 2, y, s, color, size);
}
void bar(int y, uint32_t v, uint32_t maximum, uint16_t color) {
  ui.fillRoundRect(7, y, 114, 5, 2, tile);
  int len = 114 * min(v, maximum) / maximum;
  if (len)
    ui.fillRect(7, y, len, 5, color);
}
void logo(int x, int y, int k, uint16_t color) {
  // Folded wing emblem with a central negative-space notch.
  for (int side = -1; side <= 1; side += 2) {
    ui.fillTriangle(x + side * 7 * k, y - 4 * k, x + side * 1 * k, y - k,
                    x + side * 2 * k, y + 4 * k, color);
    ui.fillTriangle(x + side * 5 * k, y - 2 * k, x + side * 2 * k, y - k,
                    x + side * 2 * k, y + k, bg);
  }
  ui.fillTriangle(x - k, y + k, x + k, y + k, x, y + 5 * k, lavender);
}
void heading(const char *name, uint16_t color) {
  logo(12, 10, 1, color);
  label(26, 7, name, white);
  ui.drawFastHLine(6, 21, 116, tile);
  ui.fillCircle(117, 10, 3, mounted ? green : muted);
}
void footer(const char *message) {
  ui.drawFastHLine(6, 141, 116, tile);
  center(148, message, muted);
}
void menuView() {
  bool root = page == ROOT;
  uint16_t accent = root ? aqua : lavender;
  heading(root ? "PHANTOM 1" : "USB FILES", accent);
  label(7, 29, driveMsg, mounted ? green : muted);
  int n = root ? 4 : fileCount + 1, first = max(0, current - 3);
  for (int i = first; i < n && i < first + 4; i++) {
    int y = 43 + (i - first) * 24;
    bool active = i == current;
    ui.fillRoundRect(6, y, 116, 21, 4, active ? accent : tile);
    char b[4];
    snprintf(b, sizeof b, "%02d", i + 1);
    label(11, y + 7, b, active ? bg : muted);
    label(31, y + 7,
          root             ? menu[i]
          : i == fileCount ? "Back"
                           : files[i],
          active ? bg : white);
    if (active)
      label(111, y + 7, ">", bg);
  }
  footer("UP / NEXT / SELECT");
}
void plot() {
  unsigned val[2] = {};
  for (int i = 0; i < 2; i++) {
    const int pin = i ? A1 : A0;
    analogRead(pin);
    for (int k = 0; k < 8; k++)
      val[i] += analogRead(pin);
    val[i] /= 8;
    samples[i][pos] = val[i];
  }
  pos = (pos + 1) % 56;
  heading("ANALOG INPUTS", aqua);
  for (int i = 0; i < 2; i++) {
    int y = 31 + i * 54;
    char b[20];
    snprintf(b, sizeof b, "GP%d   %4u mV", 26 + i, val[i] * 3300 / 4095);
    uint16_t c = i ? lavender : aqua;
    label(9, y, b, c);
    ui.fillRect(8, y + 12, 112, 30, tile);
    ui.drawFastHLine(8, y + 27, 112, 0x21CA);
    int old = 0;
    for (int j = 0; j < 56; j++) {
      int pt = y + 41 - samples[i][(pos + j) % 56] * 29 / 4095;
      if (j)
        ui.drawLine(6 + j * 2, old, 8 + j * 2, pt, c);
      old = pt;
    }
  }
  footer("0-3V3    SEL BACK");
}
void render() {
  uint32_t t = millis() - opened;
  char b[30];
  ui.fillScreen(bg);
  if (page == SPLASH) {
    const uint32_t palette[] = {0xFF0055, 0xFF8800, 0xCCFF00, 0x00FF77,
                                0x00DDFF, 0x5533FF, 0xBD00FF};
    rgb(palette[(t / 110) % 7]);
    int scale = 1 + min(4, int(t / 105));
    logo(64, 47, scale, aqua);
    center(85, "PHANTOM", white, 2);
    center(107, "HORIZON  /  03", lavender);
    bar(132, t, 1450, aqua);
  } else {
    if (page != SHOW)
      rgb(page == ERROR_VIEW ? 0xff0030
          : page == BROWSE   ? 0x5000ac
          : page == TRACE    ? 0x0810ad
                             : 0x002030);
    switch (page) {
    case ROOT:
    case BROWSE:
      menuView();
      break;
    case SCOPE:
      plot();
      break;
    case LINK_VIEW: {
      heading("UART STATUS", aqua);
      bool live = gotAt && millis() - gotAt < 2400;
      if (!live || !strcmp(statusText, "OFFLINE")) {
        center(47, live ? "NO RADIO" : "NO UART", red, 2);
        center(85, live ? "Check C3 Wi-Fi" : "Check TX/RX + GND", muted);
      } else {
        bool alarm = !strcmp(statusText, "TRIGGERED");
        center(39, statusText, alarm ? red : aqua, 2);
        snprintf(b, sizeof b, "LIGHT   %4u", level);
        label(8, 74, b, white);
        bar(88, level, 4095, level < 1500 ? red : green);
        ui.drawFastVLine(7 + 114 * 1500 / 4095, 85, 11, white);
        center(123, level < 1500 ? "LOW / NEED 1500" : "CLEAR / 1500+",
               level < 1500 ? red : green);
        snprintf(b, sizeof b, "EVENTS  %u", alarms);
        label(8, 110, b, white);
        if (alarm)
          rgb(t % 600 < 300 ? 0x990000 : 0x001020);
      }
      footer("115200    SEL BACK");
      break;
    }
    case SHOW: {
      Frame &f = frames[stepNo];
      uint16_t tint = panel.color565(f.rgb >> 16, f.rgb >> 8, f.rgb);
      heading("USB PLAY", lavender);
      logo(64, 56, 4, f.rgb ? tint : muted);
      center(87, f.label, white);
      snprintf(b, sizeof b, "FRAME %02d / %02d", stepNo + 1, steps);
      center(108, b, muted);
      bar(124, millis() - stepAt, f.ms, lavender);
      footer("SELECT TO STOP");
      break;
    }
    case ERROR_VIEW:
      heading("USB FILE", red);
      center(48, "READ ERROR", red, 2);
      center(80, "Check file format", white);
      center(97, "or reconnect drive", muted);
      footer("SELECT TO RETURN");
      break;
    case TRACE: {
      heading("BEAM TRACE", aqua);
      if (!gotAt || millis() - gotAt >= 2400 ||
          !strcmp(statusText, "OFFLINE")) {
        center(55, "NO LIVE DATA", red);
        center(80, "Check Wi-Fi / UART", muted);
      } else {
        uint16_t c = level >= 1500 ? green : red;
        snprintf(b, sizeof b, "%u", level);
        label(7, 29, b, c, 2);
        label(65, 32, level >= 1500 ? "CLEAR" : "LOW", c);
        ui.fillRect(8, 51, 112, 55, tile);
        for (int x = 8; x < 120; x += 5)
          ui.drawFastHLine(x, beamY(1500), 3, white);
        unsigned low = 4095, high = 0;
        int prev = 0;
        for (unsigned i = 0; i < points; i++) {
          unsigned v = history[(nextPoint + 56 - points + i) % 56];
          if (v < low)
            low = v;
          if (v > high)
            high = v;
          int x = 118 - 2 * (points - 1 - i), y = beamY(v);
          if (i)
            ui.drawLine(x - 2, prev, x, y, v >= 1500 ? green : red);
          else
            ui.drawPixel(x, y, c);
          prev = y;
        }
        snprintf(b, sizeof b, "Min %u  Max %u", low, high);
        center(111, b, white);
        center(126, "Threshold 1500", muted);
        rgb(level >= 1500 ? 0x002614 : 0x450010);
      }
      footer("LIVE ADC    SEL BACK");
      break;
    }
    default:
      break;
    }
  }
  panel.drawRGBBitmap(0, 0, ui.getBuffer(), 128, 160);
}
void setup() {
  for (int p = 2; p <= 4; p++)
    pinMode(p, INPUT_PULLUP);
  pinMode(BUZZ, OUTPUT);
  digitalWrite(BUZZ, LOW);
  analogWriteRange(255);
  rgb(0);
  analogReadResolution(12);
  Serial1.setTX(0);
  Serial1.setRX(1);
  Serial1.begin(115200);
  // SPI0 needs an RX pin even for this write-only TFT. Borrow GP4 during init,
  // then give it back to Select. GP16 must stay DC.
  SPI.setRX(4);
  SPI.setTX(19);
  SPI.setSCK(18);
  panel.initR(TAB);
  pinMode(4, INPUT_PULLUP);
  panel.setRotation(0);
  panel.setSPISpeed(16000000);
  ui.setTextWrap(false);
  hostOK = usbHost.begin(0);
  if (!hostOK)
    strcpy(driveMsg, "Host init failed");
  openPage(SPLASH);
}
void loop() {
  if (hostOK)
    usbHost.task(0);
  if (changed) {
    beepMs(0);
    if (page == BROWSE || page == SHOW || page == ERROR_VIEW)
      openPage(BROWSE);
    scanDrive();
    dirty = true;
  }
  if ((int32_t)(millis() - soundAt) >= 0)
    digitalWrite(BUZZ, LOW);
  keysTick();
  uartTick();
  if (page == SPLASH && millis() - opened >= 1580)
    openPage(ROOT);
  if (page == SHOW && millis() - stepAt >= frames[stepNo].ms) {
    if (++stepNo >= steps)
      openPage(BROWSE);
    else
      playStep();
  }
  if (dirty || millis() - drawAt >= 65) {
    dirty = false;
    drawAt = millis();
    render();
  }
}
