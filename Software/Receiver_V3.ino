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

  RECEIVER | ESP32 Dev Module (original ESP32-WROOM-32D)
  GPIO34: 3V3 -> LDR -> sense -> 10k -> GND, 100 nF sense to GND.
  Green 25 and red 26 through 330 ohms each. Active buzzer driver 27.
  No calibration. 1500 or higher is clear. Under 1500 for 80 ms trips.
  5 s grace period, then latched. Disarm with the PIN on the sender.
  Send TEST over USB at 115200 baud while disarmed to test GPIO27.
  Active high active buzzer driver by default. See settings next to BUZZ.
  Keep away from ears. Use a current-limited bench LED for beam tests.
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
constexpr bool IS_RECEIVER = true;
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
void testBuzzer();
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
      if (consoleLine.equalsIgnoreCase("TEST"))
        testBuzzer();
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

// The input must be >= 1500 to count as clear. A short low glitch
// does not trigger. Use the average of four consecutive conversions.
constexpr int GREEN = 25, RED = 26, BUZZ = 27, LDR = 34;
constexpr uint32_t ARM_DELAY = 5000, LOW_TIME = 80;
constexpr bool ACTIVE_LOW = false;     // only for an inverting buzzer module
constexpr bool PASSIVE_BUZZER = false; // true for passive piezo + driver
struct Beam {
  uint16_t level = 0;
  bool clear = false, lowStarted = false;
  uint32_t lowSince = 0;
  void sample(uint16_t adc, uint32_t now) {
    level = adc;
    clear = adc >= TRIP_LEVEL;
    if (clear)
      lowStarted = false;
    else if (!lowStarted) {
      lowSince = now;
      lowStarted = true;
    }
  }
  bool broken(uint32_t now) const {
    return lowStarted && !clear && now - lowSince >= LOW_TIME;
  }
};
Beam beam;
Packet state;
IPAddress replyIP;
uint32_t sampled = 0, challengeAt = 0, armedAt = 0, testAt = 0, triggeredAt = 0;
bool testing = false;
void refreshChallenge() {
  state.challenge = nonce();
  challengeAt = millis();
}
void record(uint8_t m) {
  state.mode = m;
  // A restart during countdown resumes monitoring after a fresh grace period.
  nv.putUChar("mode", m == STARTING ? WATCH : m);
  if (m == ALARM) {
    triggeredAt = millis();
    testing = false;
    if (state.events < 65535)
      state.events++;
    nv.putUShort("events", state.events);
  }
  Serial.printf("%lu ms | %s | ADC %u\n", millis(), names[m], beam.level);
}
void startArming() {
  testing = false;
  state.muted = 0; // All new sessions start audible, including after migration.
  armedAt = millis();
  record(STARTING);
}
void monitorBeam(uint32_t t) {
  if (state.mode == STARTING && t - armedAt >= ARM_DELAY) {
    if (beam.broken(t))
      record(ALARM);
    else
      record(WATCH);
  }
  if (state.mode == WATCH && beam.broken(t))
    record(ALARM);
}
void testBuzzer() {
  if (state.mode != IDLE) {
    Serial.println("Disarm before test");
    return;
  }
  testing = true;
  testAt = millis();
  Serial.println("BUZZ TEST | GPIO27 | two 200 ms pulses");
}
void report() {
  state.adc = beam.level;
  state.clearBeam = beam.clear;
  uint32_t age = millis() - armedAt;
  state.remaining = (state.mode == STARTING && age < ARM_DELAY)
                        ? (ARM_DELAY - age + 999) / 1000
                        : 0;
  state.testing = testing;
  sendFrame(state, replyIP);
}
void handle(Packet p) {
  if (p.action >= REPORT)
    return;
  state.token = p.token;
  if (!online() && millis() - challengeAt > 3500)
    refreshChallenge();
  markLive();
  if (p.action == POLL || !p.id || p.challenge != state.challenge ||
      p.id == state.id) {
    report();
    return;
  }
  state.id = p.id;
  refreshChallenge();
  state.result = 1;
  switch (p.action) {
  case ARM:
    if (state.mode == IDLE)
      startArming();
    else
      state.result = 2;
    break;
  case DISARM:
    testing = false;
    state.muted = 0;
    record(IDLE);
    break;
  case MUTE:
  case SOUND:
    if (state.mode == IDLE)
      state.result = 3;
    else
      state.muted = p.action == MUTE;
    break;
  case TEST_BUZZ:
    if (state.mode == IDLE)
      testBuzzer();
    else
      state.result = 2;
    break;
  default:
    state.result = 4;
  }
  report();
}
void driveBuzzer(bool on) {
  static int previous = -1;
  if (previous == int(on))
    return;
  previous = on;
  if (PASSIVE_BUZZER) {
    if (on)
      tone(BUZZ, 2200);
    else
      noTone(BUZZ);
  } else
    digitalWrite(BUZZ, (on != ACTIVE_LOW) ? HIGH : LOW);
}
bool updateSound(uint32_t now) {
  uint32_t elapsed = now - testAt;
  if (testing && elapsed >= 600)
    testing = false;
  if (state.mode == ALARM && !state.muted) {
    // Distinctive three-pulse pattern, repeated until authorized disarm or
    // mute.
    uint32_t phase = (now - triggeredAt) % 1300;
    return phase < 225 || (phase >= 320 && phase < 545) ||
           (phase >= 640 && phase < 1040);
  }
  return state.mode == IDLE && testing && (elapsed < 200 || elapsed >= 400);
}
void setup() {
  pinMode(RED, OUTPUT);
  pinMode(GREEN, OUTPUT);
  pinMode(BUZZ, OUTPUT);
  digitalWrite(BUZZ, ACTIVE_LOW ? HIGH : LOW);
  networkStart();
  analogReadResolution(12);
  state.events = nv.getUShort("events", 0);
  uint8_t stored = nv.getUChar("mode", IDLE);
  state.action = REPORT;
  refreshChallenge();
  if (stored == ALARM) {
    state.mode = ALARM;
    triggeredAt = millis();
  } else if (stored == WATCH || stored == STARTING) {
    state.mode = STARTING;
    armedAt = millis();
  } else if (stored != IDLE)
    state.mode = FAULT;
  Serial.println("HORIZON V3 | 1500 clear | TEST when disarmed");
}
void loop() {
  networkTick();
  uint32_t t = millis();
  if (t - sampled >= 5) {
    sampled = t;
    uint32_t sum = 0;
    for (int i = 0; i < 4; i++)
      sum += analogRead(LDR);
    beam.sample(sum / 4, t);
    monitorBeam(t);
  }
  Packet p;
  for (int n = 0; n < 3 && nextFrame(p, replyIP); n++)
    handle(p);
  t = millis();
  bool sounding = updateSound(t);
  driveBuzzer(sounding);
  bool alarm = state.mode == ALARM;
  bool green = state.mode == WATCH || (state.mode == IDLE && t % 2000 < 130) ||
               (state.mode == STARTING && t % 500 < 250);
  bool red = alarm ? t % 300 < 150
                   : state.mode == FAULT ||
                         (!online() && t % 2000 >= 500 && t % 2000 < 600) ||
                         (testing && sounding);
  digitalWrite(GREEN, green);
  digitalWrite(RED, red);
  static uint32_t monitor;
  if (t - monitor >= 1000) {
    monitor = t;
    Serial.printf("%s | ADC %u | %s / 1500 | %s | %s | alarms %u\n",
                  names[state.mode], beam.level, beam.clear ? "CLEAR" : "LOW",
                  state.muted ? "SILENT" : "AUDIBLE",
                  online()                     ? "LINK OK"
                  : !apReady                   ? "AP STARTING"
                  : WiFi.softAPgetStationNum() ? "WAITING FOR DATA"
                                               : "WAITING FOR C3",
                  state.events);
  }
  delay(1);
}
