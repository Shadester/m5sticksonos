#include <M5Unified.h>
#include <WiFi.h>
#include <esp_sleep.h>
#include "driver/gpio.h"
#include "config.h"
#include "sonos.h"
#include "ui.h"

// ---------------------------------------------------------------------------
// Timing
// ---------------------------------------------------------------------------
static const unsigned long POLL_INTERVAL_MS   = 3000;  // Sonos poll
static const unsigned long STATUS_INTERVAL_MS = 30000; // status bar (clock/battery)
static const unsigned long WIFI_RETRY_MS      = 10000;
static const unsigned long WIFI_TIMEOUT_MS    = 15000;

static unsigned long lastPollAt    = 0;
static unsigned long lastStatusAt  = 0;
static unsigned long lastWifiRetry = 0;

// ---------------------------------------------------------------------------
// Power / sleep
// ---------------------------------------------------------------------------
static const unsigned long DISPLAY_SLEEP_MS = 10UL * 60 * 1000;      // 10 min
static const unsigned long DEEP_SLEEP_MS    = 2UL * 60 * 60 * 1000; // 2 h

static const uint8_t    NORMAL_BRIGHTNESS = 200;
static const gpio_num_t BTN_A_GPIO        = GPIO_NUM_11; // Button A (active-low)
static const gpio_num_t HOLD_GPIO         = GPIO_NUM_4;  // board HOLD pin

static unsigned long lastActivityAt = 0;
static bool          displayAsleep  = false;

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
// Sleep / wake helpers
// ---------------------------------------------------------------------------

static void markActivity()
{
    lastActivityAt = millis();
}

static void enterDisplaySleep()
{
    Serial.println("[Sleep] Display sleep");
    M5.Display.sleep();
    M5.Display.setBrightness(0);
    displayAsleep = true;
}

static void wakeDisplay()
{
    Serial.println("[Sleep] Wake display");
    M5.Display.setBrightness(NORMAL_BRIGHTNESS);
    M5.Display.wakeup();
    displayAsleep = false;
    // Force a full repaint — the display frame buffer is stale after sleep.
    ui.invalidate();
    if (ensureWiFi()) {
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
    } else {
        ui.showStatus("No WiFi");
    }
    lastPollAt = millis();
}

static void enterDeepSleep()
{
    Serial.println("[Sleep] Deep sleep — press front button to wake");
    M5.Display.sleep();
    M5.Display.setBrightness(0);

    // Keep the HOLD pin high so the board doesn't cut its own power rail.
    pinMode(HOLD_GPIO, OUTPUT);
    digitalWrite(HOLD_GPIO, HIGH);
    gpio_hold_en(HOLD_GPIO);
    gpio_deep_sleep_hold_en();

    // Wake when Button A is pressed (active-low → trigger on level 0).
    esp_sleep_enable_ext0_wakeup(BTN_A_GPIO, 0);

    esp_deep_sleep_start(); // does not return; setup() runs on wake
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

    if (WiFi.status() == WL_CONNECTED) {
        // Sync time from NTP — America/Los_Angeles (PST/PDT)
        configTime(0, 0, "pool.ntp.org");
        setenv("TZ", "PST8PDT,M3.2.0,M11.1.0", 1);
        tzset();

        ui.showStatus("Connecting...");
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
    } else {
        ui.showStatus("No WiFi");
    }

    lastPollAt   = millis();
    lastStatusAt = millis();
    markActivity();
}

// ---------------------------------------------------------------------------
// Loop
// ---------------------------------------------------------------------------
void loop()
{
    M5.update();

    unsigned long idle = millis() - lastActivityAt;

    // --- Stage 2: deep sleep after 2 h of inactivity ---
    if (idle >= DEEP_SLEEP_MS) {
        enterDeepSleep();
        return; // unreachable, but keeps the compiler happy
    }

    // --- Wake from display sleep on any button press (press is consumed) ---
    if (displayAsleep) {
        if (M5.BtnA.wasPressed() || M5.BtnB.wasPressed()) {
            wakeDisplay();
            markActivity();
        }
        return; // don't poll or act while screen is off
    }

    // --- Button A (front M5-logo button): play / pause toggle ---
    if (M5.BtnA.wasPressed()) {
        Serial.println("[Btn] A pressed → toggle");
        sonos.toggle();
        // Refresh display immediately after toggling
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
        lastPollAt = millis(); // reset poll timer
        markActivity();
    }

    // --- Button B (side/top edge button): next track ---
    if (M5.BtnB.wasPressed()) {
        Serial.println("[Btn] B pressed → next");
        sonos.next();
        delay(300); // brief wait for the speaker to update its state
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
        lastPollAt = millis();
        markActivity();
    }

    // --- Stage 1: display sleep after 10 min of inactivity ---
    if (idle >= DISPLAY_SLEEP_MS) {
        enterDisplaySleep();
        return;
    }

    // --- Status bar tick (clock + battery, ~30 s) ---
    if (millis() - lastStatusAt >= STATUS_INTERVAL_MS) {
        lastStatusAt = millis();
        ui.drawStatusBar();
    }

    // --- Periodic Sonos poll ---
    if (millis() - lastPollAt >= POLL_INTERVAL_MS) {
        lastPollAt = millis();
        if (ensureWiFi()) {
            NowPlaying np = sonos.getNowPlaying();
            ui.render(np);
        } else {
            ui.showStatus("No WiFi");
        }
    }
}
