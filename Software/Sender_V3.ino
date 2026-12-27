/*
  HORIZON V3 Wi-Fi | Private two-board bench prototype | Arduino IDE
  Espressif ESP32 core 2.0.17. Let the IDE create a folder for this sketch.
  Upload Receiver_V3 to the WROOM-32D first, then Sender_V3 to the C3.
  The receiver hosts a local password-protected network. The sender joins it
  automatically. No router, phone, internet or serial pairing commands.
  Only use the two matching sketches. Keep the embedded credentials private.
  Serial Monitor: 115200 baud, Newline. Send INFO for connection status.
  LINK OK means valid application packets have arrived recently.
  Existing local PIN, alarm mode and calibration are kept if NVS is intact.
  Commands require a live link. A Wi-Fi drop cannot turn off the alarm.

  SENDER | ESP32C3 Dev Module, USB CDC On Boot ENABLED.
  Install Adafruit SSD1306, Adafruit GFX and Adafruit BusIO.
  SSD1306 128x64 I2C SDA6 SCL7. Up/Right/Select 0/1/3 to GND.
  Passive buzzer driver 4. GPIO10 goes HIGH on boot. Disconnect laser.
  Only use a shielded bench LED with 330 ohms here.
  Phantom GP0 TX -> GPIO20 RX. GP1 RX <- GPIO21 TX. Common GND, 3.3 V.
  First boot: set and repeat 4 digits. Up cycles digit. Right switches
  Add/Delete/Back. Select confirms. PIN stored locally in ordinary NVS.
  No calibration. First V3 use: set PIN twice, or confirm existing PIN
  once. On first live link, start a 5-second audible arming countdown.
  Use Disarm with PIN to stop. Later choose Arm to restart. Silent
  requires the PIN and applies to this armed session only. Test buzz
  works while disarmed. ADC >=1500 means clear. Link loss never disarms.
  Keep buzzer away from ears. Three wrong PINs start a 30 s cooldown.
*/
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_system.h>
#include <mbedtls/md.h>

// These two private sketches are a matched set. Keep the credentials off public
// repos.
constexpr char SSID[] = "HORIZON-22D4";
constexpr char PASSWORD[] = "1Y71S-Wa01tNcfdtFWF_Lk9gw7o";
constexpr uint8_t AUTH[32] = {0x4,  0x56, 0x0,  0xd9, 0xe8, 0x85, 0x52, 0xcf,
                              0xcd, 0xf,  0x10, 0xed, 0x2f, 0x5e, 0x50, 0x81,
                              0xec, 0xec, 0xcf, 0x34, 0x25, 0x96, 0x86, 0x56,
                              0xa9, 0x98, 0x63, 0x6e, 0xcc, 0xd1, 0x8e, 0x86};
constexpr uint16_t PORT = 42832;
constexpr uint16_t TRIP_LEVEL = 1500;
constexpr bool IS_RECEIVER = false;
const IPAddress baseIP(192, 168, 47, 1);
Preferences nv;
WiFiUDP udp;
enum Page { HOME, INFO_PAGE, ENTER, NEWPIN, VERIFY };
enum Action : uint8_t {
  POLL,
  ARM,
  DISARM,
  MUTE,
  SOUND,
  TEST_BUZZ,
  RESERVED,
  REPORT
};
enum Mode : uint8_t { IDLE, WATCH, ALARM, FAULT, STARTING };
const char *names[] = {"DISARMED", "ARMED", "TRIGGERED", "FAULT", "ARMING"};

// Both chips are little-endian. Explicit field order avoids implicit padding.
struct Packet {
  uint64_t challenge = 0, token = 0, id = 0;
  uint32_t magic = 0x48575A33;
  uint16_t adc = 0, events = 0;
  uint8_t action = POLL, mode = IDLE, muted = 0, clearBeam = 0, result = 0,
          remaining = 0, testing = 0, spare = 0;
};
struct Envelope {
  Packet msg;
  uint8_t tag[32];
};
static_assert(sizeof(Packet) == 40 && sizeof(Envelope) == 72,
              "Unexpected protocol layout");

