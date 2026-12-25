# HORIZON

**A two-board optical alarm with a phone and desktop dashboard.** The sender provides the light source and controls. The receiver watches the beam and decides when to trigger the alarm. The dashboard shows what happened, even if the phone was offline at the time.

> **Design stage** · Proposed wiring and behavior for a bench prototype. Firmware, app, and hardware tests are still ahead. This is an educational project, unsuitable for protecting occupied spaces.

[System links](#system-links) · [Sender](#sender) · [Receiver](#receiver) · [Dashboard](#dashboard) · [Alarm logic](#alarm-logic) · [Access and Codebreaker](#access-and-codebreaker) · [Build plan](#build-plan)

## System links

The three systems are the sender, receiver, and companion app. The optional Pico is an accessory.

```mermaid
flowchart TD
    S["Sender · ESP32-C3"] -->|Light beam| R["Receiver · ESP32-WROOM-32D"]
    S <-->|Encrypted ESP-NOW| R
    S <-->|Wi-Fi| W["2.4 GHz router"]
    R <-->|Wi-Fi| W
    W <-->|Local network| A["Phone or computer"]
    W -->|Internet| P["Push service"]
    P -->|Alerts| A
```

| Path | Responsibility |
|---|---|
| Optical | The receiver measures light independently of network traffic. |
| ESP-NOW | Paired, encrypted unicast carries commands, confirmations and a heartbeat every second. Both radios must stay on the same channel. |
| Wi-Fi | Give each board its own LAN address using DHCP. Use the same 2.4 GHz access point and channel. The app reads both boards and sends authorized commands to the receiver. |
| Internet | The receiver reports alarm events. The sender can report a missing receiver. Deduplicate alerts by event ID. Keep remote delivery separate from local detection. |

If the router fails, the receiver keeps monitoring locally. ESP-NOW may also lose contact during channel changes. After three missed heartbeats, show **Link lost** and the last confirmed state with its age. Reconnect and request a fresh state before showing a live status.

## Sender

**Tenstar ESP32-C3 Super Mini** · One small four-pin I²C screen, three momentary buttons, a passive buzzer and a light source.

```mermaid
flowchart TD
    B["Up · Right · Select"] -->|Active low| C["ESP32-C3"]
    C -->|I²C| O["0.9 inch display"]
    C -->|PWM via driver| Z["Feedback buzzer"]
    C -->|Current limiting resistor| L["Bench LED"]
    U["Computer"] <-->|USB-C| C
```

Proposed GPIO numbers refer to board labels. Verify the exact board revision before wiring. Disconnect power while changing connections.

| Part | Proposed connection | Check before use |
|---|---|---|
| Display | SDA → GPIO6, SCL → GPIO7, GND → GND | Verify 3.3 V compatibility, address, resolution and controller. SSD1306 is a working assumption. Set I²C pins explicitly. |
| Up / Right / Select | GPIO0 / GPIO1 / GPIO3 respectively | Other side of each switch to GND. Enable internal pull-ups and debounce presses. |
| Passive buzzer | GPIO4 → driver input | Confirm buzzer voltage and current. Use a suitable transistor stage for the load. |
| Bench light | GPIO10 → 330 Ω → red LED anode, cathode → GND | Test over a short enclosed path with a matte light shield. |
| HW-493 laser | Leave disconnected | Power, pin functions and optical class remain unverified. Keep the LED for testing. Avoid any exposed beam across a walkway. |
| USB-C | Computer cable | Power, programming and serial diagnostics. A passive adapter cannot give the C3 USB host capability. |

**Navigation** · Up moves one row and wraps from the top to the bottom. Right moves one column and wraps to the left. Select activates the highlighted item. Skip empty cells. Every submenu includes **Back**.

| Screen | Controls |
|---|---|
| Home | Arm, Disarm, Status, Settings, Terminal |
| PIN entry | Digits 0–9, Delete, OK, Back. Mask the four digits. |
| Status | Beam reading, receiver state, heartbeat age, Wi-Fi signal, event history |
| Settings | Silent or audible mode, change PIN, calibration, output test, restart |
| Terminal | Accessory status, Codebreaker, Back |

Use short clicks for navigation, a robotic sound during processing and a rising chime only after confirmation. Silent mode mutes both boards.

## Receiver

**ESP32-WROOM-32D development board** · The receiver owns the alarm state and stores the event history. Confirm that the carrier exposes these GPIOs.

```mermaid
flowchart TD
    V["3.3 V"] --> L["Photoresistor"]
    L --> N["Sense node"]
    N --> D["10 kΩ to GND"]
    N -->|GPIO34 · ADC1| R["ESP32"]
    R -->|GPIO25| G["330 Ω and green LED"]
    R -->|GPIO26| A["330 Ω and red LED"]
    R -->|GPIO27| T["Transistor driver"]
    T --> B["Alarm buzzer"]
    R <-->|SPI| SD["Optional HW-203 logger"]
```

| Part | Wiring and purpose |
|---|---|
| Light sensor | 3.3 V → photoresistor → GPIO34 sense node → 10 kΩ → GND. More light raises the voltage. ADC1 works alongside Wi-Fi. |
| Optional filter | 100 nF ceramic marked 104 from the sense node to GND. Measure response time after adding it. |
| Indicators | Each GPIO feeds its own 330 Ω resistor and LED anode. Cathodes go to GND. |
| Buzzer | GPIO27 controls a driver. Confirm the buzzer model and supply before choosing the transistor and resistor. Include flyback protection for a magnetic load. |
| Optional storage | HW-203 with SanDisk 4 GB SDHC Class 10, FAT32. Proposed CS 21, MOSI 23, MISO 19, SCK 18. Verify the reader's 3.3 V supply input and logic levels first. Back up existing files before testing. |

Use a common ground within each board and its peripherals. Keep 5 V off all ESP32 GPIOs. The wireless boards can have independent supplies.

**Calibration** · Record the ADC range with the bench LED visible and then blocked. If the ranges overlap, improve alignment or shielding. Set separate trip and recovery thresholds between the ranges. Require a sustained drop and test quick interruptions before choosing the final delay.

| Receiver state | Green | Red | Sound |
|---|---|---|---|
| Disarmed | Slow blink | Off | Off |
| Armed and clear | Steady | Off | Off |
| Triggered | Off | Flashing | Alarm unless silent |
| Sensor fault | Off | Double blink | Warning unless silent |

Show link loss separately on the OLED. Never let a network warning hide an active alarm.

## Dashboard

Start with a phone-sized web app that also works on a computer. Use simulated events while the boards are being assembled.

```mermaid
flowchart TD
    S["Sender status"] --> D["Dashboard"]
    R["Receiver events"] --> D
    D --> L["Live beam graph and link health"]
    D --> H["Event timeline and CSV export"]
    D --> C["Authenticated controls"]
    C -->|Request| A["Receiver command handler"]
    A -->|Confirmed state| D
```

- Show alarm state, silent mode, last update, signal level and delivery status. Mark stale data clearly.
- Start with local viewing. Enable commands only after authentication and secure transport are working. Keep device endpoints private.
- For iPhone background alerts, plan an HTTPS Home Screen web app, notification permission and a push backend. Test separately from the open dashboard.
- Save event ID, source, time, event type, resulting state and delivery status. Use uptime and a boot identifier when time is unavailable. Never record PINs or keys.

## Alarm logic

```mermaid
flowchart TD
    B["Boot and restore saved state"] --> T{"Sensor ready?"}
    T -->|No| F["Report fault and retry"]
    F --> T
    T -->|Yes| S{"Saved state"}
    S -->|Disarmed| D["Disarmed"]
    S -->|Armed| M["Monitor beam"]
    S -->|Triggered| A["Alarm latched"]
    D -->|Authorized arm and clear beam| M
    M -->|Confirmed interruption| A
    A --> E["Log event and queue alert"]
    A -->|Authorized disarm| D
    M -->|Authorized disarm| D
```

**State agreement** · The sender shows Pending while the receiver checks an authorized request. The receiver persists the new state and returns the request ID and result. Retry with the same ID to avoid duplicate actions. On timeout show Unconfirmed and query the receiver. A successful radio transmission alone cannot confirm disarming.

**Rearm and restart** · Restoring the light does not clear a latched alarm. Require a clear beam before rearming. A coordinated restart restores the receiver first, then resynchronizes the sender. Preserve history and settings. If saved state is missing or corrupt, show Setup or Fault and require local review.

## Access and Codebreaker

```mermaid
flowchart TD
    P["Local PIN"] --> V{"Authorized?"}
    C["Paired app or accessory"] --> V
    V -->|Yes| R["Request receiver action"]
    V -->|No| W["Log denial and enforce cooldown"]
    T["Terminal"] --> G["Codebreaker simulation"]
    G --> N["Number animation or math puzzle"]
    N --> E["Demo result and return to menu"]
```

| Method | Plan |
|---|---|
| Four-digit PIN | First physical control. Limit attempts and persist cooldowns across restarts. Require current authorization to change the PIN. |
| Dashboard | Enroll approved devices. Confirm sensitive actions and allow revocation. |
| Bluetooth LE | Later phone option with authenticated pairing and explicit approval. Proximity alone grants no access. |
| Raspberry Pi Pico | Optional wired accessory with a dedicated digital interface and enrollment. A fixed analog voltage cannot establish identity. |
| SD or USB | A recognized accessory could open a Terminal menu. Treat media as data only. Never execute files or grant access on insertion. A sender-side reader needs a separate pin plan. The receiver's optional SD card is for logging. |
| RFID | Deferred until the RC522 can reliably read a test tag. |

**Codebreaker** is an isolated hacking-themed demo. Animate four-digit numbers in order over a configurable 15–30 seconds, with a progress bar, estimated time remaining and synthesized clicks. Offer a math puzzle using π or Euler’s number. Use synthetic data only. The demo cannot read real credentials, submit guesses, send alarm commands or clear history. A live alarm interrupts the demo.

## Build plan

| Stage | Pass condition |
|---|---|
| 1 · Dashboard mockup | Simulate clear, blocked, silent and disconnected states on phone and desktop. |
| 2 · Receiver bench test | Block the LED path. One interruption creates one event. Silent mode preserves visual alerts and logging. |
| 3 · Sender controls | Verify button wraparound, Back on every screen and masked PIN entry. |
| 4 · Board synchronization | Drop a confirmation and repeat a request. No duplicate action or false success appears. |
| 5 · Connectivity | Disconnect internet, then router power. Verify local detection and queued event delivery after recovery. |
| 6 · Recovery | Restart each board during an alarm. Verify state and history survive. Confirm Codebreaker cannot change either. |

**Later options** · Backup power, a custom PCB and enclosure, and additional zones. Temperature sensing and a separate 433 MHz link are outside the first build.

## Technical references

- Espressif [ESP-NOW channels, encryption and acknowledgments](https://docs.espressif.com/projects/esp-idf/en/latest/esp32c3/api-reference/network/esp_now.html)
- Espressif [C3 USB Serial/JTAG limits](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c3/api-guides/usb-serial-jtag-console.html) and [ESP32 ADC design guidance](https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32/schematic-checklist.html)
- Apple [Web Push for Home Screen apps](https://developer.apple.com/documentation/usernotifications/sending-web-push-notifications-in-web-apps-and-browsers)
- FDA [Laser safety](https://www.fda.gov/radiation-emitting-products/laser-products-and-instruments/frequently-asked-questions-about-lasers)
