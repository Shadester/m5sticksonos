# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Commands

Native ESP-IDF v5.5 (`idf.py`), not PlatformIO. Activate the environment first; on this machine the IDF Python env is built on **Python 3.13** (the system `python3` is newer and has no IDF env), so put that interpreter first on `PATH`:

```bash
export PATH=$HOME/.local/share/uv/python/cpython-3.13.5-macos-aarch64-none/bin:$PATH
. ~/esp/esp-idf-v5.5.4/export.sh
idf.py build
idf.py -p /dev/cu.usbmodem1101 flash
```

- Serial monitor needs a TTY (`idf.py monitor`); from a script, read the port with pyserial and open it with `dtr=False, rts=False` so opening does not reset the chip.
- Resetting from a script: `python -m esptool --chip esp32s3 -p <port> --after hard_reset read_mac` with the **IDF** Python (`~/.espressif/python_env/idf5.5_py3.13_env/bin/python`). Do not hammer DTR/RTS by hand in a loop; it can leave the chip unresponsive until the USB cable is replugged.
- In deep sleep or power-off the USB port disappears; flashing then needs a button press (wakes it) and a retry loop.
- Host check for parsing: `c++ -std=c++17 -Imain test/didl_test.cpp main/didl.cpp -o /tmp/didl_test && /tmp/didl_test`.
- Config: `sdkconfig.secrets` (gitignored, template `sdkconfig.secrets.example`) is merged into `sdkconfig` only when `sdkconfig` is generated: `rm -f sdkconfig && idf.py reconfigure` after editing it or `sdkconfig.defaults`.

## Architecture

Single-purpose ESP32-S3 firmware: M5StickS3 as a Sonos remote. One application task blocks on a FreeRTOS event queue (`main/main.cpp`); GPIO ISRs, `esp_timer` timers and WiFi events post `Ev` values to it. While the screen is off the queue is empty, so automatic light sleep (`esp_pm`) runs and WiFi stays associated.

### Event loop and power states — `main/main.cpp`

`app_main()`: clears RTC/hold state left by deep sleep, NVS init, `setenv TZ`, `M5.begin()` (IMU/mic/spk disabled, 5 V boost rail off), `powerDownAudioCodec()` (ES8311 at I2C 0x18: checks chip id 0x83, then the reference suspend sequence; it keeps that state through light and deep sleep; PA/amp is already off via PM1 GPIO3), BatLog, UI, buttons, timers, `wifi::start()`, SNTP, first Sonos query, then `esp_pm_configure()` and `eventLoop()`.

Events: `BtnA`, `BtnB`, `Poll` (3 s, screen on only), `Tick` (30 s status bar), `DisplaySleep`, `DeepSleep`, `WifiUp`, `WifiDown`, `DumpLog`, `ClearLog`.

Power states on battery (idle counts from the last press; Sonos polling does not reset it):
- **Awake (0-60 s):** screen on, Sonos polled every 3 s. An `ESP_PM_NO_LIGHT_SLEEP` lock is held (backlight PWM and LCD SPI need it).
- **Screen off (60-120 s):** `enterScreenOff()` stops polling, closes the HTTP socket, releases the lock. The CPU light-sleeps automatically; WiFi stays connected. Buttons wake it (`gpio_wakeup_enable`, level-low). The wake press only wakes; it does not play/pause.
- **Deep sleep (120 s - 1 h):** `enterDeepSleep()` stops WiFi, cuts the LCD rail (PM1 GPIO2, reg 0x11 bit 2), suspends the IMU (BMI270 0x68), holds backlight GPIO38 low, arms ext1 wake on GPIO11/12 and a 1 h timer. Wake from a button is a reboot.
- **Power-off:** a timer wake calls `M5.Power.powerOff()` (PM1 cuts all rails). Only the side power button wakes it.
- **On USB** (`getVBUSVoltage() > 2000`, not `isCharging()`): the lock stays held (USB-Serial-JTAG dies in light sleep) and `DeepSleep` re-arms every 10 s instead of sleeping. A task answers serial keys (any key dumps the BatLog, `c` clears it) and re-dumps every 15 s.

Buttons use a level-triggered GPIO interrupt (so the same pin is the light-sleep wake source). The ISR disables itself and posts; a timer re-arms it after release (debounce). `M5.update()` is not used. IDF isolates every GPIO in light sleep (input off, no pull), so `initButtons()` sets `gpio_sleep_set_direction(INPUT)` + `gpio_sleep_set_pull_mode(PULLUP_ONLY)` on both pins: without that a press cannot wake the chip. The ISR also stamps `s_lastPressUs`; the `DisplaySleep` handler re-arms instead of sleeping if a press is newer than 60 s (a press queued behind the timer event would otherwise only wake the screen).

CPU: 240 MHz until WiFi is up (80 MHz measured ~1 s slower to connect), then `esp_pm_configure` with min = max = 80 MHz (no DFS: LCD SPI and backlight PWM use the APB clock) and light sleep on.

### WiFi — `main/wifi.h / .cpp`