bool socketReady = false, apReady = false, heard = false;
uint32_t lastRx = 0, lastTry = 0, bindAttempt = 0;
uint32_t goodPackets = 0, failedAuth = 0, sendErrors = 0;
String consoleLine;
bool online() { return socketReady && heard && millis() - lastRx < 3500; }
uint64_t nonce() {
  uint64_t value = 0;
  do {
    esp_fill_random(&value, sizeof(value));
  } while (value == 0);
  return value;
}
bool signPacket(const Packet &p, uint8_t *tag) {
  return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), AUTH,
                         sizeof AUTH, (const unsigned char *)&p, sizeof(p),
                         tag) == 0;
}
bool valid(const Envelope &e) {
  if (e.msg.magic != 0x48575A33 || e.msg.mode > STARTING ||
      e.msg.action > REPORT || !e.msg.token)
    return false;
  uint8_t tag[32];
  if (!signPacket(e.msg, tag))
    return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < 32; i++)
    diff |= tag[i] ^ e.tag[i];
  return diff == 0;
}
void sendFrame(const Packet &p, IPAddress ip) {
  if (!socketReady)
    return;
  Envelope e = {};
  e.msg = p;
  if (!signPacket(e.msg, e.tag) || !udp.beginPacket(ip, PORT) ||
      udp.write((const uint8_t *)&e, sizeof(e)) != sizeof(e) ||
      !udp.endPacket())
    ++sendErrors;
}
bool nextFrame(Packet &p, IPAddress &ip) {
  if (!socketReady)
    return false;
  int n = udp.parsePacket();
  if (n <= 0)
    return false;
  ip = udp.remoteIP();
  uint16_t port = udp.remotePort();
  if (n != sizeof(Envelope) || port != PORT || (!IS_RECEIVER && ip != baseIP)) {
    while (udp.available())
      udp.read();
    return false;
  }
  Envelope e;
  if (udp.read((uint8_t *)&e, sizeof(e)) != sizeof(e) || !valid(e)) {
    failedAuth++;
    return false;
  }
  p = e.msg;
  return true;
}
void markLive() {
  lastRx = millis();
  heard = true;
  goodPackets++;
}
void details() {
  Serial.printf(
      "%s | %s | IP %s | %s | rx %lu | auth errors %lu | tx errors %lu\n",
      IS_RECEIVER ? "Receiver AP" : "Sender STA", SSID,
      (IS_RECEIVER ? WiFi.softAPIP() : WiFi.localIP()).toString().c_str(),
      online()      ? "LINK OK"
      : socketReady ? "WAITING FOR PEER"
                    : "WIFI NOT READY",
      (unsigned long)goodPackets, (unsigned long)failedAuth,
      (unsigned long)sendErrors);
  if (IS_RECEIVER)
    Serial.printf("Stations %u\n", WiFi.softAPgetStationNum());
  else if (WiFi.isConnected())
    Serial.printf("RSSI %d dBm\n", (int)WiFi.RSSI());
}
void networkTick() {
  uint32_t t = millis();
  if (IS_RECEIVER) {
    if (!apReady && t - lastTry >= 5000) {
      lastTry = t;
      apReady =
          WiFi.softAPConfig(baseIP, baseIP, IPAddress(255, 255, 255, 0)) &&
          WiFi.softAP(SSID, PASSWORD, 6, 0, 1);
    }
  } else if (!WiFi.isConnected() && t - lastTry >= 10000) {
    lastTry = t;
    WiFi.reconnect();
  }
  bool up = IS_RECEIVER ? apReady
                        : (WiFi.isConnected() && uint32_t(WiFi.localIP()) != 0);
  if (!up && socketReady) {
    udp.stop();
    socketReady = false;
    heard = false;
    bindAttempt = t - 1000;
  }
  if (up && !socketReady && t - bindAttempt >= 1000) {
    bindAttempt = t;
    socketReady = udp.begin(PORT) == 1;
    details();
  }
  for (int n = 0; n < 64 && Serial.available(); n++) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      consoleLine.trim();
      if (consoleLine.equalsIgnoreCase("INFO"))
        details();
      consoleLine = "";
    } else if (consoleLine.length() < 24)
      consoleLine += c;
  }
}
void networkStart() {
  Serial.begin(115200);
  nv.begin("horizon", false);
  WiFi.persistent(false);
  WiFi.mode(IS_RECEIVER ? WIFI_AP : WIFI_STA);
  lastTry = millis();
  bindAttempt = lastTry - 1000;
  if (IS_RECEIVER)
    lastTry -= 5000;
  else {
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(true);
    WiFi.begin(SSID, PASSWORD);
  }
  networkTick();
}

