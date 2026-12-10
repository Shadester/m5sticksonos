// M5StickS3 Sonos remote.
//
// One application task blocks on an event queue; buttons (GPIO ISR), timers and
// WiFi events all post to it. While the screen is off the task has nothing to do,
// so automatic light sleep (esp_pm) can run and WiFi stays associated.
//
// Power states on battery (idle time counts from the last button press):
//   AWAKE      0-60 s    screen on, polls Sonos every 3 s, no light sleep
//   SCREEN_OFF 60-120 s  screen off, polling stopped, automatic light sleep
//   deep sleep 120 s-2 h WiFi off, LCD rail off; front buttons wake via reboot
//   power-off  after 2 h PM1 cuts all rails; only the side power button wakes it
// On USB the screen still turns off, but the CPU never sleeps deeper.
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <M5Unified.h>
#include "driver/gpio.h"
#include "esp_wifi.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_pm.h"
#include "esp_system.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "nvs_flash.h"
#include "batlog.h"
#include "sonos.h"
#include "ui.h"
#include "wifi.h"

static const char* TAG = "main";

// ---------------------------------------------------------------------------
// Timing / pins
// ---------------------------------------------------------------------------
static constexpr int64_t  SEC                 = 1000000; // us
static constexpr int64_t  POLL_PERIOD_US      = 3 * SEC;
static constexpr int64_t  STATUS_PERIOD_US    = 30 * SEC;
static constexpr int64_t  DISPLAY_SLEEP_US    = 60 * SEC; // idle until the screen turns off
static constexpr int64_t  DEEP_SLEEP_AFTER_US = 60 * SEC; // then this long until deep sleep (120 s idle)
static constexpr int64_t  USB_RECHECK_US      = 10 * SEC; // deep sleep is skipped on USB; look again
static constexpr uint64_t STANDBY_MAX_US      = 2ULL * 3600 * SEC; // deep sleep, then PM1 power-off
static constexpr uint32_t WIFI_BOOT_WAIT_MS   = 15000;
static constexpr uint32_t NO_WIFI_AFTER_MS    = 10000;    // disconnected this long: say so
static constexpr int      CHARGER_DUMP_TICKS  = 150;      // 100 ms ticks: re-dump log every 15 s on USB
static constexpr uint8_t  NORMAL_BRIGHTNESS   = 40;       // dimmer = less current

static constexpr gpio_num_t BTN_A_GPIO     = GPIO_NUM_11; // active-low
static constexpr gpio_num_t BTN_B_GPIO     = GPIO_NUM_12; // active-low
static constexpr gpio_num_t BACKLIGHT_GPIO = GPIO_NUM_38; // LEDC PWM

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------
enum class Ev : uint8_t { BtnA, BtnB, Poll, Tick, DisplaySleep, DeepSleep, WifiUp, WifiDown, DumpLog, ClearLog };

static QueueHandle_t s_q;

static volatile bool s_pollQueued; // a slow poll must not let more pile up behind it

static void post(Ev e)
{
    if (e == Ev::Poll) {
        if (s_pollQueued) return;
        s_pollQueued = true;
    }
    xQueueSend(s_q, &e, 0);
}

static esp_timer_handle_t makeTimer(const char* name, Ev ev)
{
    esp_timer_create_args_t a = {};
    a.callback = [](void* arg) { post(static_cast<Ev>(reinterpret_cast<uintptr_t>(arg))); };
    a.arg      = reinterpret_cast<void*>(static_cast<uintptr_t>(ev));
    a.name     = name;
    esp_timer_handle_t h;
    ESP_ERROR_CHECK(esp_timer_create(&a, &h));
    return h;
}

// ---------------------------------------------------------------------------
// Globals
// ---------------------------------------------------------------------------
static SonosClient sonos(CONFIG_SONOS_SPEAKER_IP, CONFIG_SONOS_SPEAKER_PORT);
static SonosUI     ui;

enum class State { Awake, ScreenOff };
static State s_state = State::Awake;

