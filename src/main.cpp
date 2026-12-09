#include <M5Unified.h>
#include <WiFi.h>
#include <esp_sleep.h>
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "config.h"
#include "sonos.h"
#include "ui.h"
#include "batlog.h"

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
// Stage 1 (30 s): screen off + CPU light sleep. Button A/B wakes instantly.
//   ESP-IDF does not maintain WiFi in light sleep: short naps usually keep the
//   association, longer ones need a (silent) reconnect.
// Stage 2 (90 s): ESP32 deep sleep. Button A/B wakes → reboot + WiFi reconnect.
// Stage 3 (2 h in deep sleep): PM1 hardware power-off (all rails cut, microamp standby).
//   Wake via the side power button → cold boot.
static const unsigned long DISPLAY_SLEEP_MS = 30UL * 1000;  // 30 s
static const unsigned long DEEP_SLEEP_MS    = 90UL * 1000;  // 90 s
static const uint64_t      STANDBY_MAX_US   = 2ULL * 60 * 60 * 1000000; // 2 h
static const unsigned long CHARGER_DUMP_MS   = 15UL * 1000;  // re-dump log every 15 s while on USB

static const uint8_t    NORMAL_BRIGHTNESS = 40;  // dimmer = less current
static const gpio_num_t BTN_A_GPIO        = GPIO_NUM_11; // active-low
static const gpio_num_t BTN_B_GPIO        = GPIO_NUM_12; // active-low

static unsigned long lastActivityAt  = 0;
static bool          displayAsleep   = false;
static unsigned long lastChargerDumpAt = 0;

// True whenever USB/5V is present — including "charge complete" state.
// isCharging() reads PM1 GPIO G0 (low=charging, high=not), so it returns is_discharging
// once the cell is full even while USB is connected.  We therefore read the VBUS voltage
// directly via PM1 registers 0x24/0x25 (VIN_L/VIN_H): ~5000 mV on USB, 0 when unplugged.
static bool onExternalPower()
{
    return M5.Power.getVBUSVoltage() > 2000;
}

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
    WiFi.persistent(false); // don't rewrite credentials to flash every boot
    WiFi.mode(WIFI_STA);
#ifdef WIFI_STATIC_IP
    IPAddress ip, gateway, subnet, dns;
    ip.fromString(WIFI_STATIC_IP);
    gateway.fromString(WIFI_GATEWAY);
    subnet.fromString(WIFI_SUBNET);
    dns.fromString(WIFI_DNS);
    WiFi.config(ip, gateway, subnet, dns); // skips DHCP
#endif
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED) {
        if (millis() - start > WIFI_TIMEOUT_MS) {
            Serial.println("[WiFi] Timed out");
            return false;
        }
        delay(20);
    }
    Serial.printf("[WiFi] Connected in %lu ms, IP: %s\n", millis() - start,
                  WiFi.localIP().toString().c_str());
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
    BatLog::record(BatLog::DISPLAY_SLEEP);
    Serial.println("[Sleep] Display sleep");
    M5.Display.sleep();
    M5.Display.setBrightness(0);
    displayAsleep = true;
}

