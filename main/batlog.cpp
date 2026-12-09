#include "batlog.h"
#include <M5Unified.h>
#include "nvs.h"
#include <time.h>
#include <string.h>
#include <stdio.h>

namespace BatLog {

// ---------------------------------------------------------------------------
// On-flash storage layout
// ---------------------------------------------------------------------------
static const uint16_t CAP      = 48;
static const uint16_t MAGIC    = 0xBA1C; // bump if struct changes to auto-discard old blob
static const char*    NVS_NS   = "batlog";
static const char*    NVS_KEY  = "store";

// 8 bytes per entry, packed.
struct Entry {
    uint32_t epoch;    // unix timestamp; 0 = clock not yet synced
    uint16_t mv;       // battery millivolts
    int8_t   pct;      // battery level 0–100 %
    uint8_t  ev;       // BatLog::Event
    uint8_t  charging; // 0=discharging 1=charging 2=unknown
    uint8_t  extra;    // event-specific (BAD_RESET: esp_reset_reason_t)
} __attribute__((packed));

// Total: 4(magic) + 4(head+count) + 48*10 = 488 bytes.
struct Store {
    uint16_t magic;
    uint16_t head;     // index of the next write slot
    uint16_t count;    // valid entries so far (0..CAP)
    uint16_t _pad;
    Entry    e[CAP];
} __attribute__((packed));

static Store s;

// ---------------------------------------------------------------------------
static void persist()
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, NVS_KEY, &s, sizeof(s));
    nvs_commit(h);
    nvs_close(h);
}

// ---------------------------------------------------------------------------
void begin()
{
    memset(&s, 0, sizeof(s));
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s);
        nvs_get_blob(h, NVS_KEY, &s, &len);
        nvs_close(h);
    }
    // Discard blob if magic mismatches (struct changed) or data is corrupt.
    if (s.magic != MAGIC || s.head >= CAP || s.count > CAP) {
        memset(&s, 0, sizeof(s));
        s.magic = MAGIC;
    }
}

void record(Event ev, uint8_t extra)
{
    Entry e;
    memset(&e, 0, sizeof(e));
    e.epoch    = (uint32_t)time(nullptr);
    e.mv       = (uint16_t)M5.Power.getBatteryVoltage();
    e.pct      = (int8_t)M5.Power.getBatteryLevel();
    e.ev       = (uint8_t)ev;
    e.extra    = extra;
    // Use VBUS voltage (PM1 regs 0x24/0x25) to detect external power.
    // isCharging() reads a GPIO that goes high on charge-complete, giving false
    // negatives while USB is connected. reg 0x04 is only valid on other boards.
    e.charging = (M5.Power.getVBUSVoltage() > 2000) ? 1 : 0;

    s.e[s.head] = e;
    s.head = (s.head + 1) % CAP;
    if (s.count < CAP) s.count++;

    persist();
}

void dump()
{
    static const char* EV_NAMES[] = {
        "BOOT     ", "DISP_SLP ", "PWR_OFF  ", "WAKE     ", "DEEP_SLP ", "BAD_RESET"
    };

    puts("[BatLog] --- battery history (oldest first) ---");
    if (s.count == 0) {
        puts("[BatLog] (empty — run on battery then reconnect USB)");
        puts("[BatLog] ---");
        return;
    }

    uint16_t oldest = (uint16_t)((s.head + CAP - s.count) % CAP);

    uint32_t prev_epoch = 0;
    uint16_t prev_mv    = 0;

    // Track first and last discharging entries with valid epochs for the summary.
    bool     have_first = false;
    uint32_t first_epoch = 0; uint16_t first_mv = 0; int8_t first_pct = 0;
    uint32_t last_epoch  = 0; uint16_t last_mv  = 0; int8_t last_pct  = 0;

    for (uint16_t i = 0; i < s.count; i++) {
        const Entry& e = s.e[(oldest + i) % CAP];
        const char* evname = (e.ev < sizeof(EV_NAMES) / sizeof(EV_NAMES[0])) ? EV_NAMES[e.ev] : "?        ";

        char tbuf[32] = "------ --:--:--";
        if (e.epoch > 1000000000UL) {
            struct tm t;
            time_t ts = (time_t)e.epoch;
            localtime_r(&ts, &t);
            snprintf(tbuf, sizeof(tbuf), "%02d-%02d %02d:%02d:%02d",
                     t.tm_mon + 1, t.tm_mday,
                     t.tm_hour, t.tm_min, t.tm_sec);
        }

        char dbuf[26] = "                        ";
        if (i > 0 && prev_epoch > 1000000000UL && e.epoch > 1000000000UL) {
            float   dm = (float)((int32_t)e.epoch - (int32_t)prev_epoch) / 60.0f;
            int     dv = (int)e.mv - (int)prev_mv;
            snprintf(dbuf, sizeof(dbuf), "(+%6.1fm %+5dmV)", dm, dv);
        }

        printf("[BatLog] %s  %s %3d%% %4dmV  %s%s\n",
                      tbuf, evname,
                      (int)e.pct, (int)e.mv,
                      dbuf,
                      e.charging == 1 ? " CHG" : "");
        if (e.ev == BAD_RESET) {
            static const char* const REASONS[] = {"?", "poweron", "ext", "sw", "PANIC", "INT_WDT", "TASK_WDT", "WDT",
                                                  "deepsleep", "BROWNOUT", "sdio", "usb", "jtag", "efuse", "pwr_glitch", "cpu_lockup"};
            printf("[BatLog]            ^ reset reason: %s\n", e.extra < sizeof(REASONS) / sizeof(REASONS[0]) ? REASONS[e.extra] : "?");
        }

        prev_epoch = e.epoch;
        prev_mv    = e.mv;

        if (e.charging == 0 && e.epoch > 1000000000UL) {
            if (!have_first) {
                have_first = true;
                first_epoch = e.epoch; first_mv = e.mv; first_pct = e.pct;
            }
            last_epoch = e.epoch; last_mv = e.mv; last_pct = e.pct;
        }
    }

    // Drain-rate summary over all discharging entries.
    if (have_first && last_epoch > first_epoch) {
        float hours   = (float)(last_epoch - first_epoch) / 3600.0f;
        float pct_hr  = (float)(first_pct - last_pct)  / hours;
        float mv_hr   = (float)((int32_t)first_mv - (int32_t)last_mv) / hours;
        printf("[BatLog] Summary: %+d%% over %.1fh = %+.1f%%/h (~%+.0fmV/h, non-CHG rows)\n",
                      (int)(first_pct - last_pct), hours, pct_hr, mv_hr);
    } else {
        puts("[BatLog] Summary: not enough discharging data yet");
    }
    puts("[BatLog] ---");
}

void clear()
{
    memset(&s, 0, sizeof(s));
    s.magic = MAGIC;
    persist();
}

} // namespace BatLog
