#include <M5Unified.h>
#include <WiFi.h>
#include "config.h"
#include "sonos.h"
#include "ui.h"

// ---------------------------------------------------------------------------
// Timing
// ---------------------------------------------------------------------------
static const unsigned long POLL_INTERVAL_MS   = 3000;  // query Sonos every 3 s
static const unsigned long WIFI_RETRY_MS      = 10000; // reconnect attempt interval
static const unsigned long WIFI_TIMEOUT_MS    = 15000; // give up after 15 s per attempt

static unsigned long lastPollAt     = 0;
static unsigned long lastWifiRetry  = 0;

// ---------------------------------------------------------------------------
// Global objects
// ---------------------------------------------------------------------------
SonosClient sonos(SONOS_IP, SONOS_PORT);
SonosUI     ui;

// ---------------------------------------------------------------------------
// WiFi helpers
// ---------------------------------------------------------------------------

static bool connectWiFi()
{
    Serial.println("[WiFi] Connecting…");
    ui.showStatus("WiFi…");

    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED) {
        if (millis() - start > WIFI_TIMEOUT_MS) {
            Serial.println("[WiFi] Timed out");
            return false;
        }
        delay(200);
    }
    Serial.printf("[WiFi] Connected, IP: %s\n", WiFi.localIP().toString().c_str());
    return true;
}

static bool ensureWiFi()
{
    if (WiFi.status() == WL_CONNECTED) return true;
    if (millis() - lastWifiRetry < WIFI_RETRY_MS) return false;
    lastWifiRetry = millis();
    return connectWiFi();
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------
void setup()
{
    auto cfg = M5.config();
    M5.begin(cfg);

    // M5Unified logs the detected device name on Serial at boot
    Serial.begin(115200);
    Serial.println("[Boot] M5 Sonos Remote starting");

    ui.begin();

    connectWiFi();

    // Initial Sonos query
    if (WiFi.status() == WL_CONNECTED) {
        ui.showStatus("Connecting...");
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
    } else {
        ui.showStatus("No WiFi");
    }

    lastPollAt = millis();
}

// ---------------------------------------------------------------------------
// Loop
// ---------------------------------------------------------------------------
void loop()
{
    M5.update();

    // --- Button A (front M5-logo button): play / pause toggle ---
    if (M5.BtnA.wasPressed()) {
        Serial.println("[Btn] A pressed → toggle");
        sonos.toggle();
        // Refresh display immediately after toggling
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
        lastPollAt = millis(); // reset poll timer
    }

    // --- Button B (side/top edge button): next track ---
    if (M5.BtnB.wasPressed()) {
        Serial.println("[Btn] B pressed → next");
        sonos.next();
        delay(300); // brief wait for the speaker to update its state
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
        lastPollAt = millis();
    }

    // --- Periodic poll ---
    if (millis() - lastPollAt >= POLL_INTERVAL_MS) {
        lastPollAt = millis();
        if (ensureWiFi()) {
            NowPlaying np = sonos.getNowPlaying();
            ui.render(np); // no-op if nothing changed
        } else {
            ui.showStatus("No WiFi");
        }
    }
}
