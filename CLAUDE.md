# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Commands

```bash
~/.platformio/penv/bin/pio run                              # compile
~/.platformio/penv/bin/pio run -t upload                    # compile + flash
~/.platformio/penv/bin/pio device monitor                   # serial monitor (115200 baud)
~/.platformio/penv/bin/pio run -t upload && ~/.platformio/penv/bin/pio device monitor
```

Use the full path — the `rtk` hook rewrites `pio` to `rtk pio`, but `rtk` is not on PATH in this shell.

If `platformio.ini` changes (board ID, new lib), run `pio run` first to fetch dependencies before flashing.

## Architecture

Single-purpose ESP32-S3 firmware: M5Stick as a Sonos remote. Three layers, five source files.

### Sonos SOAP client — `src/sonos.h` / `src/sonos.cpp`

All speaker communication is HTTP POST to `http://<SONOS_IP>:1400/MediaRenderer/AVTransport/Control` with a SOAP envelope. Uses Arduino `HTTPClient` + `WiFiClient`.

- `soapRequest(action, innerBody)` — private helper; builds envelope, POSTs, returns raw response body (capped at 8 KB).
- `play()` / `pause()` / `next()` — simple control commands.
- `toggle()` — calls `getState()` then plays or pauses.
- `getNowPlaying()` — calls `GetPositionInfo` + `GetTransportInfo`. Parses:
  - `<RelTime>` / `<TrackDuration>` → `elapsedSec` / `durationSec` (via `hmsToSeconds()`; -1 for streams/unknown)
  - `<TrackMetaData>` DIDL-Lite blob (double HTML-unescaped) → `title`, `artist`, `album`
  - Falls back to `<r:streamContent>` (`"Artist - Title"` format) for radio streams
- `htmlUnescape()` — decodes named entities *and* numeric character references (`&#39;`, `&#xE9;`). **Order matters:** `&amp;` is decoded last so each call strips exactly one escape level (the function is applied twice: once to the blob, once to the fields).
- `between(src, openTag, closeTag)` — substring helper used by all parsing; no XML library.

`NowPlaying` holds `title`, `artist`, `album`, `state`, `elapsedSec`, `durationSec`. `operator==` compares only the first four — **progress fields are intentionally excluded** so advancing position doesn't trigger a full `drawScreen()` repaint.

### UI renderer — `src/ui.h` / `src/ui.cpp`

Drives `M5.Display` (LovyanGFX via M5Unified). **Landscape 240 × 135** (`setRotation(1)`), button on the right.

Layout (top → bottom):
- **Status bar** (18 px): state glyph (▶/⏸/■) + clock + battery %
- **Separator line** (1 px)
- **Content area**: text block vertically centred between separator and progress bar
  - Title — `DejaVu24`, white, up to 2 lines
  - Artist — `DejaVu18`, light grey, 1 line
  - Album — `DejaVu12`, dim grey, 1 line
- **Progress bar** (5 px, bottom): state-coloured fill over a dim track; hidden for streams (`durationSec <= 0`)

Key methods:
- `render(np)` — ignores an empty-title `UNKNOWN`/`TRANSITIONING` result (failed query or track change); otherwise if `np != _last` calls `drawScreen()` (full repaint); otherwise only refreshes status bar and progress bar independently. Diff-based to avoid flicker.
- `drawScreen(np)` — measures title line count first, computes block height, centres vertically, paints all three text fields, then forces status bar + progress repaint.
- `drawProgressBar(np)` — skips redraw if `fillW == _lastFillW` (pixel-level diff).
- `drawStatusBar()` — skips redraw unless clock minute or battery % changed (5 % hysteresis). Draws the state glyph via `drawStateIcon()`.
- `drawWrapped(text, x, cursorY, maxWidth, maxLines, font)` — **UTF-8 aware**: advances by character boundary (`nextCharBoundary`), measures with `textWidth()`, breaks at spaces, ellipsis-truncates the last line with a real `…`.
- `showStatus(msg)` — full-screen status (WiFi connecting, error). Resets all diff state.
- `invalidate()` — resets diff state so next `render()` forces a full repaint (called after display wake).