static esp_timer_handle_t s_tPoll, s_tStatus, s_tDisplay, s_tDeep;
static esp_pm_lock_handle_t s_noSleep;
static bool                 s_lockHeld;
static volatile bool        s_usb;           // VBUS present; refreshed on every event
static bool                 s_noWifiShown;
static volatile int64_t     s_lastPressUs;   // set in the ISR: when the user last pressed a button

// VBUS voltage decides external power: isCharging() reads a GPIO that goes high
// on "charge complete", so it is wrong while USB is connected and the cell is full.
static bool onExternalPower() { return M5.Power.getVBUSVoltage() > 2000; }

// Light sleep is blocked while the screen is on (backlight PWM, LCD SPI) and on
// USB (keeps the serial port alive).
static void updateLock()
{
    bool want = s_state == State::Awake || s_usb;
    if (want && !s_lockHeld)       { esp_pm_lock_acquire(s_noSleep); s_lockHeld = true; }
    else if (!want && s_lockHeld)  { esp_pm_lock_release(s_noSleep); s_lockHeld = false; }
}

// ---------------------------------------------------------------------------
// Buttons: level-triggered interrupt. Level (not edge) so the same pin is also
// the light-sleep wake source. The ISR disables itself; a timer re-arms it once
// the button is released (debounce).
// ---------------------------------------------------------------------------
struct Button { gpio_num_t pin; Ev ev; esp_timer_handle_t rearm; };
static Button s_btn[] = { {BTN_A_GPIO, Ev::BtnA, nullptr}, {BTN_B_GPIO, Ev::BtnB, nullptr} };

static void IRAM_ATTR buttonIsr(void* arg)
{
    auto* b = static_cast<Button*>(arg);
    gpio_intr_disable(b->pin);
    s_lastPressUs = esp_timer_get_time();
    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(s_q, &b->ev, &woken);
    if (woken) portYIELD_FROM_ISR();
}

static void rearmButton(void* arg)
{
    auto* b = static_cast<Button*>(arg);
    if (gpio_get_level(b->pin) == 0) esp_timer_start_once(b->rearm, 50 * 1000); // still held
    else                             gpio_intr_enable(b->pin);
}

static void initButtons()
{
    gpio_install_isr_service(0); // ESP_ERR_INVALID_STATE if already installed: fine
    for (Button& b : s_btn) {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << b.pin;
        io.mode         = GPIO_MODE_INPUT;
        io.pull_up_en   = GPIO_PULLUP_ENABLE;
        io.intr_type    = GPIO_INTR_LOW_LEVEL;
        ESP_ERROR_CHECK(gpio_config(&io));
        // IDF isolates every GPIO in light sleep (input off, no pull) unless told otherwise;
        // without this a press cannot wake the chip.
        gpio_sleep_set_direction(b.pin, GPIO_MODE_INPUT);
        gpio_sleep_set_pull_mode(b.pin, GPIO_PULLUP_ONLY);

        esp_timer_create_args_t a = {};
        a.callback = rearmButton;
        a.arg      = &b;
        a.name     = "btn_rearm";
        ESP_ERROR_CHECK(esp_timer_create(&a, &b.rearm));
        ESP_ERROR_CHECK(gpio_isr_handler_add(b.pin, buttonIsr, &b));
    }
}

