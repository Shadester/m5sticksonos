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
static const unsigned long POLL_INTERVAL_MS   = 3000;
static const unsigned long STATUS_INTERVAL_MS = 30000;
static const unsigned long WIFI_RETRY_MS      = 10000;
static const unsigned long WIFI_TIMEOUT_MS    = 15000;

static unsigned long lastPollAt    = 0;
static unsigned long lastStatusAt  = 0;
static unsigned long lastWifiRetry = 0;

// ---------------------------------------------------------------------------
// Power / sleep
// ---------------------------------------------------------------------------
// Stage 1 (15 s): screen off + CPU light sleep, WiFi associated.
//   Button press wakes instantly; no reconnect needed.
// Stage 2 (30 s): deep sleep, everything off.
//   Button A reboots the device (~3–5 s WiFi reconnect on first press).
static const unsigned long DISPLAY_SLEEP_MS = 15UL * 1000;  // 15 s
static const unsigned long DEEP_SLEEP_MS    = 30UL * 1000;  // 30 s

static const uint8_t    NORMAL_BRIGHTNESS = 40;  // dimmer = less current
static const gpio_num_t BTN_A_GPIO        = GPIO_NUM_11; // active-low
static const gpio_num_t BTN_B_GPIO        = GPIO_NUM_12; // active-low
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
    ui.showStatus("WiFi...");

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
    WiFi.setSleep(WIFI_PS_MAX_MODEM);       // radio wakes only at DTIM beacons
    WiFi.setTxPower(WIFI_POWER_11dBm);      // ~11 dBm; speaker/router is nearby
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

    pinMode(HOLD_GPIO, OUTPUT);
    digitalWrite(HOLD_GPIO, HIGH);
    gpio_hold_en(HOLD_GPIO);
    gpio_deep_sleep_hold_en();

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_enable_ext0_wakeup(BTN_A_GPIO, 0); // active-low → wake on level 0

    esp_deep_sleep_start();
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------
void setup()
{
    auto cfg = M5.config();
    cfg.internal_imu = false;   // unused — stops continuous IMU sampling current
    cfg.internal_mic = false;   // unused
    cfg.internal_spk = false;   // unused — avoids powering the amp rail
    M5.begin(cfg);

    Serial.begin(115200);
    Serial.println("[Boot] M5 Sonos Remote starting");

    ui.begin();

    connectWiFi();

    // 80 MHz is the documented WiFi minimum; roughly halves CPU current vs 240 MHz.
    setCpuFrequencyMhz(80);

    if (WiFi.status() == WL_CONNECTED) {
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

    // --- Stage 2: deep sleep after DEEP_SLEEP_MS total inactivity ---
    if (idle >= DEEP_SLEEP_MS) {
        enterDeepSleep();
        return;
    }

    // --- Stage 1: light sleep with WiFi associated ---
    if (displayAsleep) {
        // Button check runs first — always works regardless of sleep state.
        if (M5.BtnA.wasPressed() || M5.BtnB.wasPressed()) {
            wakeDisplay();
            markActivity();
            return;
        }

        gpio_set_pull_mode(BTN_A_GPIO, GPIO_PULLUP_ONLY);
        gpio_set_pull_mode(BTN_B_GPIO, GPIO_PULLUP_ONLY);
        gpio_wakeup_enable(BTN_A_GPIO, GPIO_INTR_LOW_LEVEL);
        gpio_wakeup_enable(BTN_B_GPIO, GPIO_INTR_LOW_LEVEL);
        esp_sleep_enable_gpio_wakeup();
        // Sleep until the deep-sleep deadline (or a button press wakes us early).
        idle = millis() - lastActivityAt;
        uint64_t remainUs = (DEEP_SLEEP_MS > idle)
                            ? (uint64_t)(DEEP_SLEEP_MS - idle) * 1000ULL
                            : 1000ULL;
        if (remainUs < 500000ULL) remainUs = 500000ULL; // 500 ms floor
        esp_sleep_enable_timer_wakeup(remainUs);
        esp_light_sleep_start(); // returns here on wake

        M5.update();
        idle = millis() - lastActivityAt;
        if (idle >= DEEP_SLEEP_MS) { enterDeepSleep(); return; }

        if (M5.BtnA.isPressed() || M5.BtnA.wasPressed() ||
            M5.BtnB.isPressed() || M5.BtnB.wasPressed()) {
            wakeDisplay();
            markActivity();
        }
        return;
    }

    // --- Button A: play / pause toggle ---
    if (M5.BtnA.wasPressed()) {
        Serial.println("[Btn] A pressed → toggle");
        sonos.toggle();
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
        lastPollAt = millis();
        markActivity();
    }

    // --- Button B: next track ---
    if (M5.BtnB.wasPressed()) {
        Serial.println("[Btn] B pressed → next");
        sonos.next();
        delay(300);
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
        lastPollAt = millis();
        markActivity();
    }

    // --- Stage 1 trigger: display sleep after DISPLAY_SLEEP_MS idle ---
    if (idle >= DISPLAY_SLEEP_MS) {
        enterDisplaySleep();
        return;
    }

    // --- Status bar tick ---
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

    delay(20);
}