#include <Adafruit_SSD1306.h>
#include <Wire.h>
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
uint32_t splashAt, chirpAt;
bool secondTone = false;

constexpr int BUZZ = 4, EMITTER = 10;
const int keys[] = {0, 1, 3};
const char *items[] = {"Status", "Arm",     "Disarm", "Test buzz",
                       "Silent", "Audible", "Beam",   "PIN edit"};
const uint8_t actions[] = {POLL, ARM,   DISARM, TEST_BUZZ,
                           MUTE, SOUND, POLL,   POLL};
bool provisioned = false, autoArm = false;
uint32_t nextAuto = 0;
Page page = HOME;
Packet rx, req;
uint64_t expectedToken = 0;
uint32_t tokenSent = 0;
void transmit(Packet message) {
  if (!socketReady)
    return;
  expectedToken = message.token = nonce();
  tokenSent = millis();
  sendFrame(message, baseIP);
}
int cursor = 0, chosen = 0, digit = 0, failures = 0;
String pin, entry, first, note;
bool pending = false, displayOK = false;
uint32_t lastPoll = 0, lastDraw = 0, noticeAt = 0, asked = 0, lockAt = 0,
         touched = 0;
bool splash() {
  return millis() - splashAt < 1350 && !(online() && rx.mode == ALARM);
}
bool locked() { return failures >= 3 && millis() - lockAt < 30000; }
void beep(int f, int ms) {
  if (online() && !rx.muted)
    tone(BUZZ, f, ms);
}
void notify(String s) {
  note = s;
  noticeAt = millis();
}
void go(Page p) {
  page = p;
  digit = 0;
  cursor = 0;
  entry = "";
  touched = millis();
}
void request(uint8_t action) {
  if (!online()) {
    notify("NO LINK");
    return;
  }
  req = Packet();
  req.action = action;
  req.id = nonce();
  req.challenge = rx.challenge;
  pending = true;
  asked = millis();
  lastPoll = asked;
  transmit(req);
  notify("WAITING...");
}
void press(int b) {
  if (pending || splash())
    return;
  touched = millis();
  beep(1200, 25);
  if (page == INFO_PAGE) {
    if (b == 2)
      go(HOME);
    return;
  }
  if (page == HOME) {
    if (b == 0)
      cursor = (cursor + 6) % 8;
    if (b == 1)
      cursor ^= 1;
    if (b == 2) {
      chosen = cursor;
      if (chosen == 0 || chosen == 6) {
        go(INFO_PAGE);
        return;
      }
      if (chosen == 3) {
        request(TEST_BUZZ);
        return;
      }
      if (!pin.length()) {
        chosen = 1;
        go(NEWPIN);
        return;
      }
      if (chosen == 1 && provisioned) {
        request(ARM);
        return;
      }
      go(ENTER);
    }
    return;
  }
  if (b == 0)
    digit = (digit + 1) % 10;
  if (b == 1)
    cursor = (cursor + 1) % 3;
  if (b != 2)
    return;
  if (cursor == 2) {
    first = "";
    go(HOME);
    return;
  }
  if (cursor == 1) {
    if (entry.length())
      entry.remove(entry.length() - 1);
    cursor = 0;
    return;
  }
  if (page == ENTER && locked()) {
    notify("WAIT 30 SEC");
    return;
  }
  entry += char('0' + digit);
  digit = 0;
  if (entry.length() < 4)
    return;
  if (page == NEWPIN) {
    first = entry;
    go(VERIFY);
    return;
  }
  if (page == VERIFY) {
    bool enroll = !pin.length();
    if (first != entry) {
      first = "";
      notify("MISMATCH - TRY AGAIN");
      go(NEWPIN);
      return;
    }
    if (nv.putString("pin", entry) == 4) {
      pin = entry;
      notify("PIN SAVED");
      if (enroll) {
        autoArm = true;
        nextAuto = millis();
      }
    } else
      notify("PIN NOT SAVED");
    first = "";
    go(HOME);
    return;
  }
  if (entry != pin) {
    failures = min(3, failures + 1);
    nv.putUChar("fails", failures);
    lockAt = millis();
    go(HOME);
    notify("DENIED");
    return;
  }
  failures = 0;
  nv.putUChar("fails", 0);
  if (chosen == 1 && !provisioned) {
    go(HOME);
    autoArm = true;
    nextAuto = millis();
    notify("PIN OK / LINKING");
    return;
  }
  if (chosen == 7)
    go(NEWPIN);
  else {
    go(HOME);
    if (chosen == 2)
      autoArm = false;
    request(actions[chosen]);
  }
}
void buttons() {
  static bool prev[3] = {}, stable[3] = {};
  static uint32_t when[3] = {};
  for (int i = 0; i < 3; i++) {
    bool down = !digitalRead(keys[i]);
    if (down != prev[i]) {
      prev[i] = down;
      when[i] = millis();
    }
    if (millis() - when[i] >= 30 && stable[i] != down) {
      stable[i] = down;
      if (down)
        press(i);
    }
  }
  if (page >= ENTER && millis() - touched > 60000) {
    first = "";
    go(HOME);
  }
}
void txt(int x, int y, String s, bool reverse = false, int size = 1) {
  oled.setTextSize(size);
  oled.setTextColor(reverse ? 0 : 1);
  oled.setCursor(x, y);
  oled.print(s);
}
void pill(int x, int y, int w, String label, bool selected) {
  if (selected)
    oled.fillRoundRect(x, y, w, 10, 2, 1);
  txt(x + (w - 6 * int(label.length())) / 2, y + 1, label, selected);
}
void draw() {
  if (!displayOK)
    return;
  oled.clearDisplay();
  if (splash()) {
    int t = millis() - splashAt;
    int wide = min(56, t / 10);
    oled.drawCircle(64, 24, 17, 1);
    oled.fillCircle(64, 24, 10, 1);
    oled.fillRect(0, 23, 128, 22, 0);
    oled.drawFastHLine(64 - wide, 23, 2 * wide, 1);
    for (int y = 26; y < 35; y += 3)
      oled.drawFastHLine(64 - wide / 2, y, wide, 1);
    txt(23, 38, "HORIZON", false, 2);
    oled.drawFastHLine(10, 59, min(108, t * 108 / 1200), 1);
    oled.display();
    return;
  }
  bool live = online();
  String state = !socketReady ? "JOINING" : !live ? "SYNCING" : names[rx.mode];
  if (live && rx.mode == STARTING)
    state = "ARMING " + String(rx.remaining);
  bool inverse = live && rx.mode == ALARM && (millis() / 350) % 2;
  if (inverse)
    oled.fillRect(0, 0, 128, 10, 1);
  txt(0, 1, "HORIZON", inverse);
  for (int i = 0; i < 3; i++)
    if (socketReady && i < (WiFi.RSSI() > -60 ? 3 : WiFi.RSSI() > -75 ? 2 : 1))
      oled.fillRect(48 + i * 4, 7 - 2 * i, 2, 2 + i * 2, inverse ? 0 : 1);
  txt(127 - 6 * state.length(), 1, state, inverse);
  oled.drawFastHLine(0, 10, 128, 1);
  if (page == HOME) {
    for (int i = 0; i < 8; i++)
      pill(64 * (i % 2), 12 + 10 * (i / 2), 63, items[i], i == cursor);
  } else if (page == INFO_PAGE) {
    if (live) {
      String quality = rx.clearBeam ? "CLEAR" : "LOW";
      if (chosen == 6) {
        txt(1, 14, String(rx.adc), false, 2);
        txt(64, 14, quality);
        txt(64, 24, "MIN 1500");
        oled.drawRect(1, 35, 126, 5, 1);
        oled.fillRect(2, 36, rx.adc * 124UL / 4095, 3, 1);
        oled.drawFastVLine(2 + TRIP_LEVEL * 124UL / 4095, 33, 9, 1);
      } else {
        txt(1, 13, "ADC " + String(rx.adc) + " / 1500");
        txt(1, 23, "Hits " + String(rx.events));
        txt(70, 23, String(WiFi.RSSI()) + " dBm");
        txt(1, 33,
            rx.testing ? "TESTING GPIO27"
            : rx.muted ? "Sound OFF"
                       : "Sound ON");
      }
    } else {
      txt(1, 14, socketReady ? "WiFi OK / no reply" : "Waiting for WiFi");
      txt(1, 28, SSID);
    }
    pill(36, 42, 56, "Back", true);
  } else {
    String title = page == NEWPIN   ? "Set PIN"
                   : page == VERIFY ? "Repeat"
                   : chosen == 1    ? "Your PIN"
                                    : items[chosen];
    txt(2, 15, title);
    for (int i = 0; i < 4; i++) {
      int x = 61 + i * 16;
      oled.drawRoundRect(x, 13, 14, 21, 2, 1);
      if (i < int(entry.length()))
        oled.fillCircle(x + 7, 23, 3, 1);
      else if (i == int(entry.length())) {
        oled.fillRect(x + 1, 14, 12, 19, 1);
        txt(x + 2, 16, String(digit), true, 2);
      }
    }
    txt(2, 26, "UP +1");
    pill(0, 41, 41, "Add", cursor == 0);
    pill(43, 41, 41, "Del", cursor == 1);
    pill(86, 41, 41, "Back", cursor == 2);
  }
  oled.drawFastHLine(0, 53, 128, 1);
  String bottom;
  if (pending)
    bottom = "WAITING FOR REPLY";
  else if (note.length() && millis() - noticeAt < 1800)
    bottom = note;
  else if (locked())
    bottom = "PIN LOCK " + String(30 - (millis() - lockAt) / 1000) + "s";
  else if (page >= ENTER)
    bottom = "RIGHT move  SEL pick";
  else if (autoArm && !live)
    bottom = "AUTO ARM ON LINK";
  else if (!live)
    bottom = socketReady ? "WAITING FOR RECEIVER" : "POWER RECEIVER ON";
  else if (rx.mode == ALARM)
    bottom = rx.muted ? "SILENT / DISARM+PIN" : "ALARM / DISARM+PIN";
  else if (rx.mode == STARTING)
    bottom = "ARM IN " + String(rx.remaining) + "s  ADC " + String(rx.adc);
  else if (!provisioned && pin.length())
    bottom = "ARM + CURRENT PIN";
  else
    bottom = String(rx.muted ? "SILENT " : "SOUND ") + String(rx.adc) +
             (rx.clearBeam ? " CLEAR" : " LOW");
  txt(1, 56, bottom);
  oled.display();
}
void setup() {
  pinMode(EMITTER, OUTPUT);
  digitalWrite(EMITTER, LOW);
  for (int i : keys)
    pinMode(i, INPUT_PULLUP);
  pinMode(BUZZ, OUTPUT);
  networkStart();
  Serial1.begin(115200, SERIAL_8N1, 20, 21);
  Wire.begin(6, 7);
  for (int addr : {0x3c, 0x3d}) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      displayOK = oled.begin(SSD1306_SWITCHCAPVCC, addr, true, false);
      break;
    }
  }
  if (!displayOK)
    Serial.println("No SSD1306 found at 0x3C/0x3D on SDA6, SCL7.");
  else
    oled.setTextWrap(false);
  splashAt = millis();
  pin = nv.getString("pin", "");
  failures = nv.getUChar("fails", 0);
  lockAt = millis();
  provisioned = pin.length() == 4 && nv.getBool("v3armed", false);
  chosen = 1;
  if (!pin.length())
    go(NEWPIN);
  else if (!provisioned)
    go(ENTER);
  // Only connect a current-limited bench LED to GPIO10.
  digitalWrite(EMITTER, HIGH);
}
void diagnostics() {
  static char buf[12];
  static int n = 0;
  static uint32_t replied = 0;
  for (int i = 0; i < 32 && Serial1.available(); i++) {
    char c = Serial1.read();
    if (c == '\n') {
      buf[n] = 0;
      if (!strcmp(buf, "STATUS?") && millis() - replied >= 300) {
        Serial1.printf("H1 %s %u %u\n", online() ? names[rx.mode] : "OFFLINE",
                       online() ? rx.adc : 0, online() ? rx.events : 0);
        replied = millis();
      }
      n = 0;
    } else if (n < 11)
      buf[n++] = c;
  }
}
void loop() {
  networkTick();
  if (!socketReady) {
    expectedToken = 0;
    if (pending) {
      pending = false;
      notify("UNCONFIRMED");
    }
  }
  if (secondTone && millis() - chirpAt > 80) {
    secondTone = false;
    beep(2350, 75);
  }
  diagnostics();
  if (displayOK)
    buttons();
  Packet p;
  IPAddress from;
  for (int n = 0; n < 4 && nextFrame(p, from); n++)
    if (p.action == REPORT && expectedToken && p.token == expectedToken &&
        millis() - tokenSent < 1800) {
      expectedToken = 0;
      markLive();
      rx = p;
      if (pending && p.id == req.id) {
        pending = false;
        if (req.action == ARM && p.result == 1)
          autoArm = false;
        if (req.action == ARM && p.result == 1 && !provisioned) {
          provisioned = true;
          nv.putBool("v3armed", true);
        }
        notify(p.result == 1   ? (req.action == ARM         ? "ARMING / 5 SEC"
                                  : req.action == TEST_BUZZ ? "TEST / TWO BEEPS"
                                                            : "CONFIRMED")
               : p.result == 2 ? "DISARM FIRST"
               : p.result == 3 ? "ARM FIRST"
                               : "REJECTED");
        if (p.result == 1) {
          beep(1580, 55);
          chirpAt = millis();
          secondTone = true;
        } else
          beep(420, 120);
      }
    }
  if (pending && millis() - asked > 2600) {
    pending = false;
    notify("UNCONFIRMED");
  }
  // Enroll only once. Never auto-rearm after the user deliberately disarms.
  if (autoArm && online() && !pending && (int32_t)(millis() - nextAuto) >= 0) {
    if (rx.mode == IDLE) {
      request(ARM);
      nextAuto = millis() + 3400;
    } else if (rx.mode == FAULT) {
      autoArm = false;
      notify("FAULT / DISARM");
    } else {
      autoArm = false;
      if (!provisioned) {
        provisioned = true;
        nv.putBool("v3armed", true);
      }
    }
  }
  if (millis() - lastPoll >= (pending ? 400u : 200u)) {
    lastPoll = millis();
    if (pending)
      transmit(req);
    else
      transmit(Packet());
  }
  if (millis() - lastDraw >= (splash() ? 50u : 110u)) {
    lastDraw = millis();
    draw();
  }
  delay(1);
}