// ---------------------------------------------------------------------------
// Serial: any byte re-prints the battery log, 'c' also clears it. Only runs on
// USB (where light sleep is blocked anyway); also re-prints every 15 s so a
// monitor catches it right after connecting.
// ---------------------------------------------------------------------------
static void serialTask(void*)
{
    int ticks = 0;
    while (s_usb) {
        if (usb_serial_jtag_ll_rxfifo_data_available()) {
            uint8_t c = 0;
            usb_serial_jtag_ll_read_rxfifo(&c, 1);
            post((c == 'c' || c == 'C') ? Ev::ClearLog : Ev::DumpLog);
            ticks = 0;
        } else if (++ticks >= CHARGER_DUMP_TICKS) {
            post(Ev::DumpLog);
            ticks = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    vTaskDelete(nullptr);
}

// ---------------------------------------------------------------------------
// Screen content
// ---------------------------------------------------------------------------
static void refresh()
{
    if (wifi::isUp()) {
        NowPlaying np = sonos.getNowPlaying();
        ui.render(np);
    } else if (wifi::downForMs() > NO_WIFI_AFTER_MS && !s_noWifiShown) {
        ui.showStatus("No WiFi");
        s_noWifiShown = true;
    }
}

static void restartPollTimer()
{
    esp_timer_stop(s_tPoll);
    esp_timer_start_periodic(s_tPoll, POLL_PERIOD_US);
}

// Any user activity: screen stays on for another DISPLAY_SLEEP_US.
static void markActivity()
{
    esp_timer_stop(s_tDeep);
    esp_timer_stop(s_tDisplay);
    esp_timer_start_once(s_tDisplay, DISPLAY_SLEEP_US);
}

// The audio codec (ES8311, I2C 0x18) is powered but unused. Put it in power-down (the
// suspend sequence of Everest's reference driver). It keeps the state through light and
// deep sleep, so once per boot is enough. The amplifier is already off (M5Unified drives
// PM1 GPIO3 low at boot) and mic/speaker are not initialised (M5.config below).
static void powerDownAudioCodec()
{
    static constexpr uint8_t ES8311 = 0x18;
    uint8_t id = M5.In_I2C.readRegister8(ES8311, 0xFD, 100000); // CHIP_ID1
    ESP_LOGI(TAG, "ES8311 chip id 0x%02x (expect 0x83)", id);
    if (id != 0x83) return; // not there: do not write to an unknown device
    static constexpr uint8_t seq[][2] = {
        {0x32, 0x00}, {0x17, 0x00}, {0x0E, 0xFF}, {0x12, 0x02}, {0x14, 0x00}, {0x0D, 0xFA},
        {0x15, 0x00}, {0x37, 0x08}, {0x02, 0x10}, {0x00, 0x00}, {0x00, 0x1F}, {0x01, 0x30},
        {0x01, 0x00}, {0x45, 0x00}, {0x0D, 0xFC}, {0x02, 0x00},
    };
    bool ok = true;
    for (const auto& w : seq) ok &= M5.In_I2C.writeRegister8(ES8311, w[0], w[1], 100000);
    ESP_LOGI(TAG, "ES8311 power-down %s", ok ? "done" : "had I2C errors");
}

// ---------------------------------------------------------------------------
// Power transitions
// ---------------------------------------------------------------------------
static void enterScreenOff()
{
    BatLog::record(BatLog::DISPLAY_SLEEP);
    ESP_LOGI(TAG, "screen off");
    M5.Display.sleep();
    M5.Display.setBrightness(0);
    s_state = State::ScreenOff;
    esp_timer_stop(s_tPoll);
    esp_timer_stop(s_tStatus);
    sonos.close(); // an idle socket keeps lwIP timers (and so the CPU) waking
    esp_timer_start_once(s_tDeep, DEEP_SLEEP_AFTER_US);
    wifi::setPowerSave(true); // nothing to send: let the radio sleep between beacons

    // Buttons wake the chip from automatic light sleep.
    gpio_wakeup_enable(BTN_A_GPIO, GPIO_INTR_LOW_LEVEL);
    gpio_wakeup_enable(BTN_B_GPIO, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    updateLock();
}

static void wakeScreen()
{
    BatLog::record(BatLog::WAKE);
    ESP_LOGI(TAG, "screen on");
    M5.Display.setBrightness(NORMAL_BRIGHTNESS);
    M5.Display.wakeup();
    wifi::setPowerSave(false);
    s_state = State::Awake;
    updateLock();
    ui.invalidate();
    markActivity();
    restartPollTimer();
    esp_timer_start_periodic(s_tStatus, STATUS_PERIOD_US);
    refresh();
}

static void enterPowerOff()
{
    BatLog::record(BatLog::POWER_OFF);
    ESP_LOGI(TAG, "PM1 power off, press the side button to wake");
    fflush(stdout);
    M5.Power.powerOff(); // PM1 cuts all rails; wake = side power button, cold boot
}

static void enterDeepSleep()
{
    BatLog::record(BatLog::DEEP_SLEEP);
    ESP_LOGI(TAG, "deep sleep, press A or B to wake");
    fflush(stdout);
    sonos.close();
    esp_wifi_stop();

    // A held button would wake it again immediately.
    while (gpio_get_level(BTN_A_GPIO) == 0 || gpio_get_level(BTN_B_GPIO) == 0) vTaskDelay(pdMS_TO_TICKS(20));

    // LCD rail off (M5PM1 0x6E, output register 0x11, GPIO2). Stays powered in deep
    // sleep otherwise; M5GFX switches it back on at the next boot.
    M5.In_I2C.bitOff(0x6E, 0x11, 1 << 2, 100000);

    // IMU (BMI270, 0x68) is unused and leaks ~1 mA in sleep unless suspended.
    M5.In_I2C.writeRegister8(0x68, 0x7D, 0x00, 400000); // PWR_CTRL: sensors off
    M5.In_I2C.writeRegister8(0x68, 0x7C, 0x03, 400000); // PWR_CONF: power save

    // Backlight must not float high while asleep.
    gpio_hold_en(BACKLIGHT_GPIO);
    gpio_deep_sleep_hold_en();

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL); // drop the light-sleep wake sources
    for (gpio_num_t pin : {BTN_A_GPIO, BTN_B_GPIO}) {
        rtc_gpio_pullup_en(pin);
        rtc_gpio_pulldown_dis(pin);
    }
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON); // keeps the pull-ups
    esp_sleep_enable_ext1_wakeup_io((1ULL << BTN_A_GPIO) | (1ULL << BTN_B_GPIO), ESP_EXT1_WAKEUP_ANY_LOW);
    esp_sleep_enable_timer_wakeup(STANDBY_MAX_US);
    esp_deep_sleep_start(); // never returns; wake = reboot into app_main()
}

// ---------------------------------------------------------------------------
// Event handlers
// ---------------------------------------------------------------------------
static void onButton(Ev ev)
{
    // Debounce: the ISR disabled itself; re-arm once the button is released.
    for (Button& b : s_btn) {
        if (b.ev == ev) esp_timer_start_once(b.rearm, 150 * 1000);
    }

    if (s_state == State::ScreenOff) { // the press that wakes the screen does nothing else
        wakeScreen();
        return;
    }

    markActivity();
    if (!wifi::isUp()) return;

    if (ev == Ev::BtnA) {
        ESP_LOGI(TAG, "A: toggle");
        sonos.toggle();
    } else {
        ESP_LOGI(TAG, "B: next");
        sonos.next();
        vTaskDelay(pdMS_TO_TICKS(300)); // let the speaker switch track
    }
    refresh();
    restartPollTimer();
}

static void onWifiChange(bool up) { post(up ? Ev::WifiUp : Ev::WifiDown); }

static void eventLoop()
{
    for (;;) {
        Ev ev;
        xQueueReceive(s_q, &ev, portMAX_DELAY);
        s_usb = onExternalPower();
        updateLock();

        switch (ev) {
        case Ev::BtnA:
        case Ev::BtnB:
            onButton(ev);
            break;
        case Ev::Poll:
            s_pollQueued = false;
            if (s_state == State::Awake) refresh();
            break;
        case Ev::Tick:
            if (s_state == State::Awake) ui.drawStatusBar();
            break;
        case Ev::DisplaySleep:
            if (s_state != State::Awake) break;
            // A press can be queued behind this event (the task was busy): it must not
            // lose to the timer, or it would only wake the screen it just turned off.
            if (int64_t idle = esp_timer_get_time() - s_lastPressUs; idle < DISPLAY_SLEEP_US)
                esp_timer_start_once(s_tDisplay, DISPLAY_SLEEP_US - idle);
            else
                enterScreenOff();
            break;
        case Ev::DeepSleep:
            if (s_state != State::ScreenOff) break;
            if (s_usb) esp_timer_start_once(s_tDeep, USB_RECHECK_US); // never on USB; look again
            else       enterDeepSleep();
            break;
        case Ev::WifiUp:
            s_noWifiShown = false;
            if (s_state == State::Awake) refresh();
            break;
        case Ev::WifiDown:
            break; // wifi:: reconnects by itself; "No WiFi" only if it stays down
        case Ev::DumpLog:
        case Ev::ClearLog:
            if (ev == Ev::ClearLog) { BatLog::clear(); puts("[BatLog] Cleared."); }
            BatLog::dump();
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// Boot
// ---------------------------------------------------------------------------
extern "C" void app_main(void)
{
    const esp_sleep_wakeup_cause_t wake = esp_sleep_get_wakeup_cause();
    // Hand pins back from the RTC / hold state that deep sleep left them in.
    rtc_gpio_deinit(BTN_A_GPIO);
    rtc_gpio_deinit(BTN_B_GPIO);
    gpio_deep_sleep_hold_dis();
    gpio_hold_dis(BACKLIGHT_GPIO);

    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        r = nvs_flash_init();
    }
    ESP_ERROR_CHECK(r);
    setenv("TZ", CONFIG_SONOS_TIMEZONE, 1); // the RTC keeps the time across deep sleep, not the zone
    tzset();

    s_q = xQueueCreate(16, sizeof(Ev));

    auto cfg = M5.config();
    cfg.internal_imu = false; // unused
    cfg.internal_mic = false; // unused
    cfg.internal_spk = false; // unused
    M5.begin(cfg);
    M5.Power.setExtOutput(false); // no Grove/5 V peripheral: 5 V boost rail off
    powerDownAudioCodec();
    ESP_LOGI(TAG, "M5 Sonos Remote starting");

    BatLog::begin();
    // Black box: a crash, watchdog or brownout reset is invisible on battery, so log it.
    switch (esp_reset_reason()) {
    case ESP_RST_PANIC: case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT:
    case ESP_RST_BROWNOUT: case ESP_RST_PWR_GLITCH: case ESP_RST_CPU_LOCKUP:
        BatLog::record(BatLog::BAD_RESET, (uint8_t)esp_reset_reason());
        break;
    default:
        break;
    }
    // The standby timer expired: nobody is using it, cut all rails.
    if (wake == ESP_SLEEP_WAKEUP_TIMER && !onExternalPower()) enterPowerOff();
    // Not after a deep-sleep wake: there Button B may be the wake press.
    if (wake != ESP_SLEEP_WAKEUP_EXT1 && gpio_get_level(BTN_B_GPIO) == 0) {
        BatLog::clear();
        puts("[BatLog] Cleared (Button B held at boot)");
    }
    BatLog::dump();

    ui.begin();
    ui.showStatus("WiFi...");
    s_usb = onExternalPower();

    initButtons();
    s_tPoll    = makeTimer("poll",    Ev::Poll);
    s_tStatus  = makeTimer("status",  Ev::Tick);
    s_tDisplay = makeTimer("display", Ev::DisplaySleep);
    s_tDeep    = makeTimer("deep",    Ev::DeepSleep);
    ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "awake", &s_noSleep));
    updateLock();

    // Connect at the default (fast) CPU clock: at 80 MHz the connect measured ~1 s slower.
    wifi::start(onWifiChange);
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));

    if (wifi::waitUp(WIFI_BOOT_WAIT_MS)) {
        ui.showStatus("Connecting...");
        refresh();
        esp_netif_sntp_sync_wait(pdMS_TO_TICKS(2000)); // usually already done
    } else {
        ui.showStatus("No WiFi");
        s_noWifiShown = true;
    }

    // From here on the CPU may drop to 80 MHz and light-sleep when nothing is running.
    esp_pm_config_t pm = {};
    pm.max_freq_mhz       = 80; // 80 MHz is the documented WiFi minimum.
    pm.min_freq_mhz       = 80; // No DFS: LCD SPI and backlight PWM run from the APB clock.
    pm.light_sleep_enable = true;
    ESP_ERROR_CHECK(esp_pm_configure(&pm));

    BatLog::record(BatLog::BOOT); // epoch is valid once NTP has synced

    if (s_usb) xTaskCreate(serialTask, "serial", 3072, nullptr, 1, nullptr);

    s_lastPressUs = esp_timer_get_time();
    markActivity();
    restartPollTimer();
    esp_timer_start_periodic(s_tStatus, STATUS_PERIOD_US);
    xQueueReset(s_q);
    eventLoop();
}
