# M5Stick Sonos Remote

Turns an M5Stick into a Sonos wall/desk remote. Shows the currently-playing track and artist; toggles play/pause on the front button; skips tracks on the side button.

Communicates directly with the Sonos speaker over the LAN using the UPnP/SOAP API (port 1400) — no cloud, no Sonos account.

## Hardware

Any M5StickC-family device. Started with `m5stick-c-plus2` as the PlatformIO board ID — confirm the correct board on first flash (see below).

| Button | Action |
|---|---|
| Front (M5 logo) | Play / Pause toggle |
| Side / top edge | Next track |

## Prerequisites

- [PlatformIO](https://platformio.org/) — install the CLI (`pip install platformio`) or the VS Code extension.
- The device connected via USB-C.

## Config

Copy `src/config.example.h` to `src/config.h` (gitignored) and fill in your values:

```c
#define WIFI_SSID     "YourSSID"
#define WIFI_PASSWORD "YourPassword"
#define SONOS_IP      "192.168.1.x"   // see below
#define SONOS_PORT    1400
```

**Finding your speaker's IP:** open the Sonos app → Settings → System → [room name] → About. Or check your router's DHCP leases. It's worth reserving a static lease for the speaker so the IP stays stable.

## Build & Flash

```bash
# Compile only
pio run

# Compile and flash (device must be connected)
pio run -t upload

# Open serial monitor (115200 baud) — shows WiFi status, SOAP calls, errors
pio device monitor

# Compile, flash, and monitor in one shot
pio run -t upload && pio device monitor
```

On first boot, watch serial for the line `[Boot] M5 Sonos Remote starting` and the M5Unified auto-detected model name. If the reported model does not match `m5stick-c-plus2`, update the `board` field in `platformio.ini`.

## Pre-flash sanity check

Confirm the Sonos endpoint is reachable before flashing. From any computer on the same LAN:

```bash
curl -s -X POST http://192.168.1.50:1400/MediaRenderer/AVTransport/Control \
  -H 'Content-Type: text/xml; charset="utf-8"' \
  -H 'SOAPACTION: "urn:schemas-upnp-org:service:AVTransport:1#GetTransportInfo"' \
  -d '<?xml version="1.0" encoding="utf-8"?>
<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" s:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/">
  <s:Body><u:GetTransportInfo xmlns:u="urn:schemas-upnp-org:service:AVTransport:1"><InstanceID>0</InstanceID></u:GetTransportInfo></s:Body>
</s:Envelope>'
```

A valid response contains `<CurrentTransportState>PLAYING</CurrentTransportState>` (or `PAUSED_PLAYBACK`, `STOPPED`).

## Group coordinator note

If the kitchen speaker is grouped with others, you must point `SONOS_IP` at the **group coordinator** — the one speaker that actually controls playback for the group. The coordinator is usually the speaker you added other speakers to. If metadata shows blank or the wrong track, this is likely why; open the Sonos app, disband and re-create the group, and check which unit becomes the coordinator.