### Glue — `src/main.cpp`

`setup()`: `M5.begin()` (IMU/mic/spk disabled), `M5.Power.setExtOutput(false)` (5 V boost rail off — no Grove/5 V peripheral), `ui.begin()`, WiFi connect, NTP sync, initial Sonos query. CPU set to 80 MHz after WiFi connects (setting it before made connects ~1 s slower). Connect time is logged. BSSID/channel caching and early retry were both tried and measured no faster; slow connects are a ~4 s first-auth timeout (disconnect reason 2).

`loop()`:
1. `M5.update()` — required by M5Unified every loop for button debounce.
2. If display is asleep: `esp_light_sleep_start()` until button press or deep-sleep deadline; wakes → `wakeDisplay()`.
3. Stage 2 (90 s total idle): `enterDeepSleep()` — LCD rail off (PM1 GPIO2), IMU suspended, backlight pin held low, ext1 wake on Button A/B (GPIO 11/12) → reboot into `setup()`. After 2 h asleep a timer wake calls `M5.Power.powerOff()` — PM1 cuts all rails; wake via **side power button** → cold boot.
4. Stage 1 (30 s idle): `enterDisplaySleep()` — display off. Front Button A/B still wake the device here. ESP-IDF does not maintain WiFi in light sleep, so a longer nap may need a reconnect; only boot shows the `WiFi...` screen.
5. Button A → `sonos.toggle()` + immediate display refresh.
6. Button B → `sonos.next()` + 300 ms delay + display refresh.
7. Every 3 s → `sonos.getNowPlaying()` + `ui.render()`.
8. WiFi watchdog — retries every 10 s if connection drops.

Power optimisations: 80 MHz CPU, `WIFI_PS_MAX_MODEM` (radio wakes only at DTIM beacons), 11 dBm TX, brightness 40, IMU/mic/spk off, 5 V boost rail disabled, staged sleep (display off + light sleep → deep sleep → PM1 power-off).

### Battery drain logger — `src/batlog.h` / `src/batlog.cpp`

NVS-persisted circular buffer (48 entries, 580 B) that survives full PM1 power-off.
Records `(epoch, mV, mA, %, event, charging)` at: `BOOT`, `DISPLAY_SLEEP`, `DEEP_SLEEP`,
`POWER_OFF`, `WAKE`. Printed to serial on every boot and on demand (any key over serial; `c` also
clears). Hold BtnB at boot to clear history. Analyze only non-`CHG` rows — while USB is
connected the device runs off USB 5 V and drain numbers are meaningless.

### Config — `src/config.h` (gitignored)

Holds `WIFI_SSID`, `WIFI_PASSWORD`, `SONOS_IP`, `SONOS_PORT`, and optionally a static IP (`WIFI_STATIC_IP`/`GATEWAY`/`SUBNET`/`DNS`). Template is `src/config.example.h`.

## Key constraints

- **Board ID:** `platformio.ini` targets `esp32-s3-devkitc-1` with M5 S3 flags. If the board is a different variant, update the board ID (code is unaffected). M5Unified logs the detected model on serial at boot.
- **No XML library:** all parsing uses `between()` string helpers. Keep it that way — flash footprint matters.
- **`SONOS_IP` must be the group coordinator.** If grouped speakers show wrong metadata, this is the cause.
- **`operator==` excludes progress fields** by design. Do not add `elapsedSec`/`durationSec` to the comparison — it would cause a full screen repaint every poll cycle.
- **Language server warnings** (`Arduino.h` not found, `String` unknown, etc.) are from the host clang LSP and are not real — PlatformIO's ESP32 toolchain resolves them.
