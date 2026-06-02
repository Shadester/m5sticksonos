# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Commands

```bash
pio run                              # compile
pio run -t upload                    # compile + flash
pio device monitor                   # serial monitor (115200 baud)
pio run -t upload && pio device monitor  # flash + monitor
```

If `platformio.ini` changes (board ID, new lib), run `pio run` first to fetch dependencies before flashing.

## Architecture

Single-purpose ESP32 firmware: M5Stick as a Sonos remote. Three layers, four source files.

### Sonos SOAP client — `src/sonos.h` / `src/sonos.cpp`

All speaker communication is HTTP POST to `http://<SONOS_IP>:1400/MediaRenderer/AVTransport/Control` with a SOAP envelope. Uses Arduino `HTTPClient` + `WiFiClient`.

- `soapRequest(action, innerBody)` — private helper that wraps and sends any SOAP action, returns the raw response body.
- `play()` / `pause()` / `next()` — simple control commands.
- `toggle()` — calls `getState()` then plays or pauses.
- `getNowPlaying()` — calls `GetPositionInfo`, extracts and HTML-unescapes the DIDL-Lite `<TrackMetaData>` blob, then pulls `<dc:title>` and `<dc:creator>`. Falls back to `<r:streamContent>` for radio streams (format: "Artist - Title").
- `between(src, openTag, closeTag)` — the substring helper used by all metadata parsing; no XML library dependency.

The `NowPlaying` struct holds `title`, `artist`, and `TransportState`. Its `operator==` drives the diff logic in the UI layer.

### UI renderer — `src/ui.h` / `src/ui.cpp`

Drives `M5.Display` (LovyanGFX, configured by M5Unified). Portrait 135×240.

- `render(np)` — compares against `_last`; redraws only on change (avoids flicker).
- `showStatus(msg)` — full-screen status text for WiFi connecting, errors, etc. Resets `_last` so the next `render()` will force a redraw.
- `drawStateIcon()` — draws a filled triangle (play), two bars (pause), or a square (stop/unknown) from primitives; no bitmaps needed.
- `drawWrapped()` — simple word-wrap at `charsPerLine` boundaries; truncates the last line with `…`.

### Glue — `src/main.cpp`

`setup()`: `M5.begin()`, `ui.begin()`, WiFi connect, initial Sonos query.

`loop()`:
1. `M5.update()` — required by M5Unified every loop for button debounce.
2. `BtnA.wasPressed()` → `sonos.toggle()` + immediate display refresh.
3. `BtnB.wasPressed()` → `sonos.next()` + 300 ms delay + display refresh.
4. Every 3 s → `sonos.getNowPlaying()` + `ui.render()` (no-op if unchanged).
5. WiFi watchdog — retries every 10 s if connection drops.

### Config — `src/config.h` (gitignored)

Holds `WIFI_SSID`, `WIFI_PASSWORD`, `SONOS_IP`, `SONOS_PORT`. Template is `src/config.example.h`.

## Key constraints

- **Board ID matters:** `platformio.ini` starts with `m5stick-c-plus2`. If the device is genuinely an ESP32-S3 variant, the board ID must change (code is unaffected). M5Unified logs the detected model on serial at boot.
- **No XML library:** metadata parsing uses `between()` string helpers to keep flash footprint small. Keep it that way.
- **Group coordinator:** `SONOS_IP` must point to the group coordinator. If grouped speakers show wrong metadata, see README.
- **Language server warnings** (`Arduino.h` not found, `String` unknown, etc.) are from the host clang LSP and are not real — PlatformIO's avr/esp32 toolchain resolves them.
