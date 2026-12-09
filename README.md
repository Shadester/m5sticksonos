<div align="center">

# 🎵 M5Stick Sonos Remote

**A tiny Sonos remote for your desk or wall.** Track, artist, album and a live progress bar on an [M5StickS3](https://shop.m5stack.com/products/m5sticks3-esp32s3-mini-iot-dev-kit). No cloud, no server.

![ESP-IDF](https://img.shields.io/badge/ESP--IDF-5.5-e7352c?logo=espressif&logoColor=white)
![M5Unified](https://img.shields.io/badge/M5Unified-M5StickS3-444)
![ESP32-S3](https://img.shields.io/badge/ESP32--S3-240×135-444)
![UPnP](https://img.shields.io/badge/Sonos-UPnP%20%2F%20SOAP-2b7bb9)
![License](https://img.shields.io/badge/license-MIT-2ea44f)

<br>

<a href="https://shop.m5stack.com/products/m5sticks3-esp32s3-mini-iot-dev-kit"><img src="https://shop.m5stack.com/cdn/shop/files/1_f50b328d-f753-4bef-92ec-6f0e8a69e5c0_1200x1200.webp?v=1769049123" width="280" alt="M5StickS3"></a>

<sub>The M5StickS3 (product image from <a href="https://shop.m5stack.com/products/m5sticks3-esp32s3-mini-iot-dev-kit">M5Stack</a>)</sub>

</div>

Front button plays/pauses; side button skips. It talks directly to the Sonos speaker over the local network using the UPnP/SOAP API (port 1400): no cloud, no Sonos account, no intermediary.

---

## Features

- 🎶 **Now playing** — track title, artist, and album with proper UTF-8 rendering (handles `å ä ö é ʼ …`)
- 📊 **Progress bar** — live track position, updated every 3 seconds; hides automatically for radio streams
- ⏯️ **Transport state** — ▶ / ⏸ / ■ glyph in the status bar, colored green / amber / grey
- 🔋 **Clock & battery** — status strip always shows time and battery level
- 😴 **Staged sleep** — screen off after 60 s idle (WiFi stays connected through automatic light sleep, so a button press is instant), deep sleep after 120 s on battery (front buttons wake it and it reconnects), full power-off after 2 h (side power button wakes with a cold boot). On USB the device never sleeps deeper than screen off.
- 🍃 **Low power** — 80 MHz CPU, automatic light sleep, dimmed display (brightness 40), WiFi max modem sleep, 11 dBm TX power, WPA2 (the WPA3 handshake stalled connects), 5 V boost rail, PSRAM and IMU/mic/speaker off
- 📈 **Battery drain log** — a circular log in NVS that survives power-off, printed over serial (see below)

---

## Hardware

Any **[M5StickS3](https://shop.m5stack.com/products/m5sticks3-esp32s3-mini-iot-dev-kit)** (or compatible M5Stick with an ESP32-S3). On first boot, check the serial log for the board M5GFX auto-detected (`board_M5StickS3`).

| Button | Action |
|--------|--------|
| Front (M5 logo) | Play / Pause |
| Side / top edge | Next track |
| Side power button | Wake from the 2 h power-off (cold boot) |
| Side button (next) held at boot | Clear the battery log |

---

## Setup

### 1. Prerequisites

- [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/get-started/) v5.5 (tested with 5.5.4), installed and exported (`. ~/esp/esp-idf-v5.5.4/export.sh`)
- USB-C cable to flash the device

### 2. Config

Copy `sdkconfig.secrets.example` to `sdkconfig.secrets` (it is gitignored) and fill in your values:

```
CONFIG_SONOS_WIFI_SSID="YourSSID"
CONFIG_SONOS_WIFI_PASSWORD="YourPassword"
CONFIG_SONOS_SPEAKER_IP="192.168.1.x"   # group coordinator speaker
```

These are read when `sdkconfig` is generated, so run `rm -f sdkconfig && idf.py reconfigure` after editing. You can also set them (and the timezone, speaker port or a static IP) interactively with `idf.py menuconfig` → *Sonos Remote*.

**Faster boot:** a static IP (menuconfig → *Sonos Remote*) skips DHCP, about 1 s.

**Finding your speaker's IP:** Sonos app → Settings → System → [room] → About. It is worth setting a DHCP reservation so the IP never changes.

**Group coordinator:** If your speakers are grouped, the speaker IP must point to the *coordinator* — the speaker that controls playback for the group. If metadata is blank or wrong, this is the likely cause. The Sonos app shows which speaker is the coordinator in the group view.

### 3. Pre-flash sanity check

Confirm the speaker is reachable from your computer before flashing:

```bash
curl -s -X POST http://192.168.1.x:1400/MediaRenderer/AVTransport/Control \
  -H 'Content-Type: text/xml; charset="utf-8"' \
  -H 'SOAPACTION: "urn:schemas-upnp-org:service:AVTransport:1#GetTransportInfo"' \
  -d '<?xml version="1.0" encoding="utf-8"?>
<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"
            s:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/">
  <s:Body>
    <u:GetTransportInfo xmlns:u="urn:schemas-upnp-org:service:AVTransport:1">
      <InstanceID>0</InstanceID>
    </u:GetTransportInfo>
  </s:Body>
</s:Envelope>'
```

A valid response contains `<CurrentTransportState>PLAYING</CurrentTransportState>` (or `PAUSED_PLAYBACK` / `STOPPED`).

---

## Build & Flash

```bash
. ~/esp/esp-idf-v5.5.4/export.sh                # once per shell
idf.py build                                    # compile only
idf.py -p /dev/cu.usbmodemXXXX flash            # compile + flash
idf.py -p /dev/cu.usbmodemXXXX monitor          # serial monitor (Ctrl-] to exit)
```

The M5Stack libraries (M5Unified, M5GFX) are fetched by the IDF component manager on the first build. The partition table keeps the NVS offset used by earlier (Arduino) builds, so the battery log survives re-flashing. The app partition is 4 MB because the wide-coverage fonts (used for titles with characters like `Æ`, `ö`, `é`) are large.

Parsing has a host-side check: `c++ -std=c++17 -Imain test/didl_test.cpp main/didl.cpp -o /tmp/didl_test && /tmp/didl_test`.

---

## How it works

The firmware is one event-driven task over M5Unified + ESP-IDF WiFi, plus a small battery logger. Buttons, timers and WiFi events all post to a queue the task blocks on, so while the screen is off nothing runs and the chip can light-sleep with WiFi still connected:

```mermaid
flowchart LR
    subgraph M5StickS3
        MAIN["main.cpp<br/>event loop, buttons,<br/>sleep state machine"]
        WIFI["wifi<br/>station, auto-reconnect"]
        SONOS["sonos<br/>SOAP client, DIDL-Lite parser"]
        UI["ui<br/>240×135 diff-based redraws"]
        LOG["batlog<br/>drain log in NVS"]
    end
    MAIN -- "play, pause, next" --> SONOS
    MAIN -- "poll every 3 s" --> SONOS
    SONOS -- "now playing, progress" --> MAIN
    MAIN -- "render" --> UI
    MAIN -- "sleep, wake, boot" --> LOG
    WIFI -- "up / down events" --> MAIN
    SONOS <-- "HTTP POST :1400" --> SPK["Sonos speaker"]
```

| Layer | Files | Responsibility |
|-------|-------|----------------|
| Sonos client | `main/sonos.h / .cpp` | Keep-alive HTTP POST of SOAP requests to port 1400 (`esp_http_client`) |
| Parsing | `main/didl.h / .cpp` | DIDL-Lite metadata and progress parsing; pure C++, host-tested |
| WiFi | `main/wifi.h / .cpp` | Station with backoff reconnect; optional static IP |
| UI renderer | `main/ui.h / .cpp` | Drives the 240 × 135 display; diff-based redraws to avoid flicker |
| Glue | `main/main.cpp` | Event loop, buttons, sleep state machine, power management |
| Battery log | `main/batlog.h / .cpp` | NVS-backed drain log across power-off |

The Sonos API returns track metadata as a double-encoded DIDL-Lite XML blob inside a SOAP envelope. The client HTML-unescapes it at two levels (blob, then fields), decodes numeric character references (`&#233;` → é, `&#x2019;` → '), and falls back to `<r:streamContent>` for radio streams. No XML library — just string helpers — to keep the flash footprint small. Configuration lives in `main/Kconfig.projbuild`.

---

## Power states

Idle time counts from the last button press, boot or wake. Sonos polling does not reset it.

| Idle (battery) | State | WiFi | Screen | Wake |
|---|---|---|---|---|
| 0–60 s | Awake | connected, polls Sonos every 3 s | on | n/a |
| 60–120 s | Light sleep (automatic) | stays connected, wakes at beacons | off | front buttons, instant |
| 120 s – 2 h | Deep sleep | off | off, LCD power cut | front buttons: reboot, `WiFi...`, then the track (that press only wakes) |
| after 2 h | Power-off | off | off | side power button (cold boot) |

On USB the screen still turns off at 60 s, but the CPU stays awake and the stick never sleeps deeper or powers off.

---

## Battery drain log

`batlog` keeps the last 48 samples (epoch, mV, mA, %, event, charging) in NVS, so they survive the full power-off. It records `BOOT`, `DISPLAY_SLEEP`, `DEEP_SLEEP`, `POWER_OFF` and `WAKE`. The log is printed over serial on every boot, and again when you send any key in the serial monitor (`c` also clears it). While on USB it is re-printed every 15 s.

Read only the rows without `CHG`: on USB the stick runs from the 5 V rail, so drain numbers there mean nothing.

---

## License

MIT