Station with its own reconnect (immediate retry, then 0.5 s doubling to 30 s). Power save is **off while the screen is on** and `WIFI_PS_MAX_MODEM` (listen interval 10) only while it is off (`wifi::setPowerSave`): with modem sleep every speaker reply waited ~1 s for the radio to wake, so polls took 1.3-7 s and button presses queued behind them. 11 dBm (20 dBm measured no better). Static IP is optional (menuconfig). **WPA3-SAE is compiled out** (`CONFIG_ESP_WIFI_ENABLE_WPA3_SAE=n`): with the router's WPA3 transition mode the first auth attempt often stalled ~4 s (disconnect reason 2); WPA2 connects in ~1.2 s. `esp_wifi_set_storage(RAM)`: no credential writes to flash.

### Sonos SOAP client — `main/sonos.h / .cpp`, `main/didl.h / .cpp`

Keep-alive `esp_http_client` (3 s timeout) POST to `http://<SONOS_IP>:1400/MediaRenderer/AVTransport/Control`, retried once (an idle socket may have been closed). Response capped at 8 KB. Call from one task only.

- `play()` / `pause()` / `next()` / `toggle()` (queries state first).
- `getNowPlaying()` calls `GetPositionInfo` + `GetTransportInfo`.
- Parsing lives in `didl.cpp` (pure C++, host-tested): `<RelTime>` / `<TrackDuration>` (-1 for streams), `<TrackMetaData>` DIDL-Lite blob (unescaped at two levels), fallback to `<r:streamContent>` ("Artist - Title") for radio.
- `didl::unescape` decodes named and numeric references. **Order matters:** `&amp;` last so each call strips exactly one level.
- No XML library; `between()` string helpers. Keep it that way.

`NowPlaying` (`main/nowplaying.h`): `operator==` compares title/artist/album/state only. **Progress fields are excluded on purpose**; adding them would repaint the whole screen every poll.

### UI renderer — `main/ui.h / .cpp`

Drives `M5.Display` (M5GFX). Landscape 240 x 135 (`setRotation(1)`). Status bar (18 px: state glyph, clock, battery), separator, text block (title DejaVu24 up to 2 lines, artist DejaVu18, album DejaVu12) centred above a 5 px progress bar (hidden for streams). **DejaVu is ASCII-only** (other characters draw as boxes): a line with any non-ASCII character switches to `efontJA_24/16/12` (`fontFor()`), and the truncation ellipsis is `...` for ASCII lines, `…` otherwise. The efont data makes the app ~2.5 MB, so `partitions.csv` gives the app 4 MB.

- `render(np)`: ignores an empty-title `UNKNOWN`/`TRANSITIONING` result (failed query or track change) so the screen never shows `(no title)` for that; full `drawScreen()` only if `np != _last`, else just status and progress bars.
- Battery (`readBatteryPercent()`): there is no fuel gauge, only the cell voltage, so the percentage is an estimate: 3.30 V = 0 %, 4.10 V = 100 % (fitted to this unit; the charger stops near 4.10 V), +30 mV allowance for the awake load on battery, -40 mV for the charger lift while charging, smoothed (EMA). Display: `NN%` on battery, `+NN%` while charging, `FULL` when plugged in and the charger is done. Raw voltage on USB read 5-7 points high, which is why the old number jumped when unplugged.
- `drawWrapped()` is UTF-8 aware (never splits a multibyte character, real `…` ellipsis).
- `showStatus(msg)` full-screen message (boot `WiFi...`, `No WiFi`); `invalidate()` forces the next full repaint (after screen wake).
- The clock uses `time()`; valid once SNTP set it (the RTC keeps it across deep sleep).

### Battery drain logger — `main/batlog.h / .cpp`

NVS blob (namespace `batlog`, key `store`, 48-entry ring) that survives deep sleep and power-off. Records `(epoch, mV, %, event, charging)` at `BOOT`, `DISPLAY_SLEEP`, `DEEP_SLEEP`, `POWER_OFF`, `WAKE`, plus `BAD_RESET` (panic / watchdog / brownout; the dump prints the reset reason) written at the start of boot: the only way to see a crash that happens on battery. The NVS partition keeps its Arduino-era offset, so old history survives. Hold Button B at boot to clear it (not after a deep-sleep wake). Analyze only non-`CHG` rows; on USB the device runs off 5 V.

### Config — `main/Kconfig.projbuild`

`SONOS_WIFI_SSID`, `SONOS_WIFI_PASSWORD`, `SONOS_SPEAKER_IP`, `SONOS_SPEAKER_PORT`, `SONOS_TIMEZONE`, optional static IP. Credentials go in `sdkconfig.secrets` (gitignored).

## Key constraints

- **`SONOS_SPEAKER_IP` must be the group coordinator.** If grouped speakers show wrong metadata, this is the cause.
- **`NowPlaying::operator==` excludes progress fields** by design.
- **Do not enable DFS** (min CPU below max) without checking the display: LCD SPI and backlight PWM come from the APB clock and M5GFX does not take PM locks.
- **Do not make serial output blocking** for a missing host: the console is USB-Serial-JTAG with no driver installed; keep it that way so writes drop instead of blocking on battery.
- **Language server warnings** (`esp_*.h` not found, etc.) from a host clang LSP are not real; the Xtensa toolchain resolves them.