static void wakeDisplay()
{
    BatLog::record(BatLog::WAKE);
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

static void enterPowerOff()
{
    BatLog::record(BatLog::POWER_OFF);
    Serial.println("[Sleep] PM1 power off — press side button to wake");
    Serial.flush();
    M5.Power.powerOff(); // PM1 cuts all rails; wake = side power button → cold boot
}

static void enterDeepSleep()
{
    BatLog::record(BatLog::DEEP_SLEEP);
    Serial.println("[Sleep] Deep sleep — press A or B to wake");
    Serial.flush();
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);

    // A held button would wake it again immediately.
    do { delay(20); M5.update(); } while (M5.BtnA.isPressed() || M5.BtnB.isPressed());

    // LCD rail off (M5PM1 0x6E, output register 0x11, GPIO2). Stays powered in deep
    // sleep otherwise; M5GFX switches it back on at the next boot.
    M5.In_I2C.bitOff(0x6E, 0x11, 1 << 2, 100000);

    // IMU (BMI270, 0x68) is unused and leaks ~1 mA in sleep unless suspended.
    M5.In_I2C.writeRegister8(0x68, 0x7D, 0x00, 400000); // PWR_CTRL: sensors off
    M5.In_I2C.writeRegister8(0x68, 0x7C, 0x03, 400000); // PWR_CONF: power save

    // Backlight (GPIO38, LEDC) must not float high while asleep.
    gpio_hold_en(GPIO_NUM_38);
    gpio_deep_sleep_hold_en();

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL); // drop light-sleep sources
    for (gpio_num_t pin : {BTN_A_GPIO, BTN_B_GPIO}) {
        rtc_gpio_pullup_en(pin);
        rtc_gpio_pulldown_dis(pin);
    }
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON); // keeps pull-ups
    esp_sleep_enable_ext1_wakeup((1ULL << BTN_A_GPIO) | (1ULL << BTN_B_GPIO),
                                 ESP_EXT1_WAKEUP_ANY_LOW);
    esp_sleep_enable_timer_wakeup(STANDBY_MAX_US);
    esp_deep_sleep_start(); // never returns; wake = reboot into setup()
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------
void setup()
{
    const esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();
    rtc_gpio_deinit(BTN_A_GPIO); // hand the pins back from the RTC after deep sleep
    rtc_gpio_deinit(BTN_B_GPIO);
    gpio_deep_sleep_hold_dis(); // release the backlight pin held through deep sleep
    gpio_hold_dis(GPIO_NUM_38);

    auto cfg = M5.config();
    cfg.internal_imu = false;   // unused — stops continuous IMU sampling current
    cfg.internal_mic = false;   // unused
    cfg.internal_spk = false;   // unused — avoids powering the amp rail
    M5.begin(cfg);
    M5.Power.setExtOutput(false); // no Grove/5V peripheral: disable 5V boost rail

    Serial.begin(115200);
    Serial.println("[Boot] M5 Sonos Remote starting");

    BatLog::begin();
    // The 2 h standby timer expired: nobody is using it, cut all rails.
    if (wakeCause == ESP_SLEEP_WAKEUP_TIMER && !onExternalPower()) enterPowerOff();

    M5.update(); // sample buttons right at boot
    // Not after a deep-sleep wake: there BtnB is the wake press.
    if (wakeCause != ESP_SLEEP_WAKEUP_EXT1 && M5.BtnB.isPressed()) {
        BatLog::clear();
        Serial.println("[BatLog] Cleared (BtnB held at boot)");
    }
    BatLog::dump();

    ui.begin();

    ui.showStatus("WiFi..."); // boot only: later reconnects keep the last track up
    connectWiFi();

    // 80 MHz is the documented WiFi minimum; roughly halves CPU current vs 240 MHz.
    // After connect: at 80 MHz the connect itself measured ~1 s slower (radio on longer).
    setCpuFrequencyMhz(80);

    if (WiFi.status() == WL_CONNECTED) {
        configTime(0, 0, "pool.ntp.org");
        setenv("TZ", "PST8PDT,M3.2.0,M11.1.0", 1);
        tzset();

        ui.showStatus("Connecting...");
        NowPlaying np = sonos.getNowPlaying(); // ~500 ms — NTP usually resolves by now
        ui.render(np);

        // Top up NTP wait if not done yet (usually costs 0 extra ms)
        unsigned long ntpWait = millis();
        while (time(nullptr) < 1000000000UL && millis() - ntpWait < 2000) delay(50);
    } else {
        ui.showStatus("No WiFi");
    }

    BatLog::record(BatLog::BOOT); // epoch is valid when NTP succeeded; 0 otherwise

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

    // On-demand battery log: any byte over serial re-prints; 'c' also clears.
    if (Serial.available()) {
        char c = (char)Serial.read();
        if (c == 'c' || c == 'C') {
            BatLog::clear();
            Serial.println("[BatLog] Cleared.");
        }
        BatLog::dump();
        lastChargerDumpAt = millis(); // reset timer so we don't double-print
    }

    // While on USB: re-print the log every CHARGER_DUMP_MS so a monitor
    // catches it shortly after connecting (no keystroke needed, no timing race).
    if (onExternalPower() && millis() - lastChargerDumpAt >= CHARGER_DUMP_MS) {
        BatLog::dump();
        lastChargerDumpAt = millis();
    }

    unsigned long idle = millis() - lastActivityAt;

    // --- Stage 2: deep sleep (skipped while on external power) ---
    if (!onExternalPower() && idle >= DEEP_SLEEP_MS) {
        enterDeepSleep();
    }

    // --- Stage 1: display off ---
    if (displayAsleep) {
        // Button check runs first — always works regardless of sleep state.
        if (M5.BtnA.wasPressed() || M5.BtnB.wasPressed()) {
            wakeDisplay();
            markActivity();
            return;
        }

        if (onExternalPower()) {
            // On USB: CPU stays awake so the serial port stays live.
            // The periodic dump at the top of loop() handles log output.
            delay(50);
            return;
        }

        // On battery: light-sleep until the deep-sleep deadline or a button press.
        gpio_set_pull_mode(BTN_A_GPIO, GPIO_PULLUP_ONLY);
        gpio_set_pull_mode(BTN_B_GPIO, GPIO_PULLUP_ONLY);
        gpio_wakeup_enable(BTN_A_GPIO, GPIO_INTR_LOW_LEVEL);
        gpio_wakeup_enable(BTN_B_GPIO, GPIO_INTR_LOW_LEVEL);
        esp_sleep_enable_gpio_wakeup();
        idle = millis() - lastActivityAt;
        uint64_t remainUs = (DEEP_SLEEP_MS > idle)
                            ? (uint64_t)(DEEP_SLEEP_MS - idle) * 1000ULL
                            : 1000ULL;
        if (remainUs < 500000ULL) remainUs = 500000ULL; // 500 ms floor
        esp_sleep_enable_timer_wakeup(remainUs);
        esp_light_sleep_start(); // returns here on wake

        M5.update();
        idle = millis() - lastActivityAt;
        if (!onExternalPower() && idle >= DEEP_SLEEP_MS) enterDeepSleep();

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
